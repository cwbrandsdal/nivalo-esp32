"""The claim key, checked by an independent implementation (Python's cryptography).

python verify_claim_key.py <nivalo_claim_key_tests>: runs the program, then for each key it printed checks that the
public key is P-256, the private key is that public key's, and the signature (DER, base64) of the fixed text verifies
with ECDSA and SHA-256, as the platform checks a claim; and that the two keys differ.
"""
import base64
import re
import subprocess
import sys

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec

TEXT = b"NIVALO-DEVICE-CLAIM-V1\nattempt\ncode\nhardware\nnonce\ncredential\n"

run = subprocess.run([sys.argv[1]], capture_output=True, text=True)
if run.returncode != 0:
    sys.exit(f"FAILED: the program: {run.stdout}{run.stderr}")
keys = re.findall(r"key (\d)\n(-----BEGIN PUBLIC KEY-----\n.*?-----END PUBLIC KEY-----\n)"
                  r"(-----BEGIN EC PRIVATE KEY-----\n.*?-----END EC PRIVATE KEY-----\n)signature (\S+)\n", run.stdout, re.S)
if len(keys) != 2:
    sys.exit(f"FAILED: expected two keys, read {len(keys)}:\n{run.stdout}")
publics = set()
for index, public_pem, private_pem, signature in keys:
    public = serialization.load_pem_public_key(public_pem.encode())
    private = serialization.load_pem_private_key(private_pem.encode(), password=None)
    if not isinstance(public, ec.EllipticCurvePublicKey) or public.curve.name != "secp256r1":
        sys.exit(f"FAILED: key {index} is not P-256")
    if private.public_key().public_numbers() != public.public_numbers():
        sys.exit(f"FAILED: key {index}'s private key is another key's")
    try:
        public.verify(base64.b64decode(signature, validate=True), TEXT, ec.ECDSA(hashes.SHA256()))
    except (InvalidSignature, ValueError) as error:
        sys.exit(f"FAILED: key {index}'s signature doesn't verify: {error!r}")
    publics.add(public_pem)
if len(publics) != 2:
    sys.exit("FAILED: the two keys are the same")
print("claim key: 2 P-256 keys, signatures verify, keys differ")

#ifndef NIVALO_CLAIM_KEY_H
#define NIVALO_CLAIM_KEY_H

#include <mbedtls/pk.h>
#include <psa/crypto.h>
#include <stddef.h>

// The claim's key pair (README, "Runtime provisioning and claiming"): a P-256 key from PSA's random number
// generator. Its public half goes to the server with the claim, PEM-encoded; the private half stays in the
// board's store, PEM-encoded; signBase64() signs the claim's manifest (ECDSA with SHA-256, DER, base64).
// The key exists only in this object (generate() destroys the PSA key it copies from) and goes with it.
class NivaloClaimKey
{
public:
    NivaloClaimKey();
    ~NivaloClaimKey();

    bool generate();
    // NUL-terminated PEM text; false (and nothing usable in out) without a key or room.
    bool publicPem(unsigned char *out, size_t size);
    bool privatePem(unsigned char *out, size_t size);
    // The signature of message's SHA-256, DER in base64, NUL-terminated.
    bool signBase64(const void *message, size_t length, unsigned char *out, size_t size);

private:
    NivaloClaimKey(const NivaloClaimKey &);
    NivaloClaimKey &operator=(const NivaloClaimKey &);

    mbedtls_pk_context _pk;
    bool _ready;
};

#endif

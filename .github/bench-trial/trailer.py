"""TEMPORARY (#144): every firmware.bin under a folder says, in its descriptor trailer, whether it handles the trial.

    trailer.py <images-folder> <0|1>

A product's release must say 1 (it gets the SDK's verifyRollbackLater()), a USB-only image 0 (NivaloBuildIdentity.h,
NIVALO_IMAGE_HANDLES_TRIAL).
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts"))
from inspect_firmware_image import DESCRIPTOR_MAGIC  # noqa: E402

# The trailer's features byte, from the descriptor's start (NivaloImageDescriptorLayout).
FEATURES_OFFSET = 121

want = int(sys.argv[2])
images = sorted(Path(sys.argv[1]).glob("*/firmware.bin"))
if not images:
    sys.exit("no images")
for image in images:
    data = image.read_bytes()
    at = data.find(DESCRIPTOR_MAGIC)
    if at < 0 or data.find(DESCRIPTOR_MAGIC, at + 1) >= 0:
        sys.exit(f"{image.parent.name}: not exactly one descriptor")
    features = data[at + FEATURES_OFFSET]
    print(f"{image.parent.name}: trailer features {features}")
    if features & 1 != want:
        sys.exit(f"{image.parent.name}: handles the trial is {features & 1}, not {want}")

#!/usr/bin/env python3
"""Inspect a PlatformIO build of a Nivalo image before anyone flashes it; fail closed.

Checks the application image (firmware.bin) against its partition table (partitions.bin):
- an Espressif application image for the expected chip, with a valid checksum and SHA-256;
- exactly one Nivalo image descriptor (src/NivaloBuildIdentity.h) carrying the expected
  firmware product ID and security version, or none and 0 for a USB-only image;
- an OTA data partition and at least two OTA application slots, each large enough for the image.
"""

from __future__ import annotations

import argparse
import hashlib
from pathlib import Path
import re


# esp_image_header_t.chip_id (ESP-IDF esp_app_format.h).
CHIP_IDS = {"esp32": 0x0000, "esp32s2": 0x0002, "esp32s3": 0x0009, "esp32c3": 0x0005, "esp32c6": 0x000D}
DESCRIPTOR_MAGIC = bytes(
    [0x4E, 0x56, 0x4C, 0x4F, 0xD3, 0x9A, 0x2B, 0xE1, 0x77, 0x05, 0xC6, 0x8F, 0x31, 0xB4, 0x6D, 0x10]
)
DESCRIPTOR_BYTES = 64
UUID = re.compile(r"^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$")
PARTITION_ENTRY_MAGIC = b"\xaa\x50"
APP_TYPE, DATA_TYPE = 0x00, 0x01
OTA_DATA_SUBTYPE = 0x00


class ImageError(ValueError):
    pass


def check_application(image: bytes, chip: str) -> None:
    if len(image) < 24 or image[0] != 0xE9:
        raise ImageError("firmware.bin is not an Espressif application image")
    chip_id = int.from_bytes(image[12:14], "little")
    if chip_id != CHIP_IDS[chip]:
        raise ImageError(f"firmware.bin is for chip ID {chip_id:#06x}, not {chip}")
    if image[23] != 1:
        raise ImageError("firmware.bin has no appended SHA-256")
    cursor, checksum = 24, 0xEF
    for _ in range(image[1]):
        if cursor + 8 > len(image):
            raise ImageError("firmware.bin has a truncated segment header")
        size = int.from_bytes(image[cursor + 4 : cursor + 8], "little")
        cursor += 8
        if cursor + size > len(image):
            raise ImageError("firmware.bin has a truncated segment")
        for byte in image[cursor : cursor + size]:
            checksum ^= byte
        cursor += size
    checksum_offset = cursor + (15 - cursor % 16)
    if checksum_offset + 33 != len(image):
        raise ImageError("firmware.bin has trailing, missing or misaligned data")
    if image[checksum_offset] != checksum:
        raise ImageError("firmware.bin has an invalid segment checksum")
    if image[checksum_offset + 1 :] != hashlib.sha256(image[: checksum_offset + 1]).digest():
        raise ImageError("firmware.bin has an invalid appended SHA-256")


def fnv1a(data: bytes) -> int:
    value = 2166136261
    for byte in data:
        value = ((value ^ byte) * 16777619) & 0xFFFFFFFF
    return value


def read_descriptor(image: bytes) -> tuple[str, int]:
    offsets: list[int] = []
    found = image.find(DESCRIPTOR_MAGIC)
    while found != -1:
        offsets.append(found)
        found = image.find(DESCRIPTOR_MAGIC, found + 1)
    if len(offsets) != 1:
        raise ImageError(f"firmware.bin holds the descriptor magic {len(offsets)} times, not once")
    descriptor = image[offsets[0] : offsets[0] + DESCRIPTOR_BYTES]
    if len(descriptor) != DESCRIPTOR_BYTES or int.from_bytes(descriptor[60:64], "little") != fnv1a(descriptor[:60]):
        raise ImageError("the image descriptor is truncated or its check value is wrong")
    product_field = descriptor[16:56]
    product = product_field.rstrip(b"\0")
    if b"\0" in product or not (product == b"" or UUID.fullmatch(product.decode("ascii", "replace"))):
        raise ImageError("the image descriptor's product ID is neither empty nor a canonical UUID")
    return product.decode("ascii"), int.from_bytes(descriptor[56:60], "little")


def application_slots(table: bytes) -> tuple[list[int], bool]:
    slots: list[int] = []
    ota_data = False
    for offset in range(0, len(table) - 31, 32):
        entry = table[offset : offset + 32]
        if entry[:2] != PARTITION_ENTRY_MAGIC:
            break
        kind, subtype = entry[2], entry[3]
        size = int.from_bytes(entry[8:12], "little")
        if kind == APP_TYPE and 0x10 <= subtype <= 0x1F:
            slots.append(size)
        if kind == DATA_TYPE and subtype == OTA_DATA_SUBTYPE:
            ota_data = True
    return slots, ota_data


def inspect(build: Path, chip: str, product_id: str, security_version: int) -> str:
    image = (build / "firmware.bin").read_bytes()
    check_application(image, chip)
    product, version = read_descriptor(image)
    if (product, version) != (product_id, security_version):
        raise ImageError(
            f"the image descriptor holds product {product or '(none)'} at security version {version}, "
            f"expected {product_id or '(none)'} at {security_version}"
        )
    slots, ota_data = application_slots((build / "partitions.bin").read_bytes())
    if len(slots) < 2 or not ota_data:
        raise ImageError("the partition table needs OTA data and two OTA application slots")
    if len(image) > min(slots):
        raise ImageError(f"firmware.bin ({len(image)} bytes) does not fit the smaller OTA slot ({min(slots)} bytes)")
    return (
        f"{build.name}: {chip}, product {product or '(none, USB only)'}, security version {version}, "
        f"{len(image)} of {min(slots)} bytes in each of {len(slots)} OTA slots"
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build", type=Path, help="PlatformIO build directory, .pio/build/<environment>")
    parser.add_argument("--chip", choices=sorted(CHIP_IDS), required=True)
    parser.add_argument("--product-id", default="", help="expected firmware product ID; omit for a USB-only image")
    parser.add_argument("--security-version", type=int, default=0)
    arguments = parser.parse_args()
    try:
        print(inspect(arguments.build, arguments.chip, arguments.product_id, arguments.security_version))
    except (ImageError, OSError) as error:
        raise SystemExit(f"{arguments.build}: {error}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Create, verify and compose a factory board pack (docs/board-packs.md); fail closed.

A board pack is the boot side of a factory image: the bootloader, the partition table and the OTA
selector initializer, with their offsets, hashes, the allowed chip, flash and security
configuration, the storage policy and the environments it may serve. A chip pack (schema v2) is
one for a chip target and its layout, for any board that carries the chip; a board pack (v1) is one
for a reviewed reference kit. The platform composes a USB install image from the pack and the exact
signed OTA application, with no PlatformIO or Python of its own; `compose` here is the reference for
that composition.

  python scripts/board_pack.py create --pack esp32s3-min4m-r1 --build <.pio/build/esp32s3> --framework <framework dir> --output <dir>
  python scripts/board_pack.py verify board-packs/featheresp32-r1 --pack-id featheresp32-r1 [--build <.pio/build/env> | --app firmware.bin] [--environment staging]
  python scripts/board_pack.py compose board-packs/featheresp32-r1 --pack-id featheresp32-r1 --app firmware.bin --environment staging --output merged.bin

This tool never signs, uploads or writes to a device.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
from typing import Any
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))

from inspect_firmware_image import (  # noqa: E402
    CHIP_IDS,
    DESCRIPTOR_BYTES,
    DESCRIPTOR_MAGIC,
    ImageError,
    check_application,
    fnv1a,
    read_descriptor,
)


class BoardPackError(ValueError):
    """Raised when a pack, an application or a composed image is not exactly what was reviewed."""


SCHEMA = "nivalo.board-pack.v1"
# Chip packs: a chip target and a layout instead of a board; a minimum flash size instead of an exact
# one; the flash mode and frequency the bootloader and the application must declare.
SCHEMA_V2 = "nivalo.board-pack.v2"
DESCRIPTOR_FILE = "board-pack.json"
# Image header byte 2 (SPI mode), as esptool writes it. The low nibble of byte 3, the flash clock, is the chip's own
# (CHIPS below).
FLASH_MODES = {"qio": 0, "qout": 1, "dio": 2, "dout": 3}
ENVIRONMENTS = ("staging", "production")
ERASED = 0xFF

# Extension 1 of the image descriptor (src/NivaloBuildIdentity.h), right after its 64 bytes.
EXTENSION_MAGIC = bytes([0x4E, 0x56, 0x4C, 0x58, 0x8E, 0x31, 0xC7, 0x5A])
EXTENSION_BYTES = 48
EXTENSION_ENVIRONMENTS = {0: None, 1: "staging", 2: "production"}
EXTENSION_KINDS = {0: "application", 1: "evaluation"}

# The reviewed profile of each pack: everything its descriptor asserts that is not a measured hash
# or provenance. A pack is valid only when its descriptor is exactly its profile with its
# components' hashes, so editing a committed descriptor can't widen what a pack allows. Each chip
# family has its own offsets, read from the pinned toolchain (the original ESP32 boots its
# bootloader at 0x1000, the S3 and C3 at 0x0); never derive one chip's profile from another's. A
# later revision of the same kit may take its r1 and change only the layout (min_spiffs_revision).
# sourcePartitions and templateEnvironment say which template build makes the pack (create).
FEATHER = {
    "packId": "featheresp32-r1",
    "board": {"id": "featheresp32", "description": "Adafruit HUZZAH32 ESP32 Feather, original ESP32, 4 MiB flash"},
    "chip": {"family": "ESP32", "imageChipId": 0, "variants": ["ESP32-D0WD", "ESP32-D0WDQ6", "ESP32-D0WD-V3"]},
    "flash": {"sizeBytes": 4 * 1024 * 1024, "imageSizeCode": 2},
    "security": {"flashEncryption": "must-be-disabled", "secureBoot": "must-be-disabled", "efuseWrites": "never"},
    "storage": {"credentials": "plaintext-nvs", "productionEligible": True},
    "environments": ["staging", "production"],
    "compatibilityHeader": {"offset": 0x0, "length": 16, "copyOf": "bootloader"},
    "bootloader": {"offset": 0x1000, "end": 0x8000},
    "partitionTable": {"offset": 0x8000, "length": 0xC00},
    "otaSelector": {"offset": 0xE000, "length": 0x2000},
    "credentialRegion": {"name": "nvs", "offset": 0x9000, "length": 0x5000},
    "application": {
        "offset": 0x10000,
        "maximumLength": 0x140000,
        "imageDescriptor": {"extension": 1, "kind": "application", "boardProfile": "featheresp32"},
    },
    "otaSlots": [
        {"name": "app0", "offset": 0x10000, "size": 0x140000},
        {"name": "app1", "offset": 0x150000, "size": 0x140000},
    ],
    # name, type, subtype, offset, size: the whole table, so nothing else can hide in it.
    "partitions": [
        ["nvs", 0x01, 0x02, 0x9000, 0x5000],
        ["otadata", 0x01, 0x00, 0xE000, 0x2000],
        ["app0", 0x00, 0x10, 0x10000, 0x140000],
        ["app1", 0x00, 0x11, 0x150000, 0x140000],
        ["spiffs", 0x01, 0x82, 0x290000, 0x160000],
        ["coredump", 0x01, 0x03, 0x3F0000, 0x10000],
    ],
    "sourcePartitions": "default.csv",
    "templateEnvironment": "featheresp32",
}
# Espressif ESP32-S3-DevKitC-1-N8: ESP32-S3-WROOM-1-N8 module, 8 MiB quad flash, no PSRAM. The chip
# revisions are the prebuilt SDK's (CONFIG_ESP32S3_REV_MIN_FULL 0, REV_MAX_FULL 99); the image
# headers don't enforce them, so the installer checks the revision the chip reports.
ESP32_S3_DEVKITC_1 = {
    "packId": "esp32-s3-devkitc-1-r1",
    "board": {
        "id": "esp32-s3-devkitc-1",
        "description": "Espressif ESP32-S3-DevKitC-1-N8, ESP32-S3-WROOM-1-N8 module, 8 MiB flash, no PSRAM",
    },
    "chip": {
        "family": "ESP32-S3",
        "imageChipId": 9,
        "variants": ["ESP32-S3 (QFN56)"],
        "revisions": {"minimum": "v0.0", "maximum": "v0.99"},
    },
    "flash": {"sizeBytes": 8 * 1024 * 1024, "imageSizeCode": 3},
    "security": {"flashEncryption": "must-be-disabled", "secureBoot": "must-be-disabled", "efuseWrites": "never"},
    "storage": {"credentials": "plaintext-nvs", "productionEligible": True},
    "environments": ["staging", "production"],
    "bootloader": {"offset": 0x0, "end": 0x8000},
    "partitionTable": {"offset": 0x8000, "length": 0xC00},
    "otaSelector": {"offset": 0xE000, "length": 0x2000},
    "credentialRegion": {"name": "nvs", "offset": 0x9000, "length": 0x5000},
    "application": {
        "offset": 0x10000,
        "maximumLength": 0x330000,
        "imageDescriptor": {"extension": 1, "kind": "application", "boardProfile": "esp32-s3-devkitc-1"},
    },
    "otaSlots": [
        {"name": "app0", "offset": 0x10000, "size": 0x330000},
        {"name": "app1", "offset": 0x340000, "size": 0x330000},
    ],
    "partitions": [
        ["nvs", 0x01, 0x02, 0x9000, 0x5000],
        ["otadata", 0x01, 0x00, 0xE000, 0x2000],
        ["app0", 0x00, 0x10, 0x10000, 0x330000],
        ["app1", 0x00, 0x11, 0x340000, 0x330000],
        ["spiffs", 0x01, 0x82, 0x670000, 0x180000],
        ["coredump", 0x01, 0x03, 0x7F0000, 0x10000],
    ],
    "sourcePartitions": "default_8MB.csv",
    "templateEnvironment": "esp32-s3-devkitc-1",
}
# Espressif ESP32-C3-DevKitM-1: ESP32-C3-MINI-1 module, ESP32-C3FN4 (QFN32, 4 MiB in-package
# flash). The prebuilt SDK requires revision v0.3 or later (CONFIG_ESP32C3_REV_MIN_FULL 3,
# REV_MAX_FULL 199), which the image headers don't enforce: the installer checks it.
ESP32_C3_DEVKITM_1 = {
    "packId": "esp32-c3-devkitm-1-r1",
    "board": {
        "id": "esp32-c3-devkitm-1",
        "description": "Espressif ESP32-C3-DevKitM-1, ESP32-C3-MINI-1 module (ESP32-C3FN4), 4 MiB in-package flash",
    },
    "chip": {
        "family": "ESP32-C3",
        "imageChipId": 5,
        "variants": ["ESP32-C3 (QFN32)"],
        "revisions": {"minimum": "v0.3", "maximum": "v1.99"},
    },
    "flash": {"sizeBytes": 4 * 1024 * 1024, "imageSizeCode": 2},
    "security": {"flashEncryption": "must-be-disabled", "secureBoot": "must-be-disabled", "efuseWrites": "never"},
    "storage": {"credentials": "plaintext-nvs", "productionEligible": True},
    "environments": ["staging", "production"],
    "bootloader": {"offset": 0x0, "end": 0x8000},
    "partitionTable": {"offset": 0x8000, "length": 0xC00},
    "otaSelector": {"offset": 0xE000, "length": 0x2000},
    "credentialRegion": {"name": "nvs", "offset": 0x9000, "length": 0x5000},
    "application": {
        "offset": 0x10000,
        "maximumLength": 0x140000,
        "imageDescriptor": {"extension": 1, "kind": "application", "boardProfile": "esp32-c3-devkitm-1"},
    },
    "otaSlots": [
        {"name": "app0", "offset": 0x10000, "size": 0x140000},
        {"name": "app1", "offset": 0x150000, "size": 0x140000},
    ],
    "partitions": [
        ["nvs", 0x01, 0x02, 0x9000, 0x5000],
        ["otadata", 0x01, 0x00, 0xE000, 0x2000],
        ["app0", 0x00, 0x10, 0x10000, 0x140000],
        ["app1", 0x00, 0x11, 0x150000, 0x140000],
        ["spiffs", 0x01, 0x82, 0x290000, 0x160000],
        ["coredump", 0x01, 0x03, 0x3F0000, 0x10000],
    ],
    "sourcePartitions": "default.csv",
    "templateEnvironment": "esp32-c3-devkitm-1",
}
# Revision 2 of the two 4 MiB kits (#79): the core's min_spiffs.csv (tools/partitions, the same in the 2.0.17
# core the pack was made with and in the pinned one), with two 0x1E0000 application slots and a 128 KiB SPIFFS the SDK
# doesn't use, so a sketch and its libraries have room. It is the same kit, chip and bootloader, so
# only the layout differs from r1. r1 stays released: a device flashed with it keeps its 0x140000
# slots (OTA can't change a partition table), and the platform checks each build against the pack it
# recorded.
MIN_SPIFFS_SLOTS = [
    {"name": "app0", "offset": 0x10000, "size": 0x1E0000},
    {"name": "app1", "offset": 0x1F0000, "size": 0x1E0000},
]
MIN_SPIFFS_PARTITIONS = [
    ["nvs", 0x01, 0x02, 0x9000, 0x5000],
    ["otadata", 0x01, 0x00, 0xE000, 0x2000],
    ["app0", 0x00, 0x10, 0x10000, 0x1E0000],
    ["app1", 0x00, 0x11, 0x1F0000, 0x1E0000],
    ["spiffs", 0x01, 0x82, 0x3D0000, 0x20000],
    ["coredump", 0x01, 0x03, 0x3F0000, 0x10000],
]


def min_spiffs_revision(r1: dict[str, Any], pack_id: str) -> dict[str, Any]:
    """r1 of a 4 MiB kit with the min_spiffs.csv layout: the pack ID, the application's maximum
    length, the OTA slots, the partition table and its source change; every other member, and the
    order of the descriptor's keys, stays r1's."""

    return {
        **r1,
        "packId": pack_id,
        "application": {**r1["application"], "maximumLength": 0x1E0000},
        "otaSlots": MIN_SPIFFS_SLOTS,
        "partitions": MIN_SPIFFS_PARTITIONS,
        "sourcePartitions": "min_spiffs.csv",
    }


FEATHER_R2 = min_spiffs_revision(FEATHER, "featheresp32-r2")
ESP32_C3_DEVKITM_1_R2 = min_spiffs_revision(ESP32_C3_DEVKITM_1, "esp32-c3-devkitm-1-r2")

# The layouts a chip pack may install, each identified by the SHA-256 of its whole partition table
# (0xc00 bytes, MD5 entry and erased padding included), as the device measures it at 0x8000
# (src/NivaloLayout.cpp, nivalo-protocol firmware.layoutId). min4m-v1 is the pinned core's
# min_spiffs.csv, the same bytes on every chip (and those of featheresp32-r2 and esp32-c3-devkitm-1-r2).
LAYOUTS = {
    "min4m-v1": {
        "partitionTableSha256": "0a8b5720e7b77ff11f1462458c3a509dee79224e5279898f26d6a2e3ae0517b7",
        "otaSlots": MIN_SPIFFS_SLOTS,
        "partitions": MIN_SPIFFS_PARTITIONS,
        "sourcePartitions": "min_spiffs.csv",
    },
}


# The chip targets of the starter template, each with its own facts from the pinned toolchain: its image chip ID, the
# revisions its prebuilt SDK accepts (CONFIG_<CHIP>_REV_MIN_FULL and REV_MAX_FULL, which the image headers don't
# enforce), its second-stage loader offset (CONFIG_BOOTLOADER_OFFSET_IN_FLASH), the cores its FreeRTOS was built for
# (a chip with fewer is refused), and the code its image headers give an 80 MHz flash clock (the low nibble of byte
# 3, docs/board-packs.md "Chip packs"): 0xF, except on the ESP32-C6, whose ROM takes 0x0 (esptool's own table for
# the chip: "workaround for wrong mspi HS div value in ROM").
#   target: (label, image chip ID, revisions, loader offset, cores, 80 MHz flash clock code)
CHIPS: dict[str, tuple[str, int, tuple[str, str], int, int, int]] = {
    "esp32": ("ESP32", 0, ("v0.0", "v3.99"), 0x1000, 2, 0xF),
    "esp32s2": ("ESP32-S2", 2, ("v0.0", "v1.99"), 0x1000, 1, 0xF),
    "esp32s3": ("ESP32-S3", 9, ("v0.0", "v0.99"), 0x0, 2, 0xF),
    "esp32c3": ("ESP32-C3", 5, ("v0.3", "v1.99"), 0x0, 1, 0xF),
    "esp32c6": ("ESP32-C6", 13, ("v0.0", "v0.99"), 0x0, 1, 0x0),
}
FLASH_CLOCK_CODES_80MHZ = {chip[1]: chip[5] for chip in CHIPS.values()}


def flash_clock_code(image_chip_id: int, frequency_mhz: int) -> int:
    """The low nibble of image header byte 3 a chip pack's images must carry: only 80 MHz is a chip pack's clock."""

    if frequency_mhz != 80 or image_chip_id not in FLASH_CLOCK_CODES_80MHZ:
        raise BoardPackError(f"no flash clock code for {frequency_mhz} MHz on chip ID {image_chip_id}")
    return FLASH_CLOCK_CODES_80MHZ[image_chip_id]


def chip_pack(target: str, layout: str = "min4m-v1") -> dict[str, Any]:
    """A chip target's pack (schema v2): the template's recipe for that chip (templates/platformio,
    environment <target>), for any board that carries it, with the chip's facts (CHIPS). The flash is a
    minimum: a board with more runs the same bytes in its first 4 MiB. The flash clock is 80 MHz: the
    core's prebuilt libraries run the flash at 80 MHz on every chip (CONFIG_ESPTOOLPY_FLASHFREQ_80M), and
    the headers say so in the chip's code."""

    family, chip_id, revisions, bootloader_offset, cores, _ = CHIPS[target]
    shape = LAYOUTS[layout]
    profile: dict[str, Any] = {
        "packId": f"{target}-{layout.split('-')[0]}-r1",
        "target": {"id": target, "label": family},
        "chip": {"family": family, "imageChipId": chip_id, "revisions": {"minimum": revisions[0], "maximum": revisions[1]},
                 "cores": cores},
        "flash": {"minimumSizeBytes": 4 * 1024 * 1024, "imageSizeCode": 2, "mode": "dio", "frequencyMHz": 80},
        "security": {"flashEncryption": "must-be-disabled", "secureBoot": "must-be-disabled", "efuseWrites": "never"},
        "storage": {"credentials": "plaintext-nvs", "productionEligible": True},
        "environments": ["staging", "production"],
        "layout": {"id": layout, "partitionTableSha256": shape["partitionTableSha256"]},
    }
    # The ESP32 and S2 boot their loader at 0x1000: the composed image's first 16 bytes are the
    # loader's, the rest of that sector erased, as in featheresp32-r1.
    if bootloader_offset == 0x1000:
        profile["compatibilityHeader"] = {"offset": 0x0, "length": 16, "copyOf": "bootloader"}
    profile.update({
        "bootloader": {"offset": bootloader_offset, "end": 0x8000},
        "partitionTable": {"offset": 0x8000, "length": 0xC00},
        "otaSelector": {"offset": 0xE000, "length": 0x2000},
        "credentialRegion": {"name": "nvs", "offset": 0x9000, "length": 0x5000},
        "application": {
            "offset": 0x10000,
            "maximumLength": shape["otaSlots"][0]["size"],
            "imageDescriptor": {"extension": 1, "kind": "application", "boardProfile": target},
        },
        "otaSlots": shape["otaSlots"],
        "partitions": shape["partitions"],
        "sourcePartitions": shape["sourcePartitions"],
        "templateEnvironment": target,
    })
    return profile


CHIP_PACKS = tuple(chip_pack(target) for target in CHIPS)

PROFILES = {
    profile["packId"]: profile
    for profile in (FEATHER, FEATHER_R2, ESP32_S3_DEVKITC_1, ESP32_C3_DEVKITM_1, ESP32_C3_DEVKITM_1_R2) + CHIP_PACKS
}
# The released packs: each pack ID and the SHA-256 of its board-pack.json, which pins every
# component (docs/board-packs.md, "Releases"). A caller names the pack it expects, and only a
# descriptor with exactly that pack's digest is read: never one that names itself.
PINNED_PACKS = {
    "featheresp32-r1": "206ac52e2b3f678ce01cbf75f84c181fe810cd3199ccf498d7f6a81d55a24938",
    "featheresp32-r2": "77c55a916b832260e27b641e8933154441fce6790a317ca2cb8d7605d9ed7944",
    "esp32-s3-devkitc-1-r1": "412b24e26b1fc4af372cfad3d2a6a830a5adea4af9e4d225b20bdb699b0887e2",
    "esp32-c3-devkitm-1-r1": "4116a11db5831150f239b9f8d2d42081372205461bd85cf8f04406bd5c09ce48",
    "esp32-c3-devkitm-1-r2": "a86b8ad9083aced245403cf9ea9079050baee825d88c780d0711d7d0babed14b",
    "esp32-min4m-r1": "be33fab394a9e70d872840b59ed6ed9c3f7cd6fe1bdac285c3b3ef8029345b57",
    "esp32s2-min4m-r1": "f15dcde82cb31a4306b9574d0af2b2058846fe0ce947381aa28a3a89643c29e4",
    "esp32s3-min4m-r1": "7666e7fc0b2de38858fbc87721a4f3744a99ef6fc9f9332a4d9d949af7ba53be",
    "esp32c3-min4m-r1": "9decc0f4accd51aadc7661470d62ed213d8461bc30b25a3886f0e6ffdcc62892",
    "esp32c6-min4m-r1": "a3049c35a52918c80e8484c2371495e1b432ef3370d0ffcb13661ea6627c04bd",
}
COMPONENTS = (("bootloader", "bootloader.bin"), ("partition-table", "partitions.bin"), ("ota-selector", "otadata.bin"))
SOURCE_KEYS = ["framework", "partitions", "platform", "template"]


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def is_chip_pack(profile: dict[str, Any]) -> bool:
    return "target" in profile


def revision_full(text: str) -> int:
    """"v3.99" as ESP-IDF's full revision number, major * 100 + minor (399)."""

    match = re.fullmatch(r"v(\d+)\.(\d+)", text)
    if match is None or int(match.group(2)) > 99:
        raise BoardPackError(f"{text!r} is not a chip revision")
    return int(match.group(1)) * 100 + int(match.group(2))


UNSET_REVISION = 0xFFFF
ESP32C3_IMAGE_CHIP_ID = 0x0005


def revision_refused_by(header: bytes, image_chip_id: int, revision: int, application: bool) -> str | None:
    """Who refuses an image header on a chip of the full revision (major * 100 + minor), or None.
    Header byte 14 is the legacy minimum revision, bytes 15-16 and 17-18 the minimum and maximum full
    revision."""

    legacy = header[14]
    minimum = int.from_bytes(header[15:17], "little")
    maximum = int.from_bytes(header[17:19], "little")
    # esptool 4.11 (write_flash): a maximum of 0 means the image has no full fields, and an unset
    # maximum with a minimum of 0 means only the legacy byte is set. The legacy byte is the minor
    # revision on the C3 and the major revision on the other chips.
    if maximum == 0 or (maximum == UNSET_REVISION and minimum == 0 and legacy != 0):
        if (revision % 100 if image_chip_id == ESP32C3_IMAGE_CHIP_ID else revision // 100) < legacy:
            return "esptool"
    elif not minimum <= revision <= maximum:
        return "esptool"
    # ESP-IDF 4.4.7's loader (bootloader_common_check_chip_validity): the full minimum for both
    # images, and the full maximum for an application when it is set (neither 0 nor 0xffff).
    if revision < minimum:
        return "the loader"
    if application and maximum not in (0, UNSET_REVISION) and revision > maximum:
        return "the loader"
    return None


def check_revision_header(header: bytes, chip: dict[str, Any], what: str, application: bool) -> None:
    """The image installs and runs on every revision the pack advertises, by esptool's and the
    loader's rules: the installer checks the chip against the pack's range, so a header that admits
    fewer would let it erase a board whose bootloader or application then refuses to run."""

    revisions = chip.get("revisions")
    if revisions is None:
        return
    for revision in range(revision_full(revisions["minimum"]), revision_full(revisions["maximum"]) + 1):
        refuser = revision_refused_by(header, chip["imageChipId"], revision, application)
        if refuser is not None:
            raise BoardPackError(
                f"{what} is refused on chip revision v{revision // 100}.{revision % 100} by {refuser}'s revision "
                f"check, and the pack serves {revisions['minimum']} to {revisions['maximum']}"
            )


def check_flash_header(header: bytes, profile: dict[str, Any], what: str) -> None:
    """A chip pack's bootloader and application declare its flash mode and frequency in their image
    headers (bytes 2 and 3): an application built for QIO, or for another speed, is another recipe."""

    flash = profile["flash"]
    if "mode" not in flash:
        return
    if header[2] != FLASH_MODES[flash["mode"]]:
        raise BoardPackError(f"{what} does not declare {flash['mode']} flash")
    if header[3] & 0x0F != flash_clock_code(profile["chip"]["imageChipId"], flash["frequencyMHz"]):
        raise BoardPackError(f"{what} does not declare {flash['frequencyMHz']} MHz flash in this chip's code")


# --- Components --------------------------------------------------------------------------------


def check_bootloader(image: bytes, profile: dict[str, Any]) -> None:
    """A second-stage bootloader for the profile's chip and flash that fits before the partition table."""

    room = profile["bootloader"]["end"] - profile["bootloader"]["offset"]
    if len(image) < 24 or len(image) > room:
        raise BoardPackError("bootloader size is outside its region")
    if image[0] != 0xE9 or not 1 <= image[1] <= 16:
        raise BoardPackError("bootloader has no Espressif image header")
    if image[3] >> 4 != profile["flash"]["imageSizeCode"]:
        raise BoardPackError("bootloader does not declare the board's flash size")
    check_flash_header(image, profile, "bootloader")
    check_revision_header(image, profile["chip"], "bootloader", application=False)
    if not 0x40000000 <= int.from_bytes(image[4:8], "little") < 0x50000000:
        raise BoardPackError("bootloader entry point is not executable")
    if image[8] != 0xEE:
        raise BoardPackError("bootloader does not use the ESP-IDF WP-pin default (0xEE)")
    if int.from_bytes(image[12:14], "little") != profile["chip"]["imageChipId"]:
        raise BoardPackError("bootloader is for another chip")
    cursor, checksum = 24, 0xEF
    for _ in range(image[1]):
        if cursor + 8 > len(image):
            raise BoardPackError("bootloader segment header is truncated")
        size = int.from_bytes(image[cursor + 4 : cursor + 8], "little")
        cursor += 8
        if size == 0 or size % 4 or cursor + size > len(image):
            raise BoardPackError("bootloader segment length is invalid")
        for byte in image[cursor : cursor + size]:
            checksum ^= byte
        cursor += size
    checksum_offset = cursor + (15 - cursor % 16)
    if image[23] != 1 or checksum_offset + 33 != len(image):
        raise BoardPackError("bootloader has trailing, missing or misaligned data, or no appended SHA-256")
    if image[checksum_offset] != checksum:
        raise BoardPackError("bootloader segment checksum is invalid")
    if image[checksum_offset + 1 :] != hashlib.sha256(image[: checksum_offset + 1]).digest():
        raise BoardPackError("bootloader appended SHA-256 is invalid")


def check_partition_table(table: bytes, profile: dict[str, Any]) -> None:
    """Exactly the reviewed entries, then ESP-IDF's MD5 entry, then erased bytes."""

    if len(table) != profile["partitionTable"]["length"]:
        raise BoardPackError("partition table is not exactly 0xc00 bytes")
    entries = []
    cursor = 0
    while cursor + 32 <= len(table) and table[cursor : cursor + 2] == b"\xaa\x50":
        entry = table[cursor : cursor + 32]
        name = entry[12:28].rstrip(b"\0").decode("ascii", "replace")
        entries.append([name, entry[2], entry[3], int.from_bytes(entry[4:8], "little"), int.from_bytes(entry[8:12], "little")])
        if int.from_bytes(entry[28:32], "little") != 0:
            raise BoardPackError(f"partition {name} has flags (encrypted or read-only) the pack does not allow")
        cursor += 32
    if entries != profile["partitions"]:
        raise BoardPackError(f"partition table entries are not the reviewed layout: {entries}")
    md5 = table[cursor : cursor + 32]
    if md5[:2] != b"\xeb\xeb" or md5[2:16] != b"\xff" * 14 or md5[16:] != hashlib.md5(table[:cursor]).digest():
        raise BoardPackError("partition table MD5 entry is missing or wrong")
    if any(byte != ERASED for byte in table[cursor + 32 :]):
        raise BoardPackError("partition table has data after its MD5 entry")
    # A chip pack names its layout by the digest the device measures: the whole 0xc00 bytes.
    if is_chip_pack(profile) and sha256_hex(table) != profile["layout"]["partitionTableSha256"]:
        raise BoardPackError(f"partition table is not layout {profile['layout']['id']}")


def ota_sequence(entry: bytes) -> int | None:
    """An otadata entry's sequence number if the bootloader treats it as valid, else None
    (bootloader_common_ota_select_valid: not erased, not INVALID or ABORTED, and a matching CRC)."""

    sequence = int.from_bytes(entry[0:4], "little")
    state = int.from_bytes(entry[24:28], "little")
    if sequence == 0xFFFFFFFF or state in (3, 4) or entry[28:32] != crc32_le(entry[0:4]).to_bytes(4, "little"):
        return None
    return sequence


def check_ota_selector(selector: bytes, profile: dict[str, Any]) -> None:
    """Boots app0. The bootloader takes the valid entry with the highest sequence number and boots
    slot (sequence - 1) % 2: here the first entry, sequence 1, with no label and an undefined
    state. The framework's initializer also has a valid second entry with sequence 0, which loses."""

    if len(selector) != profile["otaSelector"]["length"]:
        raise BoardPackError("OTA selector initializer is not exactly 0x2000 bytes")
    first, second = selector[0:32], selector[0x1000:0x1020]
    if ota_sequence(first) != 1 or any(byte != ERASED for byte in first[4:28]):
        raise BoardPackError("OTA selector's first entry is not a plain, valid selection of the first slot")
    other = ota_sequence(second)
    if other is not None and other >= 1:
        raise BoardPackError("OTA selector's second entry could win the selection")
    if any(byte != ERASED for byte in selector[32:0x1000] + second[4:28] + selector[0x1020:]):
        raise BoardPackError("OTA selector has data outside its two sequence numbers and CRCs")


def crc32_le(data: bytes) -> int:
    """esp_rom_crc32_le(UINT32_MAX, data), the CRC of an otadata entry's sequence number."""

    # The ROM function inverts the seed on entry and the result on exit, so a seed of UINT32_MAX
    # starts the register at 0: zlib.crc32 with a previous value of 0xFFFFFFFF does the same.
    return zlib.crc32(data, 0xFFFFFFFF)


# --- Descriptor ----------------------------------------------------------------------------------


def descriptor_for(components: dict[str, bytes], source: dict[str, str], profile: dict[str, Any] = FEATHER) -> dict[str, Any]:
    entries = []
    offsets = {"bootloader": profile["bootloader"]["offset"], "partition-table": profile["partitionTable"]["offset"],
               "ota-selector": profile["otaSelector"]["offset"]}
    for name, file in COMPONENTS:
        data = components[name]
        entries.append({"name": name, "file": file, "offset": offsets[name], "length": len(data), "sha256": sha256_hex(data)})
    if is_chip_pack(profile):
        descriptor = {"schema": SCHEMA_V2, "packId": profile["packId"], "target": profile["target"]}
    else:
        descriptor = {"schema": SCHEMA, "packId": profile["packId"], "board": profile["board"]}
    descriptor.update({
        "chip": profile["chip"],
        "flash": profile["flash"],
        "security": profile["security"],
        "storage": profile["storage"],
        "environments": profile["environments"],
    })
    if is_chip_pack(profile):
        descriptor["layout"] = profile["layout"]
    descriptor.update({
        "application": profile["application"],
        "components": entries,
    })
    if "compatibilityHeader" in profile:
        descriptor["compatibilityHeader"] = profile["compatibilityHeader"]
    descriptor.update({
        "credentialRegion": profile["credentialRegion"],
        "otaSlots": profile["otaSlots"],
        "erased": "every byte of the composed image that no component, header or application covers",
        "source": source,
    })
    return descriptor


def encode_descriptor(descriptor: dict[str, Any]) -> bytes:
    return (json.dumps(descriptor, indent=2, ensure_ascii=True) + "\n").encode("ascii")


def load_pack(directory: Path, pack_id: str) -> tuple[dict[str, Any], dict[str, bytes], str]:
    """The pack the caller expects (pack_id), from directory: its descriptor's digest must be that
    pack's pinned one before anything else is read; then its components and structure are checked
    against the pack's reviewed profile."""

    pinned = PINNED_PACKS.get(pack_id)
    if pinned is None:
        raise BoardPackError(f"{pack_id} is not a released board pack")
    raw = (directory / DESCRIPTOR_FILE).read_bytes()
    if sha256_hex(raw) != pinned:
        raise BoardPackError(f"{directory} does not hold {pack_id}: its descriptor is not that pack's pinned one")
    descriptor = json.loads(raw)
    profile = PROFILES[pack_id]
    if not isinstance(descriptor, dict) or descriptor.get("packId") != pack_id:
        raise BoardPackError(f"{directory} does not hold {pack_id}")
    source = descriptor.get("source")
    if not isinstance(source, dict) or sorted(source) != SOURCE_KEYS or not all(isinstance(v, str) for v in source.values()):
        raise BoardPackError("the descriptor's source is not the four provenance strings")
    components = {}
    for name, file in COMPONENTS:
        components[name] = (directory / file).read_bytes()
    expected = descriptor_for(components, source, profile)
    if descriptor != expected or raw != encode_descriptor(expected):
        raise BoardPackError("descriptor is not exactly the reviewed profile with these components' hashes")
    check_bootloader(components["bootloader"], profile)
    check_partition_table(components["partition-table"], profile)
    check_ota_selector(components["ota-selector"], profile)
    return descriptor, components, pinned


# --- Composition ---------------------------------------------------------------------------------


def segment_ranges(app: bytes) -> list[tuple[int, int]]:
    """The file offsets of each segment's data in an application image check_application accepted."""

    cursor, ranges = 24, []
    for _ in range(app[1]):
        size = int.from_bytes(app[cursor + 4 : cursor + 8], "little")
        cursor += 8
        ranges.append((cursor, cursor + size))
        cursor += size
    return ranges


def image_profile(app: bytes) -> dict[str, Any]:
    """Extension 1 of the application's one image descriptor (src/NivaloBuildIdentity.h): the build
    profile's environment, the image kind and the board profile. Call after read_descriptor."""

    start = app.find(DESCRIPTOR_MAGIC)
    end = start + DESCRIPTOR_BYTES + EXTENSION_BYTES
    if not any(first <= start and end <= last for first, last in segment_ranges(app)):
        raise BoardPackError("the image descriptor and its extension do not lie inside one segment")
    extension = app[start + DESCRIPTOR_BYTES : end]
    if extension[:8] != EXTENSION_MAGIC:
        raise BoardPackError("the image descriptor has no extension: the SDK that built the application predates it")
    if int.from_bytes(app[end - 4 : end], "little") != fnv1a(app[start : end - 4]):
        raise BoardPackError("the image descriptor extension's check value is wrong")
    if extension[8] != 1:
        raise BoardPackError(f"the image descriptor extension has unknown version {extension[8]}")
    board = extension[12:44].rstrip(b"\0")
    if (
        extension[9] not in EXTENSION_ENVIRONMENTS
        or extension[10] not in EXTENSION_KINDS
        or extension[11] != 0
        or not re.fullmatch(rb"[a-z0-9-]*", board)
    ):
        raise BoardPackError("the image descriptor extension has an invalid field")
    return {
        "environment": EXTENSION_ENVIRONMENTS[extension[9]],
        "kind": EXTENSION_KINDS[extension[10]],
        "boardProfile": board.decode("ascii"),
    }


def check_application_for(app: bytes, environment: str, descriptor: dict[str, Any]) -> tuple[str, int]:
    """The signed OTA application, unchanged, for this pack's chip and flash and this environment."""

    if environment not in descriptor["environments"]:
        raise BoardPackError(f"the pack does not serve {environment}")
    chips = [name for name, chip_id in CHIP_IDS.items() if chip_id == descriptor["chip"]["imageChipId"]]
    try:
        check_application(app, chips[0])
        product, version = read_descriptor(app)
    except ImageError as error:
        raise BoardPackError(f"application: {error}") from error
    if not product:
        # Only a product image takes OTA updates; a USB-only image would leave the board stuck.
        raise BoardPackError("the application is USB-only (no firmware product ID), not an OTA release image")
    if int.from_bytes(app[12:14], "little") != descriptor["chip"]["imageChipId"]:
        raise BoardPackError("the application is for another chip")
    if app[3] >> 4 != descriptor["flash"]["imageSizeCode"]:
        raise BoardPackError("the application declares another flash size")
    check_flash_header(app, descriptor, "the application")
    check_revision_header(app, descriptor["chip"], "the application", application=True)
    if len(app) > descriptor["application"]["maximumLength"]:
        raise BoardPackError("the application does not fit an OTA slot")
    built = image_profile(app)
    required = descriptor["application"]["imageDescriptor"]
    if built["kind"] != required["kind"]:
        raise BoardPackError(f"the application is an {built['kind']} image, not an application")
    if built["environment"] is None:
        raise BoardPackError("the application has a developer profile: no environment, and its origin may be its own")
    if built["environment"] != environment:
        raise BoardPackError(f"the application was built for {built['environment']}, not {environment}")
    if built["boardProfile"] != required["boardProfile"]:
        raise BoardPackError(
            f"the application was built for board profile {built['boardProfile'] or '(none)'}, "
            f"not {required['boardProfile']}"
        )
    return product, version


def compose_bytes(directory: Path, app: bytes, environment: str, *, pack_id: str) -> tuple[bytes, dict[str, Any]]:
    descriptor, components, pack_sha256 = load_pack(directory, pack_id)
    product, version = check_application_for(app, environment, descriptor)
    base = descriptor["application"]["offset"]
    image = bytearray([ERASED]) * (base + len(app))
    header = descriptor.get("compatibilityHeader")
    if header is not None:
        image[header["offset"] : header["offset"] + header["length"]] = components["bootloader"][: header["length"]]
    for entry in descriptor["components"]:
        image[entry["offset"] : entry["offset"] + entry["length"]] = components[entry["name"]]
    image[base:] = app
    merged = bytes(image)
    inspect_composed(merged, descriptor, components, app)
    summary: dict[str, Any] = {
        "packId": descriptor["packId"],
        "packSha256": pack_sha256,
        "environment": environment,
        "productId": product,
        "securityVersion": version,
        "applicationOffset": base,
        "applicationLength": len(app),
        "applicationSha256": sha256_hex(app),
        "mergedLength": len(merged),
        "mergedSha256": sha256_hex(merged),
        "storage": descriptor["storage"],
    }
    if "target" in descriptor:
        summary["chipTarget"] = descriptor["target"]["id"]
        summary["layoutId"] = descriptor["layout"]["id"]
    return merged, summary


def inspect_composed(merged: bytes, descriptor: dict[str, Any], components: dict[str, bytes], app: bytes) -> None:
    """Every byte of a composed image: header, components, application, and erased everywhere else."""

    base = descriptor["application"]["offset"]
    if len(merged) != base + len(app) or merged[base:] != app:
        raise BoardPackError("the composed image does not end with exactly the application")
    covered = bytearray(len(merged))
    header = descriptor.get("compatibilityHeader")
    regions = [] if header is None else [(header["offset"], components["bootloader"][: header["length"]])]
    regions += [(entry["offset"], components[entry["name"]]) for entry in descriptor["components"]]
    regions.append((base, app))
    for offset, data in regions:
        if merged[offset : offset + len(data)] != data:
            raise BoardPackError(f"the composed image differs at 0x{offset:x}")
        for index in range(offset, offset + len(data)):
            if covered[index]:
                raise BoardPackError(f"two regions overlap at 0x{index:x}")
            covered[index] = 1
    for index, byte in enumerate(merged):
        if not covered[index] and byte != ERASED:
            raise BoardPackError(f"byte 0x{index:x} is outside every region and not erased")
    nvs = descriptor["credentialRegion"]
    if any(covered[nvs["offset"] : nvs["offset"] + nvs["length"]]) or any(
        byte != ERASED for byte in merged[nvs["offset"] : nvs["offset"] + nvs["length"]]
    ):
        raise BoardPackError("the credential region is not erased")


# --- Commands ------------------------------------------------------------------------------------


def create(pack: str, build: Path, framework: Path, output: Path, platform: str) -> str:
    profile = PROFILES.get(pack)
    if profile is None:
        raise BoardPackError(f"{pack} is not a reviewed board pack")
    version = json.loads((framework / "package.json").read_text(encoding="utf-8"))["version"]
    source = {
        "platform": platform,
        "framework": f"framework-arduinoespressif32@{version}",
        "partitions": profile["sourcePartitions"],
        "template": f"templates/platformio, environment {profile['templateEnvironment']}",
    }
    components = {
        "bootloader": (build / "bootloader.bin").read_bytes(),
        "partition-table": (build / "partitions.bin").read_bytes(),
        "ota-selector": (framework / "tools" / "partitions" / "boot_app0.bin").read_bytes(),
    }
    check_bootloader(components["bootloader"], profile)
    check_partition_table(components["partition-table"], profile)
    check_ota_selector(components["ota-selector"], profile)
    output.mkdir(parents=True, exist_ok=True)
    for name, file in COMPONENTS:
        (output / file).write_bytes(components[name])
    raw = encode_descriptor(descriptor_for(components, source, profile))
    (output / DESCRIPTOR_FILE).write_bytes(raw)
    return sha256_hex(raw)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    make = commands.add_parser("create", help="write a pack from a PlatformIO build of the board's template")
    make.add_argument("--pack", choices=sorted(PROFILES), required=True)
    make.add_argument("--build", type=Path, required=True, help=".pio/build/<environment> of the rendered template")
    make.add_argument("--framework", type=Path, required=True, help="the framework-arduinoespressif32 package directory")
    make.add_argument("--output", type=Path, required=True)
    make.add_argument("--platform", default="espressif32@7.0.1",
                      help="the platform the pack is made with, recorded in it (the released packs' platform)")
    check = commands.add_parser("verify", help="check a pack, and optionally compose it with an application")
    check.add_argument("pack", type=Path)
    check.add_argument("--pack-id", choices=sorted(PINNED_PACKS), required=True, help="the pack this directory must hold")
    source = check.add_mutually_exclusive_group()
    source.add_argument("--app", type=Path, help="an application image, as OTA delivers it")
    source.add_argument("--build", type=Path, help="a PlatformIO build directory: its partitions.bin must be the pack's")
    check.add_argument("--environment", choices=ENVIRONMENTS)
    merge = commands.add_parser("compose", help="write the factory image of a pack and an application")
    merge.add_argument("pack", type=Path)
    merge.add_argument("--pack-id", choices=sorted(PINNED_PACKS), required=True, help="the pack this directory must hold")
    merge.add_argument("--app", type=Path, required=True)
    merge.add_argument("--environment", choices=ENVIRONMENTS, required=True)
    merge.add_argument("--output", type=Path, required=True)
    arguments = parser.parse_args()
    try:
        if arguments.command == "create":
            digest = create(arguments.pack, arguments.build, arguments.framework, arguments.output, arguments.platform)
            print(f"wrote {arguments.output} ({DESCRIPTOR_FILE} sha256 {digest})")
        elif arguments.command == "verify":
            descriptor, components, digest = load_pack(arguments.pack, arguments.pack_id)
            print(f"{descriptor['packId']}: valid ({DESCRIPTOR_FILE} sha256 {digest})")
            app = arguments.app
            if arguments.build is not None:
                if (arguments.build / "partitions.bin").read_bytes() != components["partition-table"]:
                    raise BoardPackError(f"{arguments.build} was built for another partition table")
                app = arguments.build / "firmware.bin"
            if app is not None:
                if arguments.environment is None:
                    parser.error("--app and --build need --environment")
                _, summary = compose_bytes(arguments.pack, app.read_bytes(), arguments.environment, pack_id=arguments.pack_id)
                print(json.dumps(summary, indent=2))
        else:
            merged, summary = compose_bytes(
                arguments.pack, arguments.app.read_bytes(), arguments.environment, pack_id=arguments.pack_id
            )
            arguments.output.write_bytes(merged)
            print(json.dumps(summary, indent=2))
    except (BoardPackError, OSError, json.JSONDecodeError, KeyError) as error:
        raise SystemExit(f"board_pack: {error}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

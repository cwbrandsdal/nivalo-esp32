"""The factory board pack (docs/board-packs.md): a wrong composition writes the wrong board, the
wrong environment's credentials path, or a preloaded credential region, so each is refused."""

from __future__ import annotations

import hashlib
import itertools
from pathlib import Path
import re
import shutil
import sys
import tempfile
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))

from board_pack import (  # noqa: E402
    COMPONENTS,
    check_bootloader,
    DESCRIPTOR_FILE,
    EXTENSION_MAGIC,
    LAYOUTS,
    PROFILES,
    BoardPackError,
    check_ota_selector,
    check_partition_table,
    compose_bytes,
    descriptor_for,
    encode_descriptor,
    load_pack,
)
from inspect_firmware_image import DESCRIPTOR_MAGIC, fnv1a  # noqa: E402

FEATHER_ID = "featheresp32-r1"
PACK = ROOT / "board-packs" / FEATHER_ID
PRODUCT = b"00000000-0000-4000-8000-000000000001"
ENVIRONMENT_CODES = {"developer": 0, "staging": 1, "production": 2}


def image_descriptor(
    product: bytes = PRODUCT,
    security_version: int = 1,
    environment: str = "staging",
    kind: int = 0,
    board: bytes = b"featheresp32",
    fields: bytes | None = None,
) -> bytes:
    """The SDK's image descriptor with extension 1 (src/NivaloBuildIdentity.h)."""

    body = DESCRIPTOR_MAGIC + product.ljust(40, b"\0") + security_version.to_bytes(4, "little")
    head = body + fnv1a(body).to_bytes(4, "little")
    extension = EXTENSION_MAGIC + (fields or bytes([1, ENVIRONMENT_CODES[environment], kind, 0])) + board.ljust(32, b"\0")
    return head + extension + fnv1a(head + extension).to_bytes(4, "little")


def make_app(payload: bytes, chip_id: int = 0, size_byte: int = 0x20, mode: int = 2,
             revisions: tuple[int, int, int] = (0, 0, 0xFFFF)) -> bytes:
    """An Espressif application image with one segment, a valid checksum and an appended SHA-256.
    size_byte is header byte 3 (flash size code, frequency); mode is byte 2 (2: DIO); revisions are the
    header's legacy minimum major revision and its minimum and maximum full revision (bytes 14-18),
    as the toolchain writes them by default: no limit."""

    payload += b"\0" * (-len(payload) % 4)
    header = bytearray(24)
    header[0], header[1], header[2], header[3] = 0xE9, 1, mode, size_byte
    header[14] = revisions[0]
    header[15:17] = revisions[1].to_bytes(2, "little")
    header[17:19] = revisions[2].to_bytes(2, "little")
    header[4:8] = (0x400D0000).to_bytes(4, "little")
    header[8] = 0xEE
    header[12:14] = chip_id.to_bytes(2, "little")
    header[23] = 1
    image = bytes(header) + (0x3F400020).to_bytes(4, "little") + len(payload).to_bytes(4, "little") + payload
    checksum = 0xEF
    for byte in payload:
        checksum ^= byte
    image += b"\0" * (15 - len(image) % 16) + bytes([checksum])
    return image + hashlib.sha256(image).digest()


def app_for(environment: str, chip_id: int = 0, size_byte: int = 0x20, **descriptor: object) -> bytes:
    return make_app(
        b"code" + image_descriptor(environment=environment, **descriptor) + b"data",  # type: ignore[arg-type]
        chip_id=chip_id,
        size_byte=size_byte,
    )


class BoardPackTest(unittest.TestCase):
    def setUp(self) -> None:
        self.work = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.work)

    def copy_pack(self) -> Path:
        copy = Path(tempfile.mkdtemp(dir=self.work)) / "pack"
        shutil.copytree(PACK, copy)
        return copy

    def rewrite(self, pack: Path, name: str, data: bytes) -> None:
        """Replace one component and re-hash the descriptor, as someone editing the pack would."""

        file = dict(COMPONENTS)[name]
        (pack / file).write_bytes(data)
        descriptor, components, _ = load_pack(PACK, FEATHER_ID)
        components[name] = data
        (pack / DESCRIPTOR_FILE).write_bytes(encode_descriptor(descriptor_for(components, descriptor["source"])))

    def test_composes_the_exact_app_with_everything_else_erased(self) -> None:
        for pack_id, environment in itertools.product((FEATHER_ID, "featheresp32-r2"), ("staging", "production")):
            pack = ROOT / "board-packs" / pack_id
            app = app_for(environment)
            merged, summary = compose_bytes(pack, app, environment, pack_id=pack_id)
            _, components, _ = load_pack(pack, pack_id)
            self.assertEqual(merged[0x10000:], app)
            self.assertEqual(merged[0x1000 : 0x1000 + len(components["bootloader"])], components["bootloader"])
            self.assertEqual(merged[0x8000:0x8C00], components["partition-table"])
            self.assertEqual(merged[0xE000:0x10000], components["ota-selector"])
            self.assertEqual(merged[:16], components["bootloader"][:16])
            self.assertEqual(set(merged[16:0x1000]), {0xFF})
            self.assertEqual(set(merged[0x8C00:0xE000]), {0xFF}, "the credential region must be erased")
            self.assertEqual(summary["environment"], environment)
            self.assertEqual(summary["mergedSha256"], hashlib.sha256(merged).hexdigest())

    def test_refuses_an_app_for_the_other_environment(self) -> None:
        for built, target in (("staging", "production"), ("production", "staging")):
            with self.assertRaisesRegex(BoardPackError, f"built for {built}, not {target}"):
                compose_bytes(PACK, app_for(built), target, pack_id=FEATHER_ID)

    def test_refuses_sketch_data_that_spoofs_an_environment(self) -> None:
        # The environment comes only from the SDK's one descriptor, never from other bytes: not from
        # a marker-like string, not from a descriptor without an extension, not from a second one.
        head = image_descriptor()[:64]
        for app, reason in (
            (make_app(image_descriptor() + b"NIVALO-BUILD-ENVIRONMENT-V1:production\0"), "built for staging"),
            (make_app(head + b"NIVALO-BUILD-ENVIRONMENT-V1:production\0" + bytes(44)), "no extension"),
            (make_app(image_descriptor() + image_descriptor(environment="production")), "magic 2 times"),
        ):
            with self.assertRaisesRegex(BoardPackError, reason):
                compose_bytes(PACK, app, "production", pack_id=FEATHER_ID)

    def test_refuses_a_developer_profile_app(self) -> None:
        with self.assertRaisesRegex(BoardPackError, "developer profile"):
            compose_bytes(PACK, app_for("developer"), "staging", pack_id=FEATHER_ID)

    def test_refuses_an_app_for_another_board_profile(self) -> None:
        # nodemcu-32s: the Feather's chip, product and layout, but no board profile.
        for board, shown in ((b"", "(none)"), (b"esp32-s3-devkitc-1", "esp32-s3-devkitc-1"), (b"featheresp32x", "featheresp32x")):
            with self.assertRaisesRegex(BoardPackError, f"board profile {re.escape(shown)}, not featheresp32"):
                compose_bytes(PACK, app_for("staging", board=board), "staging", pack_id=FEATHER_ID)

    def test_refuses_an_evaluation_app(self) -> None:
        with self.assertRaisesRegex(BoardPackError, "evaluation image, not an application"):
            compose_bytes(PACK, app_for("staging", kind=1), "staging", pack_id=FEATHER_ID)

    def test_refuses_an_invalid_descriptor_extension(self) -> None:
        valid = image_descriptor()
        tampered = bytearray(valid)
        tampered[73] = 2  # production, without updating the check value
        for descriptor, reason in (
            (bytes(tampered), "check value"),
            (image_descriptor(fields=bytes([2, 1, 0, 0])), "unknown version 2"),
            (image_descriptor(fields=bytes([1, 3, 0, 0])), "invalid field"),
            (image_descriptor(fields=bytes([1, 1, 0, 1])), "invalid field"),
            (image_descriptor(board=b"Feather ESP32"), "invalid field"),
        ):
            with self.assertRaisesRegex(BoardPackError, reason):
                compose_bytes(PACK, make_app(descriptor), "staging", pack_id=FEATHER_ID)

    def test_refuses_a_usb_only_app(self) -> None:
        with self.assertRaisesRegex(BoardPackError, "USB-only"):
            compose_bytes(PACK, app_for("staging", product=b"", security_version=0), "staging", pack_id=FEATHER_ID)

    def test_refuses_an_app_for_another_chip_flash_size_or_slot(self) -> None:
        for app, reason in (
            (app_for("staging", chip_id=0x0009), "chip ID 0x0009"),
            (app_for("staging", size_byte=0x30), "another flash size"),
            (make_app(image_descriptor() + bytes(0x140000)), "OTA slot"),
        ):
            with self.assertRaisesRegex(BoardPackError, reason):
                compose_bytes(PACK, app, "staging", pack_id=FEATHER_ID)

    def test_refuses_a_pack_under_another_packs_name(self) -> None:
        # The C3 pack copied to the S3 pack's path: the caller expects the S3 pack, so it is refused
        # before anything in it is used, and a C3 app never composes there.
        swapped = Path(tempfile.mkdtemp(dir=self.work)) / "esp32-s3-devkitc-1-r1"
        shutil.copytree(ROOT / "board-packs" / "esp32-c3-devkitm-1-r1", swapped)
        app = app_for("staging", chip_id=0x0005, size_byte=0x2F, board=b"esp32-c3-devkitm-1")
        for expected in ("esp32-s3-devkitc-1-r1", FEATHER_ID):
            with self.assertRaisesRegex(BoardPackError, "pinned"):
                compose_bytes(swapped, app, "staging", pack_id=expected)
        # The real pack under the wrong expectation, and an unknown pack ID, are refused too.
        with self.assertRaisesRegex(BoardPackError, "pinned"):
            load_pack(PACK, "esp32-c3-devkitm-1-r1")
        with self.assertRaisesRegex(BoardPackError, "not a released board pack"):
            load_pack(PACK, "featheresp32-r3")
        # The same copy under its own expectation composes: the bytes are the C3 pack's.
        compose_bytes(swapped, app, "staging", pack_id="esp32-c3-devkitm-1-r1")

    def test_refuses_a_component_that_does_not_match_its_hash(self) -> None:
        pack = self.copy_pack()
        bootloader = bytearray((pack / "bootloader.bin").read_bytes())
        bootloader[100] ^= 1
        (pack / "bootloader.bin").write_bytes(bytes(bootloader))
        with self.assertRaisesRegex(BoardPackError, "descriptor"):
            load_pack(pack, FEATHER_ID)

    def test_refuses_a_descriptor_that_widens_the_reviewed_profile(self) -> None:
        original = (PACK / DESCRIPTOR_FILE).read_text(encoding="ascii")
        for old, new in (('"production"\n', '"production",\n    "development"\n'), ('"offset": 36864', '"offset": 40960')):
            pack = self.copy_pack()
            self.assertIn(old, original)
            (pack / DESCRIPTOR_FILE).write_text(original.replace(old, new, 1), encoding="ascii", newline="\n")
            with self.assertRaises(BoardPackError):
                load_pack(pack, FEATHER_ID)

    def test_refuses_a_rehashed_partition_table_with_another_layout(self) -> None:
        pack = self.copy_pack()
        table = bytearray((PACK / "partitions.bin").read_bytes())
        table[0x48:0x4C] = (0x180000).to_bytes(4, "little")  # app0, the third entry, grows past app1
        table[0xD0:0xE0] = hashlib.md5(bytes(table[:0xC0])).digest()
        self.rewrite(pack, "partition-table", bytes(table))
        with self.assertRaisesRegex(BoardPackError, "pinned"):
            load_pack(pack, FEATHER_ID)
        with self.assertRaisesRegex(BoardPackError, "reviewed layout"):
            check_partition_table(bytes(table), PROFILES[FEATHER_ID])

    def test_refuses_a_rehashed_ota_selector_that_boots_the_second_slot(self) -> None:
        pack = self.copy_pack()
        selector = bytearray((PACK / "otadata.bin").read_bytes())
        selector[0:4] = (2).to_bytes(4, "little")
        selector[28:32] = zlib.crc32(bytes(selector[0:4]), 0xFFFFFFFF).to_bytes(4, "little")
        self.rewrite(pack, "ota-selector", bytes(selector))
        with self.assertRaisesRegex(BoardPackError, "pinned"):
            load_pack(pack, FEATHER_ID)
        with self.assertRaisesRegex(BoardPackError, "first slot"):
            check_ota_selector(bytes(selector), PROFILES[FEATHER_ID])


# The S3 and C3 packs: their own chip, flash size, slot and board profile, and the bootloader at 0x0.
KITS = (
    # pack, image chip ID, header size byte (flash size code << 4 | 80 MHz), board profile, slot
    ("esp32-s3-devkitc-1-r1", 0x0009, 0x3F, b"esp32-s3-devkitc-1", 0x330000),
    ("esp32-c3-devkitm-1-r1", 0x0005, 0x2F, b"esp32-c3-devkitm-1", 0x140000),
    ("esp32-c3-devkitm-1-r2", 0x0005, 0x2F, b"esp32-c3-devkitm-1", 0x1E0000),
)


class KitPackTest(unittest.TestCase):
    def test_composes_with_the_bootloader_at_zero_and_nvs_erased(self) -> None:
        for pack_id, chip, size, board, _ in KITS:
            pack = ROOT / "board-packs" / pack_id
            for environment in ("staging", "production"):
                app = app_for(environment, chip_id=chip, size_byte=size, board=board)
                merged, _ = compose_bytes(pack, app, environment, pack_id=pack_id)
                _, components, _ = load_pack(pack, pack_id)
                bootloader = components["bootloader"]
                self.assertEqual(merged[: len(bootloader)], bootloader, pack_id)
                self.assertEqual(set(merged[len(bootloader) : 0x8000]), {0xFF}, pack_id)
                self.assertEqual(merged[0x8000:0x8C00], components["partition-table"], pack_id)
                self.assertEqual(set(merged[0x8C00:0xE000]), {0xFF}, f"{pack_id}: the credential region must be erased")
                self.assertEqual(merged[0xE000:0x10000], components["ota-selector"], pack_id)
                self.assertEqual(merged[0x10000:], app, pack_id)

    def test_refuses_another_kit_chip_flash_size_or_board(self) -> None:
        for pack_id, chip, size, board, _ in KITS:
            pack = ROOT / "board-packs" / pack_id
            for app, reason in (
                (app_for("staging", chip_id=0x0000, size_byte=size, board=board), "chip ID 0x0000"),
                (app_for("staging", chip_id=chip ^ 0x000C, size_byte=size, board=board), "chip ID"),
                (app_for("staging", chip_id=chip, size_byte=size ^ 0x10, board=board), "another flash size"),
                (app_for("staging", chip_id=chip, size_byte=size, board=b"featheresp32"), "board profile featheresp32"),
                (app_for("staging", chip_id=chip, size_byte=size, board=b""), r"board profile \(none\)"),
            ):
                with self.assertRaisesRegex(BoardPackError, reason, msg=pack_id):
                    compose_bytes(pack, app, "staging", pack_id=pack_id)

    def test_takes_an_app_up_to_its_own_slot_only(self) -> None:
        for pack_id, chip, size, board, slot in KITS:
            pack = ROOT / "board-packs" / pack_id
            # An image that fills the slot exactly composes; 16 bytes more (the next valid image
            # length) is refused.
            exact = app_of_length(slot, chip, size, board)
            merged, summary = compose_bytes(pack, exact, "staging", pack_id=pack_id)
            self.assertEqual((len(exact), summary["applicationLength"], len(merged)), (slot, slot, 0x10000 + slot), pack_id)
            over = app_of_length(slot + 16, chip, size, board)
            with self.assertRaisesRegex(BoardPackError, "OTA slot", msg=pack_id):
                compose_bytes(pack, over, "staging", pack_id=pack_id)


# The two layouts of the 4 MiB kits: r1 (default.csv, 0x140000 slots) and r2 (min_spiffs.csv,
# 0x1E0000 slots). OTA can't change a partition table, so a device keeps the layout it was installed
# with, and an image may go only where it fits.
FOUR_MB = (
    # board profile, image chip ID, header size byte, r1, r2
    (b"featheresp32", 0x0000, 0x20, "featheresp32-r1", "featheresp32-r2"),
    (b"esp32-c3-devkitm-1", 0x0005, 0x2F, "esp32-c3-devkitm-1-r1", "esp32-c3-devkitm-1-r2"),
)


class FourMegabyteLayoutTest(unittest.TestCase):
    def test_an_image_that_fits_r1_installs_on_both_and_a_larger_one_only_on_r2(self) -> None:
        for board, chip, size, r1, r2 in FOUR_MB:
            fits_r1 = app_of_length(0x140000, chip, size, board)
            larger = app_of_length(0x140000 + 16, chip, size, board)
            for pack_id in (r1, r2):
                compose_bytes(ROOT / "board-packs" / pack_id, fits_r1, "staging", pack_id=pack_id)
            with self.assertRaisesRegex(BoardPackError, "OTA slot", msg=r1):
                compose_bytes(ROOT / "board-packs" / r1, larger, "staging", pack_id=r1)
            compose_bytes(ROOT / "board-packs" / r2, larger, "staging", pack_id=r2)
            # r2's own slot: exactly full composes, 16 bytes more is refused.
            compose_bytes(ROOT / "board-packs" / r2, app_of_length(0x1E0000, chip, size, board), "staging", pack_id=r2)
            with self.assertRaisesRegex(BoardPackError, "OTA slot", msg=r2):
                compose_bytes(ROOT / "board-packs" / r2, app_of_length(0x1E0000 + 16, chip, size, board), "staging", pack_id=r2)

    def test_never_takes_one_revision_for_the_other(self) -> None:
        # The r2 pack where r1 is expected, or the reverse, is refused before anything in it is used.
        for _, _, _, r1, r2 in FOUR_MB:
            for directory, expected in ((r1, r2), (r2, r1)):
                with self.assertRaisesRegex(BoardPackError, "pinned", msg=f"{directory} as {expected}"):
                    load_pack(ROOT / "board-packs" / directory, expected)


# The chip packs (schema v2): the template's chip target recipes. Each target: its pack, image chip ID,
# header byte 3 (4 MiB at 80 MHz, the stock libraries' flash clock, in the chip's code: 0x0 on the C6, so one
# chip's header is another flash recipe for the other) and where its second-stage loader goes.
CHIP_TARGETS = (
    ("esp32", "esp32-min4m-r1", 0x0000, 0x2F, 0x1000),
    ("esp32s2", "esp32s2-min4m-r1", 0x0002, 0x2F, 0x1000),
    ("esp32s3", "esp32s3-min4m-r1", 0x0009, 0x2F, 0x0),
    ("esp32c3", "esp32c3-min4m-r1", 0x0005, 0x2F, 0x0),
    ("esp32c6", "esp32c6-min4m-r1", 0x000D, 0x20, 0x0),
)


class ChipPackTest(unittest.TestCase):
    def test_composes_each_target_with_its_loader_layout_and_nvs_erased(self) -> None:
        for target, pack_id, chip, size, loader in CHIP_TARGETS:
            pack = ROOT / "board-packs" / pack_id
            for environment in ("staging", "production"):
                app = app_for(environment, chip_id=chip, size_byte=size, board=target.encode())
                merged, summary = compose_bytes(pack, app, environment, pack_id=pack_id)
                _, components, _ = load_pack(pack, pack_id)
                bootloader = components["bootloader"]
                self.assertEqual(merged[loader : loader + len(bootloader)], bootloader, pack_id)
                if loader == 0x1000:
                    # The ESP32 and S2 rule: the loader's first 16 bytes at 0, the rest of that sector erased.
                    self.assertEqual(merged[:16], bootloader[:16], pack_id)
                    self.assertEqual(set(merged[16:0x1000]), {0xFF}, pack_id)
                self.assertEqual(set(merged[loader + len(bootloader) : 0x8000]), {0xFF}, pack_id)
                self.assertEqual(merged[0x8000:0x8C00], components["partition-table"], pack_id)
                self.assertEqual(set(merged[0x8C00:0xE000]), {0xFF}, f"{pack_id}: the credential region must be erased")
                self.assertEqual(merged[0xE000:0x10000], components["ota-selector"], pack_id)
                self.assertEqual(merged[0x10000:], app, pack_id)
                self.assertEqual((summary["chipTarget"], summary["layoutId"]), (target, "min4m-v1"), pack_id)
            # The table the pack installs is the layout the device reports: its whole 0xc00 bytes.
            self.assertEqual(hashlib.sha256(components["partition-table"]).hexdigest(),
                             LAYOUTS["min4m-v1"]["partitionTableSha256"], pack_id)

    def test_refuses_another_chips_image(self) -> None:
        for (target, pack_id, _, _, _), (other, _, chip, size, _) in itertools.permutations(CHIP_TARGETS, 2):
            pack = ROOT / "board-packs" / pack_id
            for board in (target.encode(), other.encode()):
                with self.assertRaises(BoardPackError, msg=f"{other} image, board {board!r}, into {pack_id}"):
                    compose_bytes(pack, app_for("production", chip_id=chip, size_byte=size, board=board), "production",
                                  pack_id=pack_id)

    def test_refuses_an_older_generic_image_or_a_kits(self) -> None:
        # Only a chip-target recipe's build (NIVALO_PORTABLE_TARGET=1) names its chip target. Any other build
        # without a board profile leaves the field empty: an older SDK's, or a legacy project's with the very
        # same header settings (the advanced sketch's Feather build, default.csv); a kit's image names its kit.
        for target, pack_id, chip, size, _ in CHIP_TARGETS:
            pack = ROOT / "board-packs" / pack_id
            for board, reason in ((b"", r"board profile \(none\)"), (b"esp32-s3-devkitc-1", "board profile esp32-s3"),
                                  (b"featheresp32", "board profile featheresp32")):
                with self.assertRaisesRegex(BoardPackError, reason, msg=pack_id):
                    compose_bytes(pack, app_for("production", chip_id=chip, size_byte=size, board=board), "production",
                                  pack_id=pack_id)

    def test_refuses_another_flash_recipe_or_a_larger_image(self) -> None:
        for target, pack_id, chip, size, _ in CHIP_TARGETS:
            pack = ROOT / "board-packs" / pack_id
            board = target.encode()
            for app, reason in (
                (make_app(b"code" + image_descriptor(environment="staging", board=board), chip, size, mode=0), "dio flash"),
                (make_app(b"code" + image_descriptor(environment="staging", board=board), chip, size ^ 0x0F), "MHz flash"),
                (make_app(b"code" + image_descriptor(environment="staging", board=board), chip, (size & 0x0F) | 0x30),
                 "another flash size"),
                (app_of_length(0x1E0000 + 16, chip, size, board), "OTA slot"),
            ):
                with self.assertRaisesRegex(BoardPackError, reason, msg=pack_id):
                    compose_bytes(pack, app, "staging", pack_id=pack_id)
            # Exactly a full slot composes.
            compose_bytes(pack, app_of_length(0x1E0000, chip, size, board), "staging", pack_id=pack_id)

    def test_refuses_one_targets_pack_for_another(self) -> None:
        for (_, directory, _, _, _), (_, expected, _, _, _) in itertools.permutations(CHIP_TARGETS, 2):
            with self.assertRaisesRegex(BoardPackError, "pinned", msg=f"{directory} as {expected}"):
                load_pack(ROOT / "board-packs" / directory, expected)

    def test_refuses_an_image_or_loader_for_fewer_revisions(self) -> None:
        # The installer checks the chip against the pack's revision range; a header that lets fewer run
        # would let it erase a board whose application or bootloader then refuses to start.
        for target, pack_id, chip, size, _ in CHIP_TARGETS:
            pack = ROOT / "board-packs" / pack_id
            board = target.encode()
            descriptor = image_descriptor(environment="staging", board=board)
            compose_bytes(pack, make_app(b"code" + descriptor, chip, size), "staging", pack_id=pack_id)
            # (legacy byte, full minimum, full maximum), by esptool 4.11's and ESP-IDF 4.4.7's rules.
            for revisions, reason in (
                ((0, 300, 0xFFFF), r"refused on chip revision v0\.\d+ by esptool"),
                # Only the legacy byte: the major revision, on the C3 the minor one (v1.0's is 0).
                ((1, 0, 0xFFFF), r"refused on chip revision v[01]\.\d+ by esptool"),
                ((0, 0, 50), r"refused on chip revision v0\.51 by esptool"),
            ):
                with self.assertRaisesRegex(BoardPackError, reason, msg=f"{pack_id} {revisions}"):
                    compose_bytes(pack, make_app(b"code" + descriptor, chip, size, revisions=revisions), "staging",
                                  pack_id=pack_id)
            _, components, _ = load_pack(pack, pack_id)
            loader = bytearray(components["bootloader"])
            loader[15:17] = (300).to_bytes(2, "little")
            loader[-32:] = hashlib.sha256(bytes(loader[:-32])).digest()
            with self.assertRaisesRegex(BoardPackError, "bootloader is refused on chip revision", msg=pack_id):
                check_bootloader(bytes(loader), PROFILES[pack_id])

    def test_composes_an_image_whose_revisions_cover_the_packs(self) -> None:
        # Headers that admit every revision the pack serves, though not the toolchain's 0/0/0xffff: no
        # full fields at all (all zero; esptool reads a maximum of 0 as no full fields, the loader as
        # unset), and on the C3 its exact range with the legacy byte at its minor revision, 3.
        cases = [(target, pack_id, chip, size, (0, 0, 0)) for target, pack_id, chip, size, _ in CHIP_TARGETS]
        cases.append(("esp32c3", "esp32c3-min4m-r1", 0x0005, 0x2F, (3, 3, 199)))
        for target, pack_id, chip, size, revisions in cases:
            descriptor = image_descriptor(environment="staging", board=target.encode())
            compose_bytes(ROOT / "board-packs" / pack_id, make_app(b"code" + descriptor, chip, size, revisions=revisions),
                          "staging", pack_id=pack_id)
        # The C3 kit packs serve the same range.
        for pack_id in ("esp32-c3-devkitm-1-r1", "esp32-c3-devkitm-1-r2"):
            _, components, _ = load_pack(ROOT / "board-packs" / pack_id, pack_id)
            loader = bytearray(components["bootloader"])
            loader[14:19] = bytes([3]) + (3).to_bytes(2, "little") + (199).to_bytes(2, "little")
            loader[-32:] = hashlib.sha256(bytes(loader[:-32])).digest()
            check_bootloader(bytes(loader), PROFILES[pack_id])
        # But the C3's legacy byte alone (full fields unset) is a minor revision on every major: v1.0
        # (minor 0) refuses an image that requires 3.
        with self.assertRaisesRegex(BoardPackError, r"refused on chip revision v1\.0 by esptool"):
            compose_bytes(ROOT / "board-packs" / "esp32c3-min4m-r1",
                          make_app(b"code" + image_descriptor(environment="staging", board=b"esp32c3"), 0x0005, 0x2F,
                                   revisions=(3, 0, 0xFFFF)),
                          "staging", pack_id="esp32c3-min4m-r1")

    def test_refuses_a_table_that_is_not_the_layout(self) -> None:
        profile = PROFILES["esp32-min4m-r1"]
        table = (ROOT / "board-packs" / "esp32-min4m-r1" / "partitions.bin").read_bytes()
        check_partition_table(table, profile)
        other = {**profile, "layout": {**profile["layout"], "partitionTableSha256": "00" * 32}}
        with self.assertRaisesRegex(BoardPackError, "not layout min4m-v1"):
            check_partition_table(table, other)
        # default.csv's table (the 4 MiB kits' r1) is not min4m-v1.
        with self.assertRaisesRegex(BoardPackError, "not the reviewed layout"):
            check_partition_table((ROOT / "board-packs" / "featheresp32-r1" / "partitions.bin").read_bytes(), profile)


def app_of_length(length: int, chip: int, size: int, board: bytes) -> bytes:
    """A one-segment staging application of exactly length bytes (a multiple of 16): 24 header bytes,
    8 for the segment header, the payload, 15 padding bytes, the checksum and the SHA-256 take 80
    bytes besides a payload whose length is a multiple of 16."""

    descriptor = image_descriptor(board=board)
    app = make_app(descriptor + bytes(length - 80 - len(descriptor)), chip_id=chip, size_byte=size)
    assert len(app) == length, (len(app), length)
    return app


if __name__ == "__main__":
    unittest.main()

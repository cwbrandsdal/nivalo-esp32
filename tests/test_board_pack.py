"""The factory board pack (docs/board-packs.md): a wrong composition writes the wrong board, the
wrong environment's credentials path, or a preloaded credential region, so each is refused."""

from __future__ import annotations

import hashlib
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))

from board_pack import (  # noqa: E402
    COMPONENTS,
    DESCRIPTOR_FILE,
    BoardPackError,
    compose_bytes,
    descriptor_for,
    encode_descriptor,
    load_pack,
)
from inspect_firmware_image import DESCRIPTOR_MAGIC, fnv1a  # noqa: E402

PACK = ROOT / "board-packs" / "featheresp32-r1"
PRODUCT = b"00000000-0000-4000-8000-000000000001"


def image_descriptor(product: bytes = PRODUCT, security_version: int = 1) -> bytes:
    body = DESCRIPTOR_MAGIC + product.ljust(40, b"\0") + security_version.to_bytes(4, "little")
    return body + fnv1a(body).to_bytes(4, "little")


def make_app(payload: bytes, chip_id: int = 0, size_byte: int = 0x20) -> bytes:
    """An Espressif application image with one segment, a valid checksum and an appended SHA-256."""

    payload += b"\0" * (-len(payload) % 4)
    header = bytearray(24)
    header[0], header[1], header[2], header[3] = 0xE9, 1, 2, size_byte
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


def app_for(environment: str, **options: object) -> bytes:
    marker = b"NIVALO-BUILD-ENVIRONMENT-V1:" + environment.encode() + b"\0"
    return make_app(image_descriptor() + b"code" + marker, **options)  # type: ignore[arg-type]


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
        descriptor, components, _ = load_pack(PACK)
        components[name] = data
        (pack / DESCRIPTOR_FILE).write_bytes(encode_descriptor(descriptor_for(components, descriptor["source"])))

    def test_composes_the_exact_app_with_everything_else_erased(self) -> None:
        for environment in ("staging", "production"):
            app = app_for(environment)
            merged, summary = compose_bytes(PACK, app, environment)
            _, components, _ = load_pack(PACK)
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
                compose_bytes(PACK, app_for(built), target)

    def test_refuses_an_app_without_exactly_one_known_environment_marker(self) -> None:
        marker = b"NIVALO-BUILD-ENVIRONMENT-V1:"
        for payload in (
            image_descriptor() + b"no marker",
            image_descriptor() + marker + b"staging\0" + marker + b"staging\0",
            image_descriptor() + marker + b"development\0",
        ):
            with self.assertRaises(BoardPackError):
                compose_bytes(PACK, make_app(payload), "staging")

    def test_refuses_a_usb_only_app(self) -> None:
        app = make_app(image_descriptor(b"", 0) + b"NIVALO-BUILD-ENVIRONMENT-V1:staging\0")
        with self.assertRaisesRegex(BoardPackError, "USB-only"):
            compose_bytes(PACK, app, "staging")

    def test_refuses_an_app_for_another_chip_flash_size_or_slot(self) -> None:
        for app, reason in (
            (app_for("staging", chip_id=0x0009), "chip ID 0x0009"),
            (app_for("staging", size_byte=0x30), "another flash size"),
            (make_app(image_descriptor() + b"NIVALO-BUILD-ENVIRONMENT-V1:staging\0" + bytes(0x140000)), "OTA slot"),
        ):
            with self.assertRaisesRegex(BoardPackError, reason):
                compose_bytes(PACK, app, "staging")

    def test_refuses_a_component_that_does_not_match_its_hash(self) -> None:
        pack = self.copy_pack()
        bootloader = bytearray((pack / "bootloader.bin").read_bytes())
        bootloader[100] ^= 1
        (pack / "bootloader.bin").write_bytes(bytes(bootloader))
        with self.assertRaisesRegex(BoardPackError, "descriptor"):
            load_pack(pack)

    def test_refuses_a_descriptor_that_widens_the_reviewed_profile(self) -> None:
        original = (PACK / DESCRIPTOR_FILE).read_text(encoding="ascii")
        for old, new in (('"production"\n', '"production",\n    "development"\n'), ('"offset": 36864', '"offset": 40960')):
            pack = self.copy_pack()
            self.assertIn(old, original)
            (pack / DESCRIPTOR_FILE).write_text(original.replace(old, new, 1), encoding="ascii", newline="\n")
            with self.assertRaises(BoardPackError):
                load_pack(pack)

    def test_refuses_a_rehashed_partition_table_with_another_layout(self) -> None:
        pack = self.copy_pack()
        table = bytearray((PACK / "partitions.bin").read_bytes())
        table[0x48:0x4C] = (0x180000).to_bytes(4, "little")  # app0, the third entry, grows past app1
        table[0xD0:0xE0] = hashlib.md5(bytes(table[:0xC0])).digest()
        self.rewrite(pack, "partition-table", bytes(table))
        with self.assertRaisesRegex(BoardPackError, "reviewed layout"):
            load_pack(pack)

    def test_refuses_a_rehashed_ota_selector_that_boots_the_second_slot(self) -> None:
        pack = self.copy_pack()
        selector = bytearray((PACK / "otadata.bin").read_bytes())
        selector[0:4] = (2).to_bytes(4, "little")
        selector[28:32] = zlib.crc32(bytes(selector[0:4]), 0xFFFFFFFF).to_bytes(4, "little")
        self.rewrite(pack, "ota-selector", bytes(selector))
        with self.assertRaisesRegex(BoardPackError, "first slot"):
            load_pack(pack)


if __name__ == "__main__":
    unittest.main()

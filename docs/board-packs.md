# Factory board packs

A board pack is the boot side of a factory image: the bootloader, the partition
table and the OTA selector initializer, with their exact offsets and hashes,
the allowed chip, flash and security configuration, the storage policy and the
environments it may serve. A **chip pack** (schema `nivalo.board-pack.v2`,
"Chip packs" below) is one for a chip target and its layout, for any board that
carries the chip: the default path. A **kit pack** (`nivalo.board-pack.v1`) is
one for a reviewed reference kit, kept for the devices and projects that use
them. The
platform composes a USB install image from a pack and the **exact** signed
application that OTA delivers, with no PlatformIO or Python of its own.

`scripts/board_pack.py` creates, verifies and composes packs. Its `compose`
is the reference for the platform's composition below. It never signs,
uploads or writes to a device.

## Packs

| Pack | Board | Chip | Revisions | Flash | Layout: each OTA slot |
| --- | --- | --- | --- | --- | --- |
| `esp32-min4m-r1` | any (chip target `esp32`) | original ESP32, dual-core | v0.0 to v3.99 | at least 4 MiB; DIO, 80 MHz | `min4m-v1`: 1,920 KiB |
| `esp32s2-min4m-r1` | any (`esp32s2`) with PSRAM; GPIO26 reserved | ESP32-S2 | v0.0 to v1.99 | at least 4 MiB; DIO, 80 MHz | `min4m-v1`: 1,920 KiB |
| `esp32s3-min4m-r1` | any (`esp32s3`) | ESP32-S3 | v0.0 to v0.99 | at least 4 MiB; DIO, 80 MHz | `min4m-v1`: 1,920 KiB |
| `esp32c3-min4m-r1` | any (`esp32c3`) | ESP32-C3 | v0.3 to v1.99 | at least 4 MiB; DIO, 80 MHz | `min4m-v1`: 1,920 KiB |
| `esp32c6-min4m-r1` | any (`esp32c6`) | ESP32-C6 | v0.0 to v0.99 | at least 4 MiB; DIO, 80 MHz | `min4m-v1`: 1,920 KiB |
| `featheresp32-r1` | Adafruit HUZZAH32 ESP32 Feather (`featheresp32`) | original ESP32: ESP32-D0WD, ESP32-D0WDQ6, ESP32-D0WD-V3 | (not declared) | 4 MiB | `default.csv`: 1,280 KiB |
| `featheresp32-r2` | the same | the same | (not declared) | 4 MiB | `min_spiffs.csv`: 1,920 KiB |
| `esp32-s3-devkitc-1-r1` | Espressif ESP32-S3-DevKitC-1-N8 (`esp32-s3-devkitc-1`): ESP32-S3-WROOM-1-N8, no PSRAM | `ESP32-S3 (QFN56)` | v0.0 to v0.99 | 8 MiB, quad, external | `default_8MB.csv`: 3,264 KiB |
| `esp32-c3-devkitm-1-r1` | Espressif ESP32-C3-DevKitM-1 (`esp32-c3-devkitm-1`): ESP32-C3-MINI-1 | `ESP32-C3 (QFN32)`, the ESP32-C3FN4 | v0.3 to v1.99 | 4 MiB, in package | `default.csv`: 1,280 KiB |
| `esp32-c3-devkitm-1-r2` | the same | the same | v0.3 to v1.99 | 4 MiB, in package | `min_spiffs.csv`: 1,920 KiB |

Each pack is a directory under `board-packs/` with four files:
`board-pack.json` (the descriptor), `bootloader.bin`, `partitions.bin` and
`otadata.bin`. The starter template's layout for each kit is its newest pack's:
`featheresp32-r2`, `esp32-s3-devkitc-1-r1` and `esp32-c3-devkitm-1-r2` (see
"The 4 MiB kits: r1 and r2"). Every offset was read from the toolchain a
pack was made with (Arduino-ESP32 2.0.17, whose bootloaders they carry, and
for `esp32c6-min4m-r1` the pinned 4.0.0, whose own bootloader it carries: no
older one runs a C6. The offsets are the SDK's
`CONFIG_BOOTLOADER_OFFSET_IN_FLASH` and `CONFIG_PARTITION_TABLE_OFFSET`, and
the pack's partition CSV in the core's `tools/partitions`), never carried
over from another chip. The pinned core's are the same. The Feather packs declare no `chip.revisions`: r1 predates
the member, and r2 keeps r1's chip.

The chip variants are the descriptions the pinned esptool reports
(`get_chip_description()`, without the revision). Only those the kit is known
to carry are listed. The revisions are the core's prebuilt libraries'
(`CONFIG_ESP32S3_REV_MIN_FULL` 0 and `REV_MAX_FULL` 99;
`CONFIG_ESP32C3_REV_MIN_FULL` 3 and `REV_MAX_FULL` 199; `CONFIG_ESP32C6_REV_MIN_FULL`
0 and `REV_MAX_FULL` 99). The image headers the
toolchain writes don't enforce them (minimum 0, maximum 65535), so the
installer must check the revision the chip reports: a C3 below v0.3 would run
code built for v0.3. The other way round is checked here: `verify` and
`compose` refuse a bootloader or an application whose header admits fewer
revisions than the pack declares (a higher minimum or a lower maximum), since
the installer would then erase a board the image refuses to start on.

### `featheresp32-r1` (`default.csv`)

| Offset | Length | Content |
| --- | --- | --- |
| `0x0` | 16 | compatibility header: the bootloader's first 16 bytes; the rest of the sector is erased |
| `0x1000` | 17,568 | second-stage bootloader (must end before `0x8000`) |
| `0x8000` | `0xc00` | partition table, ESP-IDF MD5 entry included |
| `0x9000` | `0x5000` | `nvs`, the credential region: **always erased** |
| `0xe000` | `0x2000` | `otadata`: the OTA selector initializer, which boots `app0` |
| `0x10000` | up to `0x140000` | `app0`: the application, exactly as OTA delivers it |
| `0x150000` | `0x140000` | `app1`, the other OTA slot (not written) |
| `0x290000`, `0x3f0000` | | `spiffs`, `coredump` (not written) |

The original ESP32 boots the real bootloader at `0x1000`. The compatibility
header fills only the otherwise unused start of the first sector.

### `esp32-s3-devkitc-1-r1` (`default_8MB.csv`)

| Offset | Length | Content |
| --- | --- | --- |
| `0x0` | 15,104 | second-stage bootloader (DIO, 80 MHz, 8 MiB in its header; must end before `0x8000`) |
| `0x8000` | `0xc00` | partition table, ESP-IDF MD5 entry included |
| `0x9000` | `0x5000` | `nvs`, the credential region: **always erased** |
| `0xe000` | `0x2000` | `otadata`: boots `app0` |
| `0x10000` | up to `0x330000` | `app0`: the application, exactly as OTA delivers it |
| `0x340000` | `0x330000` | `app1` (not written) |
| `0x670000`, `0x7f0000` | | `spiffs`, `coredump` (not written) |

### `esp32-c3-devkitm-1-r1` (`default.csv`)

| Offset | Length | Content |
| --- | --- | --- |
| `0x0` | 13,248 | second-stage bootloader (DIO, 80 MHz, 4 MiB in its header; must end before `0x8000`) |
| `0x8000` | `0xc00` | partition table: the same bytes as `featheresp32-r1`'s |
| `0x9000` | `0x5000` | `nvs`, the credential region: **always erased** |
| `0xe000` | `0x2000` | `otadata`: boots `app0` |
| `0x10000` | up to `0x140000` | `app0`: the application, exactly as OTA delivers it |
| `0x150000` | `0x140000` | `app1` (not written) |
| `0x290000`, `0x3f0000` | | `spiffs`, `coredump` (not written) |

### `featheresp32-r2` and `esp32-c3-devkitm-1-r2` (`min_spiffs.csv`)

Each is its kit's r1 with the core's `min_spiffs.csv` layout. Below `0x10000`
nothing moves: the bootloader, the OTA selector and, on the Feather, the
compatibility header are r1's bytes, and `nvs` and `otadata` keep their
offsets. Both packs' partition tables are the same bytes.

| Offset | Length | Content |
| --- | --- | --- |
| `0x10000` | up to `0x1e0000` | `app0`: the application, exactly as OTA delivers it |
| `0x1f0000` | `0x1e0000` | `app1` (not written) |
| `0x3d0000` | `0x20000` | `spiffs`, 128 KiB, which the SDK doesn't use (not written) |
| `0x3f0000` | `0x10000` | `coredump` (not written) |

The S3 and C3 packs have no compatibility header: their bootloader itself
starts at `0x0`, so their descriptors have no `compatibilityHeader` member.

## Chip packs

One pack per chip target of the starter template (`templates/platformio`,
one environment each; README, "Starter template"), made from that
environment's build. It holds for any board that
carries the chip: a board with more flash or PSRAM runs the same bytes, and the
pack names no board, LED, button or USB connector.

**What differs from a kit pack (v1).** The descriptor's schema is
`nivalo.board-pack.v2`, and:

- `target` (`id`, `label`) replaces `board`;
- `chip` has no `variants` (the package name is display text): its
  `imageChipId`, its `revisions` (the prebuilt SDK's `CONFIG_<CHIP>_REV_MIN_FULL`
  and `REV_MAX_FULL`, which the image headers don't enforce, so the installer
  checks the revision the chip reports) and `cores`, the cores its FreeRTOS was
  built for: 2 on the ESP32 and S3, whose stock libraries are dual-core, so the
  installer refuses a single-core ESP32 (ESP32-S0WD, SOLO);
- `flash` has `minimumSizeBytes` (4 MiB) instead of an exact `sizeBytes`, and the
  `mode` (`dio`) and `frequencyMHz` (80) that the bootloader's **and** the
  application's image headers must declare, with the 4 MiB size code. 80 MHz is
  also the clock flash runs at once the application starts: the pinned core's
  prebuilt `dio_qspi` libraries are configured for it (`CONFIG_ESPTOOLPY_FLASHFREQ`
  `"80m"` on every chip), and its flash driver uses that, whatever a header
  says. A board whose flash can't take DIO at 80 MHz isn't one these packs
  serve. The recipes pin the platform release by its URL, and that
  release pins the core and its libraries. The browser's install puts the
  pack's bootloader on a board; `pio run -t upload` writes the build's own, a
  newer one that starts these images as well. The C6's pack holds that
  newer one: it is the only loader for the chip;
- `layout` names the partition table (`id`, `partitionTableSha256`): the SHA-256
  of the whole 0x0c00-byte `partitions.bin`, MD5 entry and erased padding
  included, which is what the device measures at 0x8000 and reports as
  `firmware.layoutId` (`src/NivaloLayout.cpp`);
- `application.imageDescriptor.boardProfile` is the chip target. Only a build
  of one of the chip-target recipes names its chip target in extension 1's
  `boardProfile` field: they alone set `NIVALO_PORTABLE_TARGET=1`
  (`src/NivaloBuildIdentity.h`), which compiles only without a board profile.
  Any other build without a board profile leaves the field empty, whether an
  older SDK's or a legacy project's with the very same header settings (the
  advanced example's Feather build, on `default.csv`), and a kit image names
  its kit. So neither composes into a chip pack, and a chip-target image never
  composes into a kit pack: the two stay apart without a new descriptor version.

Everything else (security, storage, environments, credential region, OTA
selector, composition and its byte-for-byte inspection) is as for kit packs.

**The flash clock in the header** is the chip's own code. The pack says
`frequencyMHz` 80; the bootloader's and the application's image headers
write it in byte 3's low nibble as esptool does for the chip: `0xF` on the
ESP32, S2, S3 and C3, and `0x0` on the C6, whose ROM needs the code esptool
also gives 40 MHz. With the 4 MiB size code, byte 3 is `0x2F` on the four and
`0x20` on the C6. `verify` and `compose` check it per chip (`CHIPS` in
`scripts/board_pack.py`), so a C3's header on a C6 image is another flash
recipe. An installer that checks a header, or writes one, takes the code
from the chip it identified, never from another chip's table.

**Layout `min4m-v1`** is the pinned core's `min_spiffs.csv`, the same bytes on
every chip (and those of `featheresp32-r2` and `esp32-c3-devkitm-1-r2`, whose
devices report it too):

| Offset | Length | Content |
| --- | --- | --- |
| `0x0` (ESP32, S2) | 16 | compatibility header: the bootloader's first 16 bytes; the rest of the sector is erased |
| `0x1000` (ESP32, S2) or `0x0` (S3, C3, C6) | up to `0x8000` | second-stage bootloader |
| `0x8000` | `0xc00` | partition table, SHA-256 `0a8b5720e7b77ff11f1462458c3a509dee79224e5279898f26d6a2e3ae0517b7` |
| `0x9000` | `0x5000` | `nvs`, the credential region: **always erased** |
| `0xe000` | `0x2000` | `otadata`: boots `app0` |
| `0x10000` | up to `0x1e0000` | `app0`: the application, exactly as OTA delivers it |
| `0x1f0000` | `0x1e0000` | `app1` (not written) |
| `0x3d0000`, `0x3f0000` | `0x20000`, `0x10000` | `spiffs` (unused), `coredump` (not written) |

The S2, like the original ESP32, boots its loader at `0x1000`
(`CONFIG_BOOTLOADER_OFFSET_IN_FLASH`), so its composed image has the same
16-byte compatibility header at `0x0`; `tests/test_board_pack.py` checks the S2
packing as it checks the ESP32's.

**Installing** checks, besides a kit pack's: the chip's image chip ID and
revision, `cores`, and flash of at least `minimumSizeBytes`. The image keeps
its headers' 4 MiB size; the browser's full erase clears the whole detected
flash, so anything in flash beyond 4 MiB is lost too.

**On the device.** The application reads the 0x0c00 bytes at 0x8000 once per
boot, and reports `min4m-v1` only when their digest is its digest and it runs
from one of the layout's OTA slots and would update into the other. It writes
and selects an update only in the layout's other slot.

An update whose descriptor names a chip target (a chip-target recipe's build)
fails closed: the device selects it only when it names the device's own chip
target, the device's flash isn't octal, and the device measured `min4m-v1` and
updates from one of its slots into the other. On a device whose layout is
unknown it's refused after the download, before it's selected. Octal flash
isn't in the birth, so the platform can't tell such a board from one with quad
flash; the device itself refuses the image, because the recipes drive flash in
DIO. The bootloader's app rollback only catches an image that resets before
Arduino marks it valid, early in its start, so a later failure may take a USB
reflash. The check is the installed firmware's: a board on firmware from
before it takes such an image. It counts as octal when the
eFuse flash type says so (`FLASH_TYPE`, on the ESP32-S2 and S3; the ESP32, C3
and C6 have no octal flash) or when the running image was built for octal flash
(`CONFIG_ESPTOOLPY_OCT_FLASH`). An update that names no chip target (a kit's,
or any other build's, or one without the extension) keeps the earlier rule: on
a device without a measured layout, the running table's OTA logic picks the
slot. An update whose extension is there but isn't valid ("Environment and
board: the image descriptor") is refused on every board. Once a download
starts writing, its first 32 bytes, with the image header's magic byte, are
written only after its size, digest, identity and descriptor checks accepted it,
so a download those checks refuse leaves nothing in the slot a bootloader
fallback could start. ESP-IDF validates the image after that; what a failure
there leaves, and how a job that then ends without selecting the image erases
it again, is in the README ("Firmware updates (OTA)").

The device also refuses an update whose header names another chip, after its
first 16 bytes. That compares with the chip target the device was built for,
not with a reading of the silicon: the ROM loader boots only its own chip's
images, so a running image's chip is its build's, and the device reports that
target as `chipTarget`. Checking the silicon is the installer's (esptool's chip
ID and revision, above).

## The 4 MiB kits: r1 and r2

An image of this SDK's core doesn't fit r1's 1,280 KiB slots: Hello alone is
larger. So the starter template and `examples/Esp32Only` use r2's layout on
both kits, and so do the advanced sketch's 4 MiB targets
(`featheresp32-staging`, `featheresp32-production` and `nodemcu-32s`). The S3
keeps its 8 MiB layout (`default_8MB.csv`, also `esp32-s3-devkitc-1-staging`'s).

r1 stays released and unchanged. OTA can't change a partition table, so a
device installed with r1 keeps its 1,280 KiB slots, and the platform checks a
build against the pack revision it recorded.

- **An r1 device refuses this SDK's images.** The platform's slot check
  refuses a build larger than its recorded pack's `application.maximumLength`,
  and `compose` refuses one for an r1 USB install (CI checks both kits' r1). An
  image that still reaches an r1 device over OTA is refused there: the
  device's OTA precheck compares the manifest's size with its own inactive
  slot before anything is downloaded ("this board's update slot is too small
  for firmware built with this SDK ...; install it once over USB"). That
  precheck is the installed firmware's.
- **The application doesn't depend on the layout:** the build's partition
  table is a separate file, and the firmware reads the table from flash when
  it runs.
- **Moving an r1 board to r2 takes a USB install.**
  - **The browser factory install** (a composed image) erases the whole board
    first, the credential region included. The board is then set up and
    claimed again.
  - **A `pio run -t upload` of an r2 build** writes the bootloader, the new
    table, `otadata` and the application, and keeps the claim: both layouts
    reserve the same NVS sectors, `0x9000`–`0xdfff`, and the upload doesn't
    write them.

## The kits: USB, reset and RAM

What the browser install (#522) has to handle:

- **ESP32-S3-DevKitC-1:** two USB ports.
  - **`UART`:** a USB-to-UART bridge. The template uploads and talks
    on this one: `Serial` is UART0, since the board defines
    `ARDUINO_USB_MODE=1` and the template doesn't set
    `ARDUINO_USB_CDC_ON_BOOT`. Download mode and reset use DTR/RTS, and the
    port stays put across resets.
  - **`USB`:** the S3's own USB-Serial/JTAG (`303a:1001`). It can flash too,
    with esptool's USB-JTAG reset sequence. After the reset that ends an
    install, the device re-enumerates, so a Web Serial port the page held is
    gone and has to be chosen again. The template's `Serial`, and the CLI's
    USB identify and claim, don't answer on this port.

  The console should send people to `UART`, or tell them to move the cable
  after an install over `USB`.
- **ESP32-C3-DevKitM-1:** its one micro-USB port is a USB-to-UART bridge
  (the template says so). Download mode and reset use DTR/RTS, and the port
  doesn't re-enumerate. The C3's own USB-Serial/JTAG (GPIO18 and GPIO19) is
  only on the pin headers, so a C3 reached that way needs the same re-select
  as the S3's `USB` port.
- **ESP32-C6-DevKitC-1** (the `esp32c6-min4m-r1` chip pack; a preset, no kit
  pack): two USB-C ports.
  - **`UART`:** a USB-to-UART bridge, reset and download mode by DTR/RTS; the
    port stays put across resets.
  - **`USB`:** the C6's own USB Serial/JTAG (`303a:1001`, GPIO12 and GPIO13),
    reset into download mode by esptool's USB-JTAG sequence. After a write,
    esptool restarts a C6 with RTS rather than its watchdog, which can make
    this port disappear; the device re-enumerates either way.

  The chip target's build serves the setup protocol on both: `Serial` is the
  USB Serial/JTAG and `Serial0` UART0 (TX GPIO16, RX GPIO17).
- **RAM and slot headroom:** what has to fit is the whole `firmware.bin` OTA
  delivers (headers, padding, checksum and SHA-256 included), which
  `scripts/inspect_firmware_image.py` prints against its slot. PlatformIO's
  "Flash" figure counts only the sections and reads lower. The heap during
  TLS is a bench check, since the SDK prints its low-water mark once the
  claim and broker TLS handshakes have run (README, "Starter API").

## Security and storage

- **Security configuration:** flash encryption and secure boot must be
  disabled. Installing never writes an eFuse.
- **Storage policy:** `plaintext-nvs`, `productionEligible: true` (owner
  decision). Production installs on stock unencrypted boards are allowed for
  every organization. The console warns before it erases a board. What
  plaintext NVS means is in the README, "Credential storage".

## Environment and board: the image descriptor

Origin and trust live only in the application, in its build profile
(README, "Build profile"). The pack doesn't repeat them, so there's no second
place where they could disagree. The application states its build profile in
its image descriptor, the one structured identity block the SDK writes
(`src/NivaloBuildIdentity.h`), which the device and the platform already
find exactly once in an image.

**Extension 1** follows the descriptor's 64 bytes, in the same object. It's
additive: the platform's signer reads the original descriptor and stops at
byte 64. The device's OTA reads the extension too, once an update is
downloaded (`src/NivaloUpdateCheck.h`). Without one (no bytes after the
descriptor, or ones that aren't its magic) the image is an older SDK's and
takes the legacy path. A valid one has every field as v1 defines it (below)
and a board profile that is none, a known kit's (`featheresp32`,
`esp32-s3-devkitc-1`, `esp32-c3-devkitm-1`: the legacy path too) or a chip
target. A chip target is written only by the chip-target recipes
(`NIVALO_PORTABLE_TARGET`), and such an image must be for the device's own
chip and needs its measured `min4m-v1` layout ("Chip packs", "On the device").
One with the magic (or the start of it) but a wrong check, another version, an
environment, kind or reserved byte v1 doesn't define, a board profile this SDK
doesn't know, or cut off by the end of the image is refused, never taken for
an older image: the signer doesn't check those bytes.

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 64 | the descriptor: magic, product ID, security version, FNV-1a-32 of bytes 0–59 |
| 64 | 8 | extension magic `4E 56 4C 58 8E 31 C7 5A` |
| 72 | 1 | extension version, `1` |
| 73 | 1 | environment: `0` none (a developer profile: its origin and keys may be its own), `1` staging, `2` production |
| 74 | 1 | kind: `0` application; `1` is taken (an evaluation artifact this SDK no longer builds) |
| 75 | 1 | reserved, `0` |
| 76 | 32 | board profile ID (`NivaloBoard.h`: `featheresp32`, `esp32-s3-devkitc-1`, `esp32-c3-devkitm-1`), or a chip-target recipe's chip target ("Packs" above), NUL padded; empty otherwise |
| 108 | 4 | FNV-1a-32, little endian, of bytes 0–107 |

The environment is a release profile's, which also fixes its origin and
firmware keys at build time (a release profile can't name another origin). An
image built before the extension has none, and no pack accepts it.

A composition names its environment. It's refused unless:

- the pack serves that environment (every pack serves `staging` and
  `production`);
- the descriptor's environment is that same one, so a staging application
  never composes into a production install or the reverse, and a developer
  build never composes at all;
- the kind is `application`;
- the board profile is exactly the pack's (`featheresp32`,
  `esp32-s3-devkitc-1` or `esp32-c3-devkitm-1`). An application
  built without the Feather's profile, such as the `nodemcu-32s` build of the
  same sketch, is refused even though it has the same chip and layout. The
  profile itself can't be wrong: a profile flag compiles only with its board's
  own `ARDUINO_<board>` macro (README, "Build profile"), so a `nodemcu-32s`
  build with the Feather's flag fails to compile.

## Composition

The platform composes and checks a factory image like this, failing closed
on any mismatch:

1. **Pack.** The caller names the pack it expects, and the composer pins each
   pack ID to the SHA-256 of its `board-pack.json` in its own code (the
   script's `PINNED_PACKS`). Before anything else is read, the descriptor's
   digest must be the expected pack's pinned one, and its `packId` that pack.
   A descriptor never selects its own pin, so a pack copied to another pack's
   path (the C3 pack where the S3 pack belongs) is refused. The platform's
   composer (#521) must pin the same way. Then read the four files at the
   pinned commit; each component's length and SHA-256 must equal the
   descriptor's.
2. **Application.** The signed OTA image bytes, unchanged:
   - an Espressif image whose chip ID is `chip.imageChipId`, whose flash size
     code (header byte 3, high nibble) is `flash.imageSizeCode`, and whose
     segment checksum and appended SHA-256 are valid;
   - a product image (a firmware product ID in its image descriptor, not
     USB-only);
   - no longer than `application.maximumLength`;
   - exactly one image descriptor, followed in the same segment by a valid
     extension 1 whose environment is the composing environment (one of
     `environments`), whose kind is `application.imageDescriptor.kind` and
     whose board profile is `application.imageDescriptor.boardProfile`.
3. **Image.** Allocate `application.offset + application length` bytes of
   `0xff`. Write the compatibility header (`bootloader.bin[0:16]`) at its
   offset when the descriptor has one, each component at its offset, and the
   application at `application.offset`. Nothing else is written, so every other byte,
   including the whole credential region, stays erased.
4. **Install.** Check the chip first: its esptool description must be one
   of `chip.variants`, its revision within `chip.revisions` when the
   descriptor has it, and its flash `flash.sizeBytes`. Then write the image
   at `0x0` unchanged: keep the flash mode, frequency and size in the
   bootloader header. The image covers flash only up to the end of the
   application, so erase the board first and nothing remains beyond it.

`compose` prints the pack's digest, the application's and the merged
image's SHA-256 and lengths, for the platform to compare against its own
result:

```powershell
python scripts/board_pack.py compose board-packs/featheresp32-r2 --pack-id featheresp32-r2 `
  --app firmware.bin --environment production --output factory.bin
```

## Validation

`verify` checks a pack against its reviewed profile in the script:

- the descriptor is exactly the profile, with the components' lengths and
  hashes, and its own SHA-256 is the released digest;
- the bootloader is an image for the pack's chip and flash size, with a
  valid checksum and appended SHA-256, that ends before the partition table;
- the partition table is exactly the reviewed entries, without flags, then a
  correct MD5 entry and erased bytes;
- the OTA selector's only winning entry is sequence 1 (`app0`), with no
  label and an undefined image state.

With `--build <.pio/build/env>` (whose `partitions.bin` must equal the
pack's) or `--app <firmware.bin>`, and `--environment`, it also composes the
application and inspects every byte of the result.

Every CI run builds the chip targets from one render of the template and
checks that each partition table is byte for byte its chip pack's, and its
OTA selector the core's. The bootloader is compared only on the C6, whose
pack holds the build's own; the others' packs hold 2.0.17's, which the browser
installs and the composed images are checked with. When a pull request's or a push to
`main`'s pack inputs differ from its base (the pull request's base, or `main`'s
previous head: the packs, their scripts and tests, the template,
`examples/Esp32Only/platformio.ini`, the image descriptor and layout code and
the workflow file), CI also verifies every pack and composes the template's
images into them. Otherwise it says so in a notice:

- Each chip pack composes the starter template's production build of its
  chip target and refuses it for staging. The ESP32 pack refuses the S3's image and
  the advanced example's Feather build, which has the pack's header settings
  but names no chip target. The C3 and C6 packs, one recipe on two RISC-V
  chips, each refuse the other's image.
- For `featheresp32-r2`, `esp32-s3-devkitc-1-r1` and `esp32-c3-devkitm-1-r2`,
  CI uses the starter template's kit builds. For the Feather, it composes a production
  and a staging release image and checks that each is refused for the other
  environment, and that the advanced example's Feather build (no board profile)
  is refused. For the S3 and C3, it composes a production release image and
  checks that it's refused for staging.
- The 4 MiB kits' r1 must refuse each kit's production image: it doesn't fit
  their 1,280 KiB slots.

Because a template build of r2 checks its table against the reviewed entries,
CI fails if the pinned core's `min_spiffs.csv` ever moves an offset.
`tests/test_board_pack.py` covers the refusals, including an r2 pack taken for
r1 and an image larger than r1's slot.

## Releases

A pack is released by commit and digest: the repository commit that holds
`board-packs/<pack>` and the SHA-256 of its `board-pack.json`, which pins every
component's hash. The platform consumes it as a pinned file, the four files
read at that commit (the repository is public), and checks the digest before
use. There is no separate release asset.

A released pack's bytes never change: the script pins each pack's digest
(`PINNED_PACKS`), and `verify --pack-id <id>` fails if the files differ. If the
toolchain, bootloader or layout changes, make a new pack ID (as
`featheresp32-r2` was for the layout) with its own profile, and keep the old
one. A pack's bytes don't follow the toolchain: CI checks that each new
build's partition table is its pack's and that its application composes
into it.

| Pack | Descriptor SHA-256 |
| --- | --- |
| `featheresp32-r1` | `206ac52e2b3f678ce01cbf75f84c181fe810cd3199ccf498d7f6a81d55a24938` |
| `featheresp32-r2` | `77c55a916b832260e27b641e8933154441fce6790a317ca2cb8d7605d9ed7944` |
| `esp32-s3-devkitc-1-r1` | `412b24e26b1fc4af372cfad3d2a6a830a5adea4af9e4d225b20bdb699b0887e2` |
| `esp32-c3-devkitm-1-r1` | `4116a11db5831150f239b9f8d2d42081372205461bd85cf8f04406bd5c09ce48` |
| `esp32-c3-devkitm-1-r2` | `a86b8ad9083aced245403cf9ea9079050baee825d88c780d0711d7d0babed14b` |
| `esp32-min4m-r1` | `be33fab394a9e70d872840b59ed6ed9c3f7cd6fe1bdac285c3b3ef8029345b57` |
| `esp32s2-min4m-r1` | `f15dcde82cb31a4306b9574d0af2b2058846fe0ce947381aa28a3a89643c29e4` |
| `esp32s3-min4m-r1` | `7666e7fc0b2de38858fbc87721a4f3744a99ef6fc9f9332a4d9d949af7ba53be` |
| `esp32c3-min4m-r1` | `9decc0f4accd51aadc7661470d62ed213d8461bc30b25a3886f0e6ffdcc62892` |
| `esp32c6-min4m-r1` | `a3049c35a52918c80e8484c2371495e1b432ef3370d0ffcb13661ea6627c04bd` |

## Bench checks (not yet run)

On each stock kit, with a factory image of each environment:

- After a full erase and an install, it boots `app0` and offers setup (the
  credential region was erased), then claims in its own environment.
- An OTA update installs into `app1` and boots it; the next one returns to
  `app0`.
- **Feather and C3, r2:** one OTA of an image larger than `0x140000` (close to
  the `0x1e0000` slot) succeeds. On a board installed with r1, an image of this
  SDK is refused before the download.
- **ESP32-S3-DevKitC-1:**
  - esptool reports `ESP32-S3 (QFN56)`, a revision from v0.0 to v0.99, and
    8 MiB of flash;
  - an install over `UART` keeps the port;
  - an install over `USB` re-enumerates it after the reset, and the CLI
    answers only on `UART`;
  - BOOT held 3 s after startup opens setup.
- **ESP32-C3-DevKitM-1:**
  - esptool reports `ESP32-C3 (QFN32)`, a revision of at least v0.3, and
    4 MiB embedded flash;
  - the port doesn't re-enumerate across the install's reset;
  - BOOT (GPIO9) held 3 s opens setup;
  - after the first MQTT connection, the console's `lowest free heap since
    boot` line shows the TLS headroom.
- **ESP32-C6 (`esp32c6-min4m-r1`, on the ESP32-C6-DevKitC-1):**
  - first: an update that restarts before it is confirmed goes back by itself
    with the pack's loader. Only then does that loader join the proven ones
    (`src/NivaloLayout.cpp`); until it has, a C6 offers `trial` only while it
    runs one;
  - esptool reports an ESP32-C6, a revision from v0.0 to v0.99, and at least
    4 MiB of flash; the boot log shows DIO at 80 MHz;
  - each port's identify answer has esptool's **base** MAC (not the eight-byte
    one it also prints), and the hardware ID (`esp32-` and 12 hex digits) is
    the same after a restart and after an update;
  - setup and a claim over each port, the first reply right after the port
    opens, and setup over UART0 while the chip's own USB is plugged in and
    nobody reads it;
  - a `setup()` that hangs, and a power cut, while an update is on trial: the
    old program goes back and its answer reaches Nivalo;
  - a full program (settings, stored readings, functions, MQTT) through an
    update's download, with the lowest free heap and largest block;
  - the EN button gives the claim guard a new budget (power-on); a software
    restart keeps the one used.

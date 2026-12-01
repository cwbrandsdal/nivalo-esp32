# Factory board packs

A board pack is the boot side of a factory image for one reviewed reference
kit: the bootloader, the partition table and the OTA selector initializer,
with their exact offsets and hashes, the allowed chip, flash and security
configuration, the storage policy and the environments it may serve. The
platform composes a USB install image from a pack and the **exact** signed
application that OTA delivers, with no PlatformIO or Python of its own.

`scripts/board_pack.py` creates, verifies and composes packs. Its `compose`
is the reference for the platform's composition below. It never signs,
uploads or writes to a device.

## Packs

| Pack | Board | Chip | Flash |
| --- | --- | --- | --- |
| `featheresp32-r1` | Adafruit HUZZAH32 ESP32 Feather (`featheresp32`) | original ESP32: ESP32-D0WD, ESP32-D0WDQ6, ESP32-D0WD-V3 | 4 MiB |

Each pack is a directory under `board-packs/` with four files:
`board-pack.json` (the descriptor), `bootloader.bin`, `partitions.bin` and
`otadata.bin`. The layout of `featheresp32-r1` is the starter template's
Feather layout (`default.csv`):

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

These offsets are for the original ESP32 only. An ESP32-S3 or ESP32-C3
boots its bootloader at `0x0` and gets its own reviewed pack; never
extrapolate this one.

The original ESP32 boots the real bootloader at `0x1000`. The compatibility
header fills only the otherwise unused start of the first sector, as in the
evaluation artifact (`docs/browser-flash-artifact.md`).

## Security and storage

- **Security configuration:** flash encryption and secure boot must be
  disabled. Installing never writes an eFuse.
- **Storage policy:** `plaintext-nvs`, `productionEligible: true` (owner
  decision). Production installs on stock unencrypted boards are allowed for
  every organization. The console warns before it erases a board. What
  plaintext NVS means is in the README, "Credential storage".

## Environments

Origin and trust live only in the application, in its build profile
(README, "Build profile"). The pack doesn't repeat them, so there's no second
place where they could disagree. Instead:

- The pack lists the environments it may serve: `featheresp32-r1` serves
  `staging` and `production`.
- Every release-profile image carries exactly one
  `NIVALO-BUILD-ENVIRONMENT-V1:<environment>` marker, NUL-terminated, written
  from the same `NIVALO_BUILD_ENVIRONMENT` that selects the image's origin and
  firmware trust anchor (`src/NivaloImageIdentity.cpp`). A build without an
  environment has no marker.
- A composition names its environment. It's refused unless the pack serves
  that environment and the application's single marker names that same one.
  A staging application never composes into a production install, and a
  production application never into a staging one.

## Composition

The platform composes and checks a factory image like this, failing closed
on any mismatch:

1. **Pack.** Read the four files at the pinned commit. The SHA-256 of
   `board-pack.json` must equal the pinned digest. Each component's length and
   SHA-256 must equal the descriptor's.
2. **Application.** The signed OTA image bytes, unchanged:
   - an Espressif image whose chip ID is `chip.imageChipId`, whose flash size
     code (header byte 3, high nibble) is `flash.imageSizeCode`, and whose
     segment checksum and appended SHA-256 are valid;
   - a product image (a firmware product ID in its image descriptor, not
     USB-only);
   - no longer than `application.maximumLength`;
   - exactly one environment marker, naming the composing environment, which
     is in `environments`.
3. **Image.** Allocate `application.offset + application length` bytes of
   `0xff`. Write the compatibility header (`bootloader.bin[0:16]`) at `0x0`,
   each component at its offset, and the application at
   `application.offset`. Nothing else is written, so every other byte,
   including the whole credential region, stays erased.
4. **Install.** Write the image at `0x0` unchanged: keep the flash mode,
   frequency and size in the bootloader header. The image covers flash only
   up to the end of the application; erase the board first so nothing
   remains beyond it.

`compose` prints the pack's digest, the application's and the merged
image's SHA-256 and lengths, for the platform to compare against its own
result:

```powershell
python scripts/board_pack.py compose board-packs/featheresp32-r1 `
  --app firmware.bin --environment production --output factory.bin
```

## Validation

`verify` checks a pack against its reviewed profile in the script:

- the descriptor is exactly the profile, with the components' lengths and
  hashes, and its own SHA-256 is the released digest;
- the bootloader is an original-ESP32 image for 4 MiB flash, with a valid
  checksum and appended SHA-256, that ends before the partition table;
- the partition table is exactly the reviewed entries, without flags, then a
  correct MD5 entry and erased bytes;
- the OTA selector's only winning entry is sequence 1 (`app0`), with no
  label and an undefined image state.

With `--build <.pio/build/env>` (whose `partitions.bin` must equal the
pack's) or `--app <firmware.bin>`, and `--environment`, it also composes the
application and inspects every byte of the result. CI regenerates the pack
from the starter template's Feather build and compares it byte for byte with
the committed one. It then composes a production and a staging release image
and checks that each is refused for the other environment.
`tests/test_board_pack.py` covers the refusals.

## Releases

A pack is released by commit and digest: the repository commit that holds
`board-packs/<pack>` and the SHA-256 of its `board-pack.json`, which pins every
component's hash. The platform consumes it as a pinned file, the four files
read at that commit (the repository is public), and checks the digest before
use. There is no separate release asset.

A released pack's bytes never change: the script pins each pack's digest,
and `verify` fails if the files differ. If the toolchain, bootloader or layout
changes, make a new pack ID (`featheresp32-r2`) with its own profile, and keep
the old one. CI's regeneration fails when the pinned toolchain no longer
produces a pack's bytes.

| Pack | Descriptor SHA-256 |
| --- | --- |
| `featheresp32-r1` | `71873cdcef73161d5fcd4f4426a3621d0cbcac7de6a8d5d5352123d51b46ae74` |

## The evaluation artifact stays separate

The browser-provisioning evaluation artifact (`docs/browser-flash-artifact.md`)
keeps its own restrictions, staging-only and `productionEligible:false`, and
its own validation. A board pack doesn't change, widen or reuse it.

## Bench checks (not yet run)

On a stock Feather, with a factory image of each environment:

- After a full erase and an install, it boots `app0` and offers setup (the
  credential region was erased), then claims in its own environment.
- An OTA update installs into `app1` and boots it; the next one returns to
  `app0`.

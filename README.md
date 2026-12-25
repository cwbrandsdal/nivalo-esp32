# Nivalo ESP32

ESP32 Arduino/PlatformIO library for Nivalo devices. It implements Nivalo cloud
MQTT **v1.1** (`nivalo-protocol` `specs/cloud-mqtt-v1.1.md`); protocol v1 is
gone, with no dual-read.

The factory board packs, from which the platform composes a USB install image
around a signed OTA application, are documented in
[`docs/board-packs.md`](docs/board-packs.md).

Release 1.0.0 is the facade release. A standalone sketch uses the starter API,
`Nivalo.h` (Starter API): one global `Nivalo` object that claims the board,
keeps it online and runs its functions, variables, readings, events and update
hooks. `NivaloDevice.h` remains the full API, for sketches that run the device
themselves and for ESP32 devices that bridge to a secondary MCU. Secondary MCU
support is enabled at build time with `NIVALO_HAS_SECONDARY_MCU=1`.

## Layout

```text
src/
  Nivalo.h / Nivalo.cpp                starter API: the Nivalo object and its service task
  NivaloDevice.h / NivaloDevice*.cpp   Arduino facade: session, uplinks, downlink inbox, OTA install
  NivaloDeviceStore.*                  durable protocol state (NVS namespace nivalo-dev)
  NivaloProvisioning.*                 setup access point, claim, CLI serial provisioning
  NivaloConnection.*                   MQTT/TLS connection and reconnect policy
  -- Arduino-free protocol units, compiled unchanged by the host tests --
  NivaloWire.*        limits, UTC, UUID, names, text, JSON writer, topics
  NivaloJsonStrict.*  strict JSON scanner (encoding, duplicates, depth, value count)
  NivaloDownlink.*    commands/{id} and ota/{id} receiver and schema checks
  NivaloClock.*       clock validity and the monotonic operation deadline
  NivaloExecutor.*    the single executor and its journal transitions
  NivaloJournal.*     journal, pending and floor records and their blob encodings
  NivaloOtaPolicy.*   manifest signature, prechecks, image descriptor, reconciliation
  NivaloBuildIdentity.h  this image's descriptor (product ID, security version, environment, board profile) and version label
  NivaloImageIdentity.cpp  the running image's identity, read from its descriptor
  NivaloCatalog.*     capability revision, tombstones and refresh packets
  NivaloUplink.*      envelope, availability, ACK, telemetry batch, event, state builders
  NivaloBuildConfig.h, NivaloBoard.h  the build profile: environment, identity, chip target, board (checked while building)
  NivaloLayout.*      the flash layout: known partition tables by digest, the OTA slots an update may use
  NivaloFirmwareTrust.*  release firmware-signing public keys per environment
  NivaloServicePolicy.h  when the starter API's service starts its device or restarts the board
  NivaloMailbox.h     bounded mailbox between the sketch's task and the service
  NivaloHandoff.*     one-slot handoff of a claimed invocation to the sketch's task
  NivaloAckQueue.*    ACKs waiting to be sent, none ever pushed out
  NivaloSketchFunctions.*  the starter API's arguments, replies and handler adapter
  NivaloCliSession.h  the setup protocol on several serial streams: framing, one change at a time, replies
  NivaloSetupButton.h  the setup button: off by default, armed after a stable release, debounced hold
  -- Arduino --
  NivaloSerialPorts.h  which serial streams the SDK serves (UART0, the chip's own USB)
  NivaloBuildProfile.*  the build profile as provisioning and MQTT settings
  NivaloChip.*        the chip and the layout the device runs on, measured once per boot
  NivaloLink*, NivaloOta.*, NivaloStatusPixel.*  bridge transport, pins, status LED
examples/
  Esp32Only/           Hello (src/main.cpp, the default) on the reference kits, and the
                       advanced sketch (src/advanced/) with its release targets
  Esp32Stm32Bridge/
  NivaloRuntimeProvisioning/
templates/
  platformio/          starter template for the reference kits (Build profile)
board-packs/
  esp32-min4m-r1/      chip pack of the ESP32 target, layout min4m-v1, for any board (docs/board-packs.md)
  esp32s2-min4m-r1/ esp32s3-min4m-r1/ esp32c3-min4m-r1/ esp32c6-min4m-r1/   ... of the other chip targets
  featheresp32-r1/     factory board pack of the original-ESP32 Feather, default.csv
  featheresp32-r2/     ... the same Feather with min_spiffs.csv, the template's layout
  esp32-s3-devkitc-1-r1/  ... of the ESP32-S3-DevKitC-1-N8
  esp32-c3-devkitm-1-r1/  ... of the ESP32-C3-DevKitM-1, default.csv
  esp32-c3-devkitm-1-r2/  ... the same C3 with min_spiffs.csv, the template's layout
```

## PlatformIO Dependency

During local development, examples reference this library with:

```ini
lib_deps =
  symlink://../..
```

The library is not in the PlatformIO Registry yet. A project takes a release
from this public repository, pinned to the full commit SHA of that release,
never a branch or a tag name:

```ini
lib_deps =
  https://github.com/cwbrandsdal/nivalo-esp32.git#<full commit SHA>
```

A release's commit is the one its tag names (`git rev-parse 'v1.0.0^{commit}'`).
The starter template, the console's product snippet and Nivalo Build pin it the
same way (Starter template). Once a release is in the registry, its exact
`<owner>/NivaloDevice@<version>` can replace the URL.

## Build profile

Everything an image takes from its build rather than from its sketch is one
**build profile**, set with project-wide `build_flags` so the SDK's own files
(the image descriptor in `NivaloBuildIdentity.h`, `NivaloBuildProfile.cpp`)
see exactly what the sketch sees. A `#define` in a sketch file changes none of
it. The starter template sets the identity (product ID, security version and
version label) in one generated file instead (Build identity).
`src/NivaloBuildConfig.h` resolves the flags and **fails the build** on an
invalid or conflicting value:

| Flag | Default | Rule |
| --- | --- | --- |
| `NIVALO_ENVIRONMENT_STAGING=1` or `NIVALO_ENVIRONMENT_PRODUCTION=1` | staging | One of them. It fixes the API origin (`https://iot-api-staging.nivalo.io` or `https://iot-api.nivalo.io`), the claim URL (origin + `/v1/device-claims/exchange`) and the firmware trust. A `NIVALO_API_ORIGIN` or `NIVALO_DEVICE_CLAIM_URL` flag must name the same. |
| `NIVALO_PRODUCT_ID=\"<firmware product ID>\"` and `NIVALO_SECURITY_VERSION=<1..2147483647>` | neither: a USB-only image that refuses OTA | Both or neither. The product ID is the product's canonical lowercase firmware product UUID; raise the security version with every release. |
| `NIVALO_IOT_FIRMWARE_VERSION=\"<label>\"` | `0.0.0-dev` | 1-64 bytes of text, no control characters, no leading or trailing space. Shown in the boot banner and every birth. |
| `NIVALO_IDENTITY_SOURCE=1` | not set: the identity comes from the flags above | The three flags above come from the project's `src/nivalo_build_identity.cpp` instead, and none of them may be a flag (Build identity). |
| `NIVALO_IOT_HARDWARE_NAME=\"<name>\"` | the board profile's name | Same text rule. |
| `NIVALO_ALLOW_PLAINTEXT_NVS=0` or `1` | `0` | `1` stores credentials in plain NVS (Credential storage). |
| `NIVALO_BOARD_FEATHER_ESP32=1`, `NIVALO_BOARD_S3_DEVKITC_1_N8=1` or `NIVALO_BOARD_C3_DEVKITM_1=1` | none: the chip target (any board of it) | At most one, and only on its own chip and board. |
| A board preset's `NIVALO_PRESET_<kit>=1` (Board presets), as `build_src_flags` | none | At most one, only on its kit's chip, and in a kit's own build only that kit's (Board presets). |

The board profiles (`src/NivaloBoard.h`) name the hardware and the pins the SDK
itself may use:

| Profile flag | PlatformIO board | Board macro | Hardware name | Setup button | Status pixel |
| --- | --- | --- | --- | --- | --- |
| `NIVALO_BOARD_FEATHER_ESP32` | `featheresp32` | `ARDUINO_FEATHER_ESP32` | `featheresp32` | none: set up over USB | off |
| `NIVALO_BOARD_S3_DEVKITC_1_N8` | `esp32-s3-devkitc-1` | `ARDUINO_ESP32S3_DEV` | `esp32-s3-devkitc-1` | BOOT (GPIO0), when the sketch opts in | off |
| `NIVALO_BOARD_C3_DEVKITM_1` | `esp32-c3-devkitm-1` | `ARDUINO_ESP32C3_DEV` | `esp32-c3-devkitm-1` | BOOT (GPIO9), when the sketch opts in | off |
| none (the chip targets) | any board of the chip target | any | the chip target (Starter template) | none | off |

A profile flag compiles only where its board macro is defined. PlatformIO sets
the macro from the board manifest (`extra_flags`), and the Arduino IDE sets the
same one from `boards.txt` (`build.board`: Adafruit ESP32 Feather, ESP32S3 Dev
Module, ESP32C3 Dev Module). A profile flag left in a project for another board
fails the build, even on the same chip: a NodeMCU-32S (`ARDUINO_NodeMCU_32S`)
with `NIVALO_BOARD_FEATHER_ESP32` doesn't compile. The check is only as
precise as the macro: a few boards reuse another board's macro (in the pinned
platform, the unPhone 7 uses the Feather's, and several ESP32-S3 and ESP32-C3
dev boards use `ARDUINO_ESP32S3_DEV` or `ARDUINO_ESP32C3_DEV`), and on those the
build can't tell them apart. A build outside both, for example ESP-IDF with
Arduino as a component, has no board macro, so it can't use a profile flag.

The profile never drives the SDK's status pixel unless the build names it
itself, with both `NIVALO_STATUS_NEOPIXEL_ENABLED=1` and
`NIVALO_STATUS_NEOPIXEL_PIN`: `nivaloApplyBuildProfile()` sets
`NivaloDeviceConfig::statusPixel = false`, and the pixel is then never
constructed, so its default GPIO27 is never touched. The board's own LEDs are the
application's. The S3 kit's RGB LED moved between board revisions (GPIO48,
GPIO38), so no profile assumes it. A sketch that uses `NivaloDevice` directly
keeps the old default (`statusPixel = true`, GPIO27 without a profile).

The image descriptor records the profile, in its extension after the original
64 bytes: the environment (none for a build without an environment flag), the
kind (an application) and the board profile ID, or
for a build of a chip-target recipe (`NIVALO_PORTABLE_TARGET=1`) its
chip target; any other build without a board profile leaves it empty. A
factory board pack composes only an application whose environment and board
profile are its own, and the device's OTA takes a chip-target image only on
its chip, on flash that isn't octal and on its measured layout, and refuses an
extension that isn't valid (`docs/board-packs.md`).

These checks catch **misconfiguration**: the wrong environment, test keys in a
release, mismatched or partial values, a template copied with stale settings.
The sketch is trusted code (it is the firmware and can do anything on the
board); the checks don't defend the device against it. The environment boundary
that matters is that the image's own logic never sends a claim code or
credential to an API origin other than the one it was built for.

The firmware trust is the SDK's: `src/NivaloFirmwareTrust.cpp` holds each
environment's release public key and, during a rotation, the previous one
(Firmware updates), as private constants checked while the SDK builds, behind
`nivaloBuildFirmwareTrust()` and `nivaloFirmwareTrust()`. A build that names its
environment is a **release profile**:

- `NIVALO_FIRMWARE_*` key definitions fail its build, as does any value the
  profile resolves (`NIVALO_BUILD_*`, `NIVALO_BOARD_NAME`,
  `NIVALO_BOARD_SETUP_BUTTON_*`) set from outside, in any build;
- its `NivaloDevice` refuses, at `begin()`, any firmware key in
  `NivaloMqttConfig::firmwareSigningKeys` that is not one of that environment's,
  and then trusts the SDK's own entries rather than the caller's array;
- its `NivaloProvisioning` accepts a claim (over USB or the setup portal) only
  when `claimUrl` has that environment's origin (scheme and host in any letter
  case, same port), and otherwise refuses it and says why on the console. A
  sketch that leaves `claimUrl` at its production default in a staging build
  can therefore not claim at all, instead of claiming in production.

A developer build without an environment flag may define `NIVALO_FIRMWARE_*` and
pass its own origin, claim URL, CA and keys in `NivaloMqttConfig` and
`NivaloProvisioningConfig`.

`nivaloApplyBuildProfile()` (`src/NivaloBuildProfile.h`) fills a
`NivaloProvisioningConfig` (claim URL, hardware name, firmware version, storage
policy, setup button) and, for a claimed identity, a `NivaloDeviceConfig` (MQTT
over TLS, API origin, firmware keys, firmware version, hardware name, status
pixel) from the profile.

### Board presets

A board preset is a reference kit's wiring for the sketch's own pins, in a
chip-target build. Nivalo Build and the product page's PlatformIO export add it
to the chip's environment as one line:

```ini
build_src_flags = -DNIVALO_PRESET_FEATHERESP32=1
```

`build_src_flags` reach only the project's own `src/` files, so the framework,
the libraries and the SDK compile exactly as without a preset. The lessons
from nivalo-examples #37 on pick their pins with the preset's define. Sketches
written for the kits' board profiles pick them with the kit's profile flag
instead, which a chip target doesn't define, so they would take their `#else`
pins there: Safe relay's is GPIO6, the original ESP32's flash clock, where the
Feather's relay is on GPIO33. So in a build without a board profile,
`src/NivaloBoard.h` defines the preset's kit's profile flag for the sketch, as
a pin alias:

| Preset | Kit | Alias for the sketch | Chip |
| --- | --- | --- | --- |
| `NIVALO_PRESET_FEATHERESP32` | Adafruit HUZZAH32 ESP32 Feather | `NIVALO_BOARD_FEATHER_ESP32` | ESP32 |
| `NIVALO_PRESET_ESP32_S3_DEVKITC_1` | ESP32-S3-DevKitC-1-N8 | `NIVALO_BOARD_S3_DEVKITC_1_N8` | ESP32-S3 |
| `NIVALO_PRESET_ESP32_C3_DEVKITM_1` | ESP32-C3-DevKitM-1 | `NIVALO_BOARD_C3_DEVKITM_1` | ESP32-C3 |
| `NIVALO_PRESET_ESP32_C6_DEVKITC_1` | ESP32-C6-DevKitC-1 | none: the kit has no board profile | ESP32-C6 |

- The alias selects no board profile. It is defined after the profile is
  resolved and checked, so the hardware name, the descriptor's board profile,
  the setup button and the status pixel stay the chip target's, and the flash
  layout stays the recipe's. Only the sketch's `#if
  defined(NIVALO_BOARD_...)` pin choices change: an old lesson gets the same
  pins as in its kit's own build.
- A source file sees it only after it has included `Nivalo.h`, `NivaloDevice.h`
  or `NivaloBoard.h`. Other SDK headers, such as `NivaloClock.h`, don't define
  it. Each file that picks pins with a profile flag must include one of the
  three first, above its pin choice, or it takes its `#else` pins.
- The build fails for a preset on another chip than its kit's, for two
  presets, and for a kit's own build (its profile flag) with another kit's
  preset.
- The C6 kit came after the board profiles: its preset defines no profile flag,
  and a sketch that picks pins with one takes its `#else` pins there, the C3
  kit's, which the C6 kit has too.
- A chip-target build without a preset has no kit and defines no profile flag.
  A sketch that picks pins with one still takes its `#else` pins there: give
  the build its kit's preset, or write the pin numbers in the sketch.

### Build identity

The product ID, the security version and the version label change with every
release; the rest of the profile stays the same for a board and an environment.
With `NIVALO_IDENTITY_SOURCE=1` (the starter template sets it) the three come
from one source file of the project instead of the build flags,
`src/nivalo_build_identity.cpp`, which the template's renderers write:

```cpp
#define NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION 1
#define NIVALO_PRODUCT_ID "<firmware product ID>"
#define NIVALO_SECURITY_VERSION <1..2147483647>
#define NIVALO_IOT_FIRMWARE_VERSION "1.2.0"
#include <NivaloBuildIdentity.h>
```

The first line names the environment the file was rendered for
(`NIVALO_IDENTITY_ENVIRONMENT_STAGING` or `_PRODUCTION`). It must be the
project's own environment flag: a file rendered for the other environment, or
for none, fails to compile, so a production identity copied into a staging
project never builds an image that names staging and claims there with
production's product.

`NivaloBuildIdentity.h` checks them by the flags' rules and defines the image
descriptor and the version label there. No other file sees them, so the build
flags, and with them the Arduino core's, the libraries' and the SDK's objects,
stay the same from one release to the next: a build cache (PlatformIO's
`build_cache_dir`, or the ccache Nivalo Build compiles with) keeps them, and
only that file compiles again. Without values the file builds an image that
installs over USB only, as version `0.0.0-dev`.

The template also links with `-Wl,--require-defined=nivalo_build_identity`, a
symbol the file defines that points to the descriptor. So the descriptor is in
the image even when the sketch never calls the SDK, and a project that leaves
the file out of its build (a `build_src_filter`, say) fails to link instead of
building an image without one.

The environment stays a build flag that every file sees, and the link binds the
identity to it. The SDK's files ask the identity for the version label and,
before a claim, for itself, under the name of the environment they were
compiled for (`nivalo_build_identity_production`, `_staging` or `_developer`).
The claim check has one definition, in the SDK's `NivaloBuildConfig.cpp`, so a
sketch file compiled with other flags can't bring its own, and
`NivaloProvisioning` binds the claim path as well, so a project file that
defines the check itself doesn't unbind it. The identity's file
answers only to the environment its descriptor names, and no macro a project
sets removes the SDK's references. So these fail to link instead of claiming
through one environment while the descriptor names another:

- an identity compiled for another environment than the SDK, for example with
  the environment flag in `build_src_flags`;
- a project with `NIVALO_IDENTITY_SOURCE=1` and no
  `src/nivalo_build_identity.cpp`;
- a project with two.

One that still sets an identity flag, or defines one in another file that
includes the SDK's configuration, fails to compile, and so does the file
without `NIVALO_IDENTITY_SOURCE=1`. A project without it, such as the examples
and a project of your own, keeps the identity in its build flags. Either way
the image descriptor is the same, byte for byte, for the same identity,
environment, image kind and board profile.

### Starter template

`templates/platformio/` is the PlatformIO project for any board of its chip
targets, and for the three reference kits: `platformio.ini` with one
environment per chip target (`esp32`, `esp32s2`, `esp32s3`, `esp32c3` and
`esp32c6`: the ESP32, ESP32-S2, ESP32-S3, ESP32-C3 and ESP32-C6; the default
path) and one per kit (the board profiles, kept for the projects
that use them), `src/main.cpp` (Hello, the
two-line sketch of "Starter API"), `src/nivalo_build_identity.cpp` (Build
identity: none, a USB-only image), and `nivalo.json`
(`{"board":"featheresp32","libraries":[]}`), the board and libraries an
exported project names. It is rendered before it builds: the console's product
snippet, Nivalo Build and `scripts/render_template.py` replace the two
`[nivalo]` values, write the build's identity into
`src/nivalo_build_identity.cpp` and keep the chosen kit's environment. A
rendered production project for a C3 kit has:

```ini
[nivalo]
sdk = https://github.com/cwbrandsdal/nivalo-esp32.git#<full commit SHA>
environment_flag = -DNIVALO_ENVIRONMENT_PRODUCTION=1
```

and the `src/nivalo_build_identity.cpp` above.

```sh
python scripts/render_template.py --output my-project --sdk-commit <full commit SHA> \
  --environment production --product-id <firmware product ID> --security-version 3 \
  --firmware-version 1.2.0 --board esp32-c3-devkitm-1
```

The template in this repository names no SDK commit: its `sdk` is
`https://github.com/cwbrandsdal/nivalo-esp32.git#@NIVALO_SDK_COMMIT@`. A copy
that was never rendered fails to resolve the SDK rather than building against a
local checkout or a moving branch, and the renderer refuses a template whose
`sdk` is anything else. **The SHA on release:** whoever renders the template
fills in the full commit of the SDK release they ship. For a release that is
the commit its tag names (`git rev-parse 'v<version>^{commit}'`); the console's
snippet and Nivalo Build each pin it with the SDK release they use. Nothing in
this repository needs updating for a new commit. CI renders the template with
`--sdk-path` (this checkout) instead.

**The released template.** The release package carries the template with
`scripts/render_template.py` and `scripts/inspect_firmware_image.py`, and its
`sdk` already names the release commit: staging stamps it in, so a project
copied from the package builds against exactly that release. Rendering that
copy keeps its commit; the renderer refuses another commit or a local checkout
for it. The `Registry release` workflow builds the archived template exactly as
shipped, from an empty PlatformIO cache, on each reference kit. Every build must
resolve exactly the stamped commit from GitHub and the release's version, and
produce a USB-only image for its chip that fits both OTA slots
(`docs/registry-release.md`).

**Chip targets.** Each target environment is the reviewed recipe for its chip,
and Nivalo Build and the chip packs (`docs/board-packs.md`, "Chip packs") use
exactly its values: the PlatformIO board only selects the chip (`esp32dev`,
`esp32-s2-saola-1`, `esp32-s3-devkitc-1`, `esp32-c3-devkitm-1`,
`esp32-c6-devkitc-1`); 4 MiB of
address space, DIO at 80 MHz, the core's `min_spiffs.csv` (layout `min4m-v1`:
two 1,920 KiB OTA slots), the `dio_qspi` libraries and no PSRAM, except on the
ESP32-S2. 80 MHz is the
clock flash runs at: the core's prebuilt libraries are configured for it, so a board
whose flash can't take DIO at 80 MHz isn't one these targets serve. Nor is a
board with octal flash (some ESP32-S3 modules): the browser's Add device
refuses one, and a device on octal flash refuses a chip-target image over the
air (Firmware updates). That refusal is the installed firmware's, so a board
set up with an earlier SDK doesn't make it: update it over USB with a build
for its octal flash before it takes updates over the air. The platform is
pinned by its release's URL, and that release pins the core and its libraries.
The core starts PSRAM at boot only in a build with `BOARD_HAS_PSRAM` (without
it, its `esp32-hal-psram.h` compiles the start out), and only the S2 recipe
sets it: a board with more flash or PSRAM runs the same bytes. On an original
ESP32, a build that does set it probes for PSRAM on GPIO16 and GPIO17 at boot.

**Nivalo supports the ESP32-S2 only with PSRAM, and GPIO26 is reserved on
every S2.** Once Wi-Fi runs, an S2 without PSRAM has about 28 KB of internal RAM
left, with no free block above 14 KB. A TLS connection takes two 16 KiB record
buffers in internal RAM (the core's Mbed TLS), so it can't start. The `esp32s2`
recipe therefore sets `BOARD_HAS_PSRAM`, and the core starts the PSRAM at boot,
before `setup()`: an S2R2 or S2FN4R2 chip, or a WROVER module. Wi-Fi, lwIP and other allocations above 4 KiB then go there,
which leaves the internal RAM TLS needs. The start probes the PSRAM's chip
select, GPIO26, on every S2 board. A board without
PSRAM then has GPIO26 driven at boot and can't be claimed (the console says
so), so GPIO26 is never a sketch's pin on an S2.

**An original ESP32 without PSRAM has memory for one secure connection at a
time, and Nivalo's is that one.** A TLS connection takes about 43 KB of the
internal RAM it can use before its handshake starts (the core's two 16 KiB
record buffers and its context), and the handshake needs some more; with
Wi-Fi and Nivalo's connection running, an ESP32 doesn't have that twice. An
HTTPS request of the sketch's own beside Nivalo's connection therefore fails,
and the core words it as "Certificate verification failed" although the
certificate is right: Mbed TLS reports a signature check it had no memory for
as an untrusted chain. Use a chip with more memory (an ESP32-S3 or C3), or let
Nivalo call the address: web addresses in rules. Nivalo's own update downloads
end its connection first (Firmware updates).

The S2, S3,
C3 and C6 serve the setup protocol on UART0 and on the chip's own USB (Setup over
USB). No board profile: the hardware name is the chip target, and the SDK uses
no pin of its own. The original ESP32's stock libraries are dual-core, so a
single-core part (ESP32-S0WD, SOLO) can't run its image.

Only the chip-target environments set `NIVALO_PORTABLE_TARGET=1`, which marks an
image as a chip-target recipe's: its image descriptor names its chip target, so
it alone composes into a chip pack, and a device takes it over OTA only into
the other slot of a measured `min4m-v1` layout, and never on octal flash. Any
other build without a board
profile (an older project, the advanced example's Feather build) names none
and keeps the earlier OTA rule. The flag compiles only without a board profile.

A product-bound render needs `--board` (a chip target or a kit): a firmware
identity belongs to one build. Without `--product-id` and `--security-version`, the render
builds an image that installs over USB only. Every
template environment pins the pioarduino platform 61.04.00 (Arduino-ESP32 4.0.0), uses a
partition table with two OTA slots (on every chip target and the 4 MB Feather
and C3, the core's `min_spiffs.csv`: 1,920 KB each, beside a 128 KB SPIFFS the
SDK doesn't use; on the S3 kit, `default_8MB.csv`: 3,264 KB each), stores
credentials in plain NVS (stock boards have no flash encryption) and turns the
status pixel off. Build and flash with `pio run -e <environment> -t upload`.

**Windows.** Use PlatformIO 6.2.0 or later, and before the first build give it
a short core folder, such as `setx PLATFORMIO_CORE_DIR C:\pio` (then open a new
terminal): some of the core's library paths are over 200 characters, too long
for Windows' 260-character limit under `%USERPROFILE%\.platformio`. Build from
PowerShell or the Command Prompt, not Git Bash: ESP-IDF's tools refuse MSYS
shells.

`scripts/inspect_firmware_image.py <.pio/build/<environment>> --chip <chip target> [--product-id <id> --security-version <n>]`
checks a build before anyone flashes it: an application image for that chip,
exactly one image descriptor with the expected identity, and two OTA slots that
each fit the image.

## Starter API (`Nivalo.h`)

A standalone sketch on a build profile needs only the global `Nivalo` object.
The starter template's `src/main.cpp` is this sketch, Hello, and so is
`examples/Esp32Only/src/main.cpp`, the example's default (`pio run -e
featheresp32`, or the S3 and C3 kits' environments, with the template's
profile, on staging; `featheresp32-hello-production`,
`esp32-s3-devkitc-1-hello-production` and `esp32-c3-devkitm-1-hello-production`
build the same USB-only image for production):

```cpp
#include <Nivalo.h>

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }
```

It claims the board (over USB with `nivalo device claim` or the console, or on
the setup access point), comes online, reconnects and reports its health in the free
availability heartbeat. It sends no billed messages. The console banner says
where the credentials are: in encrypted NVS, in plain NVS, or not stored
because the build requires encrypted NVS. In that last case a claim is refused,
and USB identification still answers. Functions, update hooks, variables,
readings, events and state follow below.

To move a claimed board between staging and production, upload the other
environment's image and claim the board again. An upload keeps the saved
credentials, broker and claim receipt, but a staging or production image never
uses a session saved for the other environment (Switching environments): the
board starts as an unclaimed one until a claim replaces that session. To start
clean, erase it first (`pio run -e <environment> -t erase`).

- **`offerWifiScan(false)`**, before `begin()`, for a sketch that runs Wi-Fi
  scans itself: the setup protocol then answers scan requests `busy` (Setup
  over USB), and Add device takes a typed network name.
- **`setupButton(pin)`**, before `begin()`, chooses the setup button (Setup
  button, below): `NIVALO_BOOT_BUTTON` is the board's BOOT button, `-1` none.
  Without a call the SDK uses no pin at all, also on a board profile that has a
  BOOT button. Hello opts in; a sketch that uses that pin for something else
  calls `Nivalo.setupButton(-1)` instead, or leaves the line out.
- **`begin()`** starts `Serial` at 115200 (the CLI's rate) and, in a build with
  USB CDC on boot, `Serial0` (UART0) as well; with `NIVALO_SDK_USB_CDC` (the
  ESP32-S2) it starts the S2's own USB too (Setup over USB). It also starts one FreeRTOS
  task, `nivalo`, with 16 KB of stack on the original ESP32 and 24 KB on the
  other chips and with the STM32 bridge, at priority 1 like the Arduino loop
  task, on either core. The task runs `NivaloProvisioning` and `NivaloDevice`
  with the build profile (`nivaloApplyBuildProfile()`), and the console reports
  what they do. `begin()` returns at once. `true` means the task runs, even
  while the board is unclaimed or offline. A second `begin()` returns `true`
  and starts nothing. `false` means that the service (about 32 KB), its task's
  stack or, when variables are registered, the reporting queue (about 10 KB)
  did not fit in the heap. Nothing was started then, and `begin()` can be
  called again. Until `begin()` the starter API takes no memory and starts no
  task.
- **Resource failures at boot restart the board.** That's an acceptable
  recovery for an IoT device, so the SDK doesn't second-guess Arduino-ESP32's
  drivers. `Serial.begin()` runs once, the ordinary way. An allocation that
  fails while the service is built restarts the board: `WiFiClientSecure`'s
  TLS context uses a throwing `new`. So does a task watchdog that can't watch
  the service task, about a second after a console line says so. The SDK
  avoids hangs with a generous watchdog, and it never corrupts or crosses a
  device identity.
- **`loop()`** runs at most one function handler (see Functions) and the
  reporting's own bounded work (see Reporting), and otherwise returns at once.
  Call it on every pass of the sketch's `loop()`.
  The sketch's task never waits for the network, the USB host, flash or the
  service.
- **`connected()`** is what the service saw on its last pass: a confirmed MQTT
  session with a valid clock. Use it for display or sampling, never as
  permission to switch an output, because the session can end the moment
  after. While the service is blocked, it keeps its last value. A connection
  attempt can block for about 65 s, an OTA update for its whole download.
- **`Serial` belongs to the service**, and so does `Serial0` in a build with
  USB CDC on boot, and the S2's USB with `NIVALO_SDK_USB_CDC`. The service
  reads them for the CLI and writes the console and CLI replies there. The
  sketch must not read them, and text it writes there can land inside a
  console line or a CLI reply; use `Nivalo.log()`, which also reaches the S2's
  USB, where `Serial` is UART0.
- **One owner per SDK object.** Don't combine `Nivalo` with a
  `NivaloProvisioning` or `NivaloDevice` of the sketch's own. Call `Nivalo`'s
  methods from the sketch's task (`setup()` and `loop()`).

The service task is subscribed to the task watchdog from its first pass on,
with a generous 120 s, which its device uses as well. ESP-IDF's task watchdog
has one timeout for every watched task. The subscription survives device starts
that fail. It's fed on every pass, so only a hang resets the board, and USB
doesn't go unanswered forever. A claim feeds it once more between its two
network steps, so a sketch that watches its own provisioning task at 60 s
normally isn't reset either. Each step's time is an estimate of separately
bounded waits, though: slow DNS or several MQTT reads can stretch one step. The
steps are:

- the claim exchange: an answer counts only when it is complete within 40 s
  of starting to connect, but DNS (up to 15 s), the TCP connect (5 s) and the
  TLS handshake (30 s) can hold the task for an estimated 50 s before that
  limit is checked;
- the broker probe after it, an estimated 55 s at most.

An answer that takes longer than 40 s counts as a network failure, and the
claim is retried with the same attempt. Connecting and the TLS handshake have
their own timeouts. A DNS lookup that never ends is left to the watchdog.

On each pass the service does the following:

1. It runs provisioning's loop. That loop keeps answering USB identification
   even when provisioning refused to start (encrypted NVS required, an
   unreadable record).
2. Once provisioning is ready, it starts the device with its own copy of the
   MQTT identity, because the device keeps pointers into the CA text. A start
   that failed for a temporary reason is tried again after 30 s. A permanent
   failure is tried again only once provisioning holds other credentials than
   the failed start used, or after a restart; a Wi-Fi outage alone doesn't
   retry it. A running device is never started again.
3. It restarts the board when the stored credentials may no longer be the ones
   in RAM, or when provisioning's credentials stop being the running device's.
   Both happen when USB provisioning writes new credentials, whether its
   transaction finishes or fails after switching them. The device is not looped
   again, its session ends, and the board restarts within about 100 ms, so no
   pass runs on credentials that are no longer stored. The restart reads the
   stored credentials back and finishes or retries an unfinished transaction.
   A Wi-Fi change keeps the identity and the session.
4. It loops the device and publishes `connected()`.
5. It publishes what the sketch queued (see Reporting) and prints its `log()`
   lines.

Then it sleeps until the next tick (1 ms), so the idle task runs. On the
single-core C3 the sketch's task also runs in between. While both tasks have
work there, they take turns of one tick.

Each time the session comes online, the console prints the task's stack and
heap low-water marks. By then the claim's and the broker's TLS handshakes have
both run:

```text
Nivalo service: <n> of 16384 stack bytes never used; lowest free heap since boot <n> bytes, largest block now <n>
```

The stack is of 24576 bytes on the S2, S3, C3 and C6.

A request from the CLI silences the console on that port until the board
restarts, and a USB claim does not restart it. After a claim over USB, reset
the board to see the line on the next boot's first connection. That figure
doesn't include the claim's own HTTPS exchange.

### Memory

TLS takes the most: a connection to the broker, the claim's HTTPS exchange or
an update's download takes about 62 KB of the heap at its tightest moment,
and a connection to the broker keeps about 43 KB for as long as it is up.
Whatever your sketch and its libraries keep for themselves must leave that
much free when the board connects. An update's download takes no more than
the connection: it runs alone, after the connection was given back, and the
board clears the slot before it asks for the first byte. So a sketch that
comes online can be updated over the air. On an original ESP32, with a sketch
of six variables and an update of 1,428 KB, free heap in bytes for a sketch
that keeps the amount in the first column, the lowest of two runs or more:

| Kept by the sketch | On Wi-Fi, before the broker | Lowest while connecting | Online, after 15 s | Lowest during an update |
| ---: | ---: | ---: | ---: | ---: |
| 0 KB | 101,040 | 28,380 | 58,020 | 40,080 |
| 20 KB | 79,496 | 16,928 | 36,112 | 16,392 |
| 25 KB | 74,160 | 13,620 | 31,164 | 13,308 |
| 30 KB | 69,220 | 8,456 | 26,148 | 8,316 |
| 35 KB | 63,960 | 1,536 | 20,916 | 908 |
| 40 KB | 57,984 | 412 | doesn't come online | |

What else arrives on the network at the tightest moment moves that figure, by
up to 10 KB from one run to the next. So on that chip a sketch can keep about
25 KB and connect and take updates with room to spare; 30 KB leaves 8 KB, and
35 KB is the edge.

With 40 KB the handshake runs out of memory, and the console says so at the
first such failure, also at log level error: `not enough free memory to
connect: 51 KB free, about 60 KB needed. Your sketch and its libraries must
use less`.

An update whose download fails for want of memory says so with the numbers on
the console, and its result on the website says so, such as `The download
failed 4 times: not enough free memory: the sketch and its libraries must use
less`; it is tried again like one that found no connection. On any chip, the line above shows how close the board came:
`lowest free heap since boot` includes every handshake since the start. A
value of a few KB means the next one may not fit.

On the original ESP32 the service's own task has 16 KB of stack, from the
heap. Its deepest use measured there is 6,044 bytes, over a whole connection
and an update; the longest chain its code allows comes to 12,200 bytes with an
interrupt's frame. The other chips keep 24 KB: their chains weren't bounded,
and none of them is as short of memory. So does a build with the STM32 bridge.

### Functions

A function is something the console can ask the device to do, for example
switch an LED wired to GPIO4:

```cpp
#include <Nivalo.h>

constexpr int ledPin = 4;

NivaloReply setLight(NivaloArgs args) {
    bool on;
    if (!args.getBool("on", on)) return NivaloReply::fail("Expected on to be true or false");
    digitalWrite(ledPin, on ? HIGH : LOW);
    return NivaloReply::ok(on ? "Light on" : "Light off");
}

void setup() {
    pinMode(ledPin, OUTPUT);
    digitalWrite(ledPin, LOW);
    Nivalo.function("setLight", setLight, {"Set light", NivaloDanger::Operational, R"({"on":true})"});
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }
```

- **Outputs and restarts.** The chip keeps its outputs through a restart, a
  crash and a watchdog, so a lamp that was on is still on when `setup()`
  begins. Set every output there, first its mode and then its level. The other
  way round does nothing since Arduino-ESP32 3: `digitalWrite` is ignored for a
  pin that has no mode yet, and the lamp stays on while the sketch takes it to
  be off.
- **Registering.** Call `Nivalo.function(name, handler, options)` before
  `begin()`. The rules are `NivaloDevice::function()`'s:
  - a function name, unique ignoring case, and at most 8 functions;
  - a display name of 1-128 bytes of text;
  - an argument example that is a JSON object of at most 256 bytes.

  The values are copied, and a copy that can't be allocated refuses the
  registration. `NivaloDanger` becomes the catalog's danger level: what the
  firmware states calling the function can do. The default,
  `NivaloDanger::NotStated`, leaves it out of the catalog, and the cloud shows
  that the device states no level, never that it is safe
  (nivalo-protocol#6). A function that switches an output should state one.
  The product's own level decides how a call is confirmed either way.
  `false` means the definition was refused. `begin()` then names the function
  on the console and returns `false` without starting anything, so the
  application's catalog is never published without a function the sketch
  registered. After `begin()`, registrations are refused.
- **What it changed.** `NivaloFunctionOptions("Light",
  NivaloDanger::Operational, R"({"on":true})").reports("light")` names the
  variable that shows what the function changed. The console shows that
  variable's newest reading as the control's position, with its age, and none
  without one; report the variable after the function changes it
  (`reportChanges()`). It only shows: it allows no call that wasn't allowed.
- **Arguments.** `NivaloArgs` reads top-level fields with exact,
  case-sensitive keys. It takes only an actual JSON value of the requested
  type:
  - `"false"`, `0` or a missing field is never a boolean;
  - `3.0` is not an integer, and an integer outside `int32_t` fails;
  - numbers are finite, because the command's arguments refuse anything else
    before the claim.

  A required getter that fails leaves its output unchanged. An optional one
  takes `ifMissing` only when the key is absent, and a wrong type still fails.
  Strings live through the handler call only, so copy what later work needs.
  Check every value and local limit before touching hardware. A refusal,
  `NivaloReply::fail(...)`, is reported as `handler_failed`. `JsonObjectConst`
  handlers, validators and nested arguments remain available through
  `NivaloDevice::function()`.
- **Replies.** `ok`, `fail`, `unknown` and `pending` become succeeded, failed
  (`handler_failed`), indeterminate (`execution_unknown`) and an open
  invocation. A message accompanies the terminal ACK when it is 1-95 bytes of
  protocol text. Otherwise (an empty string too) it's left out with a console
  line, and the outcome stands. Without a message (`nullptr`), nothing is
  said.
- **Where a handler runs.** A handler runs on the sketch's task, inside
  `Nivalo.loop()`, at most one per pass. Each command goes through these steps:
  1. The service checks the command, prepares its arguments, journals the
     claim, arms the invocation and offers it (`NivaloHandoff.h`). The sketch
     can take the offer at any moment with one compare-and-swap, and the
     service never holds it. The service goes on with its normal work: the MQTT
     loop and keepalive, USB identification and CLI replies. It starts no other
     command meanwhile. The claim, the prepared arguments and the armed handler
     stay as they were offered.
  2. `Nivalo.loop()` takes it and makes the final check in one critical
     section, the clock lock: it reads the time and decides. Then it leaves the
     critical section and calls the handler, with nothing in between. The
     command's deadline is monotonic and kept in microseconds: `expiresAt`
     converted from the clock's anchor at the claim. Each SNTP sample is handled
     completely under the same lock the moment it arrives, in arrival order: it
     shortens the deadline at once, trusted or not (a sample that puts UTC
     later moves it earlier, and none moves it later), and the trust rules judge
     it. Nothing is queued, so no sample is ever dropped. An expired deadline
     (`expired`) or an untrusted clock (`clock_unsynced`) means the handler is
     never called.
  3. The sketch keeps what the handler returns. A handler must return quickly,
     and work that takes longer returns `pending()`. Taking the invocation
     starts a one-shot 30 s timer, which stops as soon as the handler returns
     (`pending()` included). If it fires first, its callback, on the esp_timer
     task and independent of the service, prints one line and restarts the
     board, because the output would otherwise stay as the handler set it.
     `setup()` then brings the outputs up safe, and the command reads "may have
     run".
  4. The service records the result in the invocation and the journal, and
     sends it.

  The service withdraws an offer only once its deadline has passed, again with
  one compare-and-swap. That loses cleanly to a take: once the sketch has the
  invocation, it's never timed out or run twice. A duplicate delivery is
  answered `running`, or from the journal, and never runs again.

  New credentials over USB (a provision or a claim) never replace the
  identity under an invocation. An offer is withdrawn first (`failed`,
  `handler_failed`: it never ran), and a running handler is waited for. The
  CLI's request is answered once the credentials are stored, and the board
  then restarts.
- **Work that takes longer.** In the handler:
  1. Save `Nivalo.functionToken()`, which is nonzero only during the handler
     call.
  2. Copy the validated inputs.
  3. Start the work and return `NivaloReply::pending()`.

  Later, from `loop()`, call `Nivalo.complete(token, NivaloReply::ok("Blink
  finished"))` once, with outcome and message as one record. A zero, stale or
  repeated token is refused, and so is a pending reply. A completion made
  inside the handler before it returns `pending()` waits for that, and
  `functionToken()` keeps its value until the handler returns. One made by a
  handler that then returns a result is dropped. The device takes no other
  command until the completion is journaled. Give the physical action a time
  limit of its own: a reset after the claim reports "may have run" and never
  starts the action again.

### Updates

`Nivalo.onOta(callback)` (set during `setup()`; `nullptr` removes it) hears an
update's progress on the sketch's task, inside `Nivalo.loop()`, in order. It
goes through the same handoff as function handlers: one callback per pass, and
a phase before any command that comes after it. It must return within
milliseconds, under the same 30 s budget as a handler. `Nivalo.loop()` called
from inside a callback does nothing (the console says so once). The design's
light, with its update latch:

```cpp
#include <Nivalo.h>

constexpr int ledPin = 4;
bool lightOn = false;
bool updating = false;

NivaloReply setLight(NivaloArgs args) {
    bool on;
    if (!args.getBool("on", on)) return NivaloReply::fail("Expected on to be true or false");
    if (on && updating) return NivaloReply::fail("Updating firmware; try again later");
    digitalWrite(ledPin, on ? HIGH : LOW);
    lightOn = on;
    return NivaloReply::ok(on ? "Light on" : "Light off");
}

void onOta(NivaloOtaPhase phase) {
    // Safe whatever the phase. A failed update never turns the light back on by itself.
    digitalWrite(ledPin, LOW);
    lightOn = false;
    updating = phase != NIVALO_OTA_PHASE_FAILED;
}

void setup() {
    pinMode(ledPin, OUTPUT);
    digitalWrite(ledPin, LOW);  // safe from the start, after every restart too
    Nivalo.function("setLight", setLight, {"Set light", NivaloDanger::Operational});
    Nivalo.onOta(onOta);
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }
```

- `NIVALO_OTA_PHASE_STARTING`: latch the outputs safe. Nothing is downloaded
  until this has returned. Meanwhile the service keeps its session, answers
  duplicates and rechecks the job's deadline. A job that can no longer be
  activated before the sketch runs the callback is never downloaded, and fails.
- `NIVALO_OTA_PHASE_FAILED`: the update ended without a restart (refused,
  rejected, expired, or indeterminate). Keep the outputs safe: a failed update alone never rearms
  anything.
- `NIVALO_OTA_PHASE_RESTARTING`: the board restarts next. The restart waits up
  to 2 s for the callback, feeding only the watchdog meanwhile; `setup()` brings
  the outputs up safe again either way.

Every STARTING the callback hears is followed by its job's end (FAILED or
RESTARTING), and no phase is ever dropped: an update is taken only while the
handoff has room for both of its phases. Otherwise it waits at the broker until
the sketch has heard earlier ones.

After an update the new version runs on trial ("Updates on trial (protocol
v1.2)"). `Nivalo.onTrial(check)`, before `begin()`, adds the sketch's own say:
`Nivalo.loop()` calls `check` on each connection until it returns
`NivaloTrial::Good` (keep this version) or `NivaloTrial::GoBack` (return to the
previous one); `NivaloTrial::Wait` asks again on the next pass. Its first
`Good` or `GoBack` for a connection stands. It must return within milliseconds,
and `Nivalo.loop()` called from inside it does nothing, as in a callback.
Without a check, `loop()` running for 10 s of a welcomed connection is enough.

```cpp
NivaloTrial sensorAnswers() {
    return sensor.ready() ? NivaloTrial::Good : NivaloTrial::Wait;
}

void setup() {
    Nivalo.onTrial(sensorAnswers);
    Nivalo.begin();
}
```

The update itself (download, verification, the pending record, the fresh clock
check and the single activation) runs on the service task, as before. The
sketch's own timers keep running throughout. The template's board profiles
leave the SDK's status LED and status pixel off. On a standalone board the
update touches no pin: only a secondary MCU's programming pins are ever
configured, and only in bridge builds.

### Reporting

Variables, readings, events and state, from the sketch's task. A button
counts its presses, and the chip reports its temperature once a minute:

```cpp
#include <Nivalo.h>

constexpr int buttonPin = 5;  // a push button to GND
int presses = 0;
String mode = "idle";

bool pressed = false;
uint32_t changedAtMs = 0;
uint32_t sampledAtMs = 0;

void setup() {
    pinMode(buttonPin, INPUT_PULLUP);
    Nivalo.variable("presses", presses);
    Nivalo.variable("mode", mode);
    Nivalo.begin();
    Nivalo.reportChanges();  // the first values, sent once the board is online
}

void loop() {
    Nivalo.loop();
    const uint32_t now = millis();

    // A debounced press: one event, a state transition and the changed variables.
    const bool down = digitalRead(buttonPin) == LOW;
    if (down != pressed && now - changedAtMs >= 50) {
        pressed = down;
        changedAtMs = now;
        if (down) {
            presses++;
            mode = presses % 2 ? "manual" : "idle";
            Nivalo.publish("buttonPressed");
            Nivalo.state("mode", presses % 2 ? R"("manual")" : R"("idle")");
            Nivalo.reportChanges();
            Nivalo.log("button pressed");
        }
    }

    // One deliberate reading a minute.
    if (now - sampledAtMs >= 60000) {
        sampledAtMs = now;
        Nivalo.telemetry("chipTemperature", temperatureRead(), "C");
    }
}
```

- **Variables.** `Nivalo.variable(name, value, unit)` before `begin()`
  registers a variable of the sketch that lives as long as the sketch: `bool`,
  `int`, `unsigned int`, `long`, `unsigned long`, `float`, `double` or
  `String`. The name is unique ignoring case, there are at most 12, and a unit
  is 1-32 bytes of text. Registering puts the definition in the catalog and
  sends no value, so the console shows the variable before its first reading.
  A refused registration stops `begin()`, as a refused function does. Only the
  sketch's task reads the variable.
- **`reportChanges()`** reads every variable now and sends the first value of
  each, then only the values that changed since they were last queued. They go
  as one sample stamped with the call's time, in messages of their own (more
  than one only when the values need it). An unchanged value sends nothing.
  Each value is compared by a SHA-256 digest of its wire text (a number's exact
  decimal text), and the variables are read in place: a snapshot copies no
  `String` and allocates nothing. A value with nothing to send is skipped: a
  number that is not finite, text over 512 bytes or not UTF-8, or a `String`
  without a buffer (moved from, or an allocation that failed). `bool` goes as
  the text `true` or `false`. `false` means it was refused
  (offline, or the queue full); the latest changed values then follow by
  themselves 1-30 s after it becomes possible, until the identity changes. So
  a call in `setup()` sends the values once the board is first online. A value
  is the one compared against only once it has been queued, so a refusal never
  hides a change. Text that does not fit a message even alone (it escapes past
  the byte limit) is never sent, and `reportChanges()` returns `false`.
- **`telemetry()` and `telemetryRaw()`** record one reading, repeats included,
  stamped with the trusted clock at the call. Readings of the same millisecond
  share a sample. They go as one message at 8 samples, 24 readings or the byte
  limit, or 5 s after the first. A refused reading leaves the pending ones as
  they were. A snapshot sends pending readings first, in a message of their
  own.
- **`publish(name, data, severity)`** sends an event. `data` that is JSON
  becomes the event's data, other text its literal `raw` text (at most 1024
  bytes). JSON over the protocol's limits (too deep, or more than 192 values in
  the whole message) is refused, never sent as text instead. Severity is
  `debug`, `info`, `warning`, `error` or `critical`.
- **`state(name, valueJson)`** records one state observation, `state.<name>`
  in Activity. `valueJson` is one strict JSON value, such as `"\"auto\""`.
- **`log(text)`** prints `sketch: <text>` on the serial console, cut at a
  character to 120 bytes, and sends nothing. Control characters print as `?`,
  so a line never breaks the CLI's framing. Four lines wait for the service;
  more are dropped.
- **`logToConsole(text, severity)`** sends event `log` with the text as literal
  `raw`, whatever it looks like (`42`, `null`). It's billed like any event.

Each helper reports local admission and copies what it needs before it
returns. `true` means queued (for `reportChanges()`, also: nothing changed).
`false` means refused at once: an invalid name, unit or value, a message over
the protocol's limits (checked whole, envelope included), no session (offline,
or before `begin()`), or a full queue. Only a refused snapshot is retried. Up
to 32 messages wait in RAM, each at its real length in about 5 KB (the largest,
a full batch or snapshot, takes 2.9 KB), and the service publishes them in
order on its next pass while the session is online (with a valid clock). A message leaves
the queue only once MQTT has taken it: a write that fails, or a session that
drops, keeps it first in line for the next pass. A new device start (an
identity) drops what an earlier one queued, and its first `reportChanges()`
offers every variable again. Nothing is kept across a restart.

The queue and the batch being built take about 10 KB of heap, in one block,
made only when reporting is used: by `begin()` when variables are registered,
otherwise by the first reporting call (one that can't get it returns `false`,
and a later call tries again). Nothing else in reporting allocates. A sketch
that only logs, or uses functions alone, never makes it. The service prints at
most four `log()` lines per pass, so continuous logging never holds up its
protocol work.

Usage per organization and UTC month is `ceil(readings / 16) + events + state
observations`. Heartbeats, definitions and command ACKs are free, so an idle
sketch costs nothing. Debounce inputs, sample slowly, and report variables with
`reportChanges()` after transitions rather than on every pass.

### Settings

A setting says how the board behaves from now on, such as how often it
measures. It is a variable of the sketch with a default; its value is chosen in
the console, for the device or for the whole product, and kept on the board:

```cpp
float interval = 60;   // the default; holds the present value from here on

void configure() { /* e.g. restart a timer with the new interval */ }

void setup() {
    Nivalo.setting("interval", interval, {.min = 5, .max = 600, .unit = "s", .label = "Measure every"});
    Nivalo.onSettings(configure);   // optional
    Nivalo.begin();
}

void loop() {
    // ... use interval ...
    Nivalo.loop();
}
```

- **Declare** before `begin()`: a `float`, `double`, `int`, `long`, `bool` or
  `String` variable of static lifetime (a global), at most 16 of them. Any
  other type doesn't compile. A name is 1-24 letters, digits and `_.-`,
  starting with a letter, and no two settings differ only in letter case. The
  options, all optional and in this order: `min` and `max` (numbers only; an
  `int` or `long` gets the range it can hold if you give none), a `unit` of up
  to 32 bytes (numbers only), a `label` of up to 48. A `String` holds 0-64
  bytes without control characters. A variable is one setting only. A
  declaration that isn't valid, a 17th, a second one on the same variable, or
  one whose default would take all the defaults past 1,024 bytes is refused:
  `setting()` returns `false`, `begin()` says why on the serial console, and
  the sketch goes on without it, its variable at the default.
- **Read** the variable as any other. It changes only inside `Nivalo.loop()`,
  every setting of a set at once, never in the middle of your `loop()`'s own
  code: call `Nivalo.loop()` at its end. Don't assign it yourself; the next
  value Nivalo takes replaces yours. A number keeps the exact decimal it was
  given: a `float` holds the nearest value it can (0.1 is 0.1f), and the board
  reports 0.1. A `float`'s default is its shortest decimal (`100.1f` is 100.1,
  so `.min = 100.1` takes it). A number has at most six decimals: a finer
  default is rounded to them, and the variable holds that rounded value from
  the start. An `int` or `long` takes whole numbers only.
- **`onSettings(callback)`** is called from `Nivalo.loop()` right after values
  changed, to configure the sketch from them (also in the first
  `Nivalo.loop()` when `begin()` put the values the board kept into the
  variables). It is told, nothing more: Nivalo never calls a function because
  a setting changed, and never repeats a missed action. Something to do once
  is a function.
- **Where the values come from.** After a restart the variables hold the
  values the board kept on the line after `Nivalo.begin()`, also without Wi-Fi
  or network time: the service reads them first, and `begin()` waits for that
  up to a second (a sketch without settings doesn't wait); when the hand-over
  takes longer, they come with the first `Nivalo.loop()`. Online, the server
  sends its values as one set; the board takes it whole, writes it, and only
  then does the sketch see it; Nivalo shows it as taken once the sketch has
  copied it. A set that comes before the sketch has copied the one before
  replaces it, so the sketch may skip one: a setting is a state, not an event.
  A set it refuses (a value of the wrong type or out of range, a name it
  doesn't declare or one missing) changes nothing; the console line and the
  console in the browser say why. A power cut during a write leaves the set
  before it. Without a server that answers polls the board keeps what it has,
  the defaults on a new board.
- **After an update.** New firmware keeps each value its own declaration still
  takes (the same type, within its range) and starts the others at their
  defaults; a removed setting is dropped. This also holds when an update goes
  back to the version before. While a new version is on trial (Updates on
  trial) it takes no new values and writes none: they come once it is kept. A new claim starts from the sketch's defaults:
  values belong to the device identity, never to the next owner.

Each declaration takes about 380 bytes of heap, and `begin()` adds 2.5 KB for
reading and writing a set; nothing is allocated for settings after that, and a `String`
setting's buffer is reserved for 64 bytes, so a new value never allocates
either. A sketch without settings makes none, offers
none, and writes nothing for them. The virtual board speaks protocol v1.1,
which has no settings: there they keep their defaults.

### Sleep

After the wake the program starts over from `setup()`, as with any deep sleep.
A board on a battery measures once per wake, reports and sleeps:

```cpp
void setup() {
    Nivalo.begin();
    Nivalo.telemetry("temperature", readTemperature(), "C");  // once per wake
    Nivalo.sleepFor(15 * 60);                                 // back in 15 minutes
}

void loop() { Nivalo.loop(); }
```

Nothing is reported in `loop()`: it runs many times a second while the board is
awake, so a reading there would be one per pass. The reading taken in `setup()`,
before the connection, is kept with its own time (stored readings) and goes
after the first welcome of a start that got network time. What a start without
network measured gets its time from the clock the board keeps through its
sleep, for about 95 minutes of sleep without network time (Readings kept while
offline); after that it is counted as lost at the next start. A reading that
arrives within two minutes, as one taken in the same wake does, is the board's
present value: the device page shows it, and alerts and rules see it. An older
one goes to the history only. The store opens just after `Nivalo.begin()` returns: a reading taken before then
waits for it, at most three seconds, once per start (not at all after
`keepReadings(0)`).

`Nivalo.sleepFor(seconds)` returns at once. The board sleeps once Nivalo has
nothing for it: no function or update running, no settings on their way to the
sketch, not on trial, and Nivalo's answer is that it may go. Settings Nivalo
sends just then are written, copied into your variables and reported first; if
that doesn't happen within the minute, they come again at the next wake. It
wakes `seconds` after the call: 5 s to 7 days, and a value outside that is
limited to it, with one console line. You may call it again: the latest value
counts, the same value again keeps the time, and `sleepFor(0)` takes it back;
a change that comes while the board is saying goodbye counts from the next
start. Once the board has decided to go, `telemetry()`, `telemetryRaw()`,
`publish()`, `state()`, `logToConsole()` and `reportChanges()` return false:
nothing reported then would be sent. While a sleep is asked for, a reading goes
into the queue at once, as a message of its own, not 5 s later; with the queue
full, `telemetry()` returns false and keeps nothing of it, so you can offer it
again. The last pass before the sleep sends
what the queue holds, starting no message after 10 s. What you report before
`sleepFor()` is sent first, so report first, then call it. A
sketch that reports on every pass anyway still sleeps: the sleep waits only
for what was reported before the first call, and the full queue of messages
refuses the rest, as it does for any sketch, but every reading taken meanwhile
counts toward the plan.

While the board sleeps, Nivalo shows it as asleep until it is due back, and
keeps what a person asks for "when it wakes" until then. Readings kept in
flash go first, batch after batch while Nivalo confirms them, for at most a
minute after the welcome; the rest waits for the next start. A board that
can't reach Nivalo (no Wi-Fi, no network time, Nivalo away) still sleeps, a
minute after the call, after its last message from Nivalo or after the end of
a function or an update, so a router that is off doesn't empty a battery. From
the second wake in a row that got no Wi-Fi, a wake that hasn't joined 10 s after
the same moment goes back to sleep (a join to a known network takes 1 to 3 s, a
full scan about 3 s), with the console line `sleep: no Wi-Fi after 10 s, the
4th time in a row; sleeping`. Every eighth such wake (the 9th, the 17th...)
keeps its minute, so a network that takes longer than 10 s to join is joined
again within at most eight wakes. The count lives in RTC memory beside the kept
clock: a join sets it back to 0, and a power cut, a reset, a damaged value or a
sleep the sketch starts itself counts as none, so the minute applies again. What
it measured is written to flash before it
goes, and so are readings still waiting to be sent. Events and states still
waiting are not kept (only readings have a store): one console line says how
many. A board without a claim, or with setup open or its setup button held,
doesn't sleep. The virtual
board doesn't sleep either, and says so once.

The SDK adds only the timer: a pin your sketch set as a wake source still wakes
the board. A sleeping board with its own USB (S2, S3, C3, C6) disappears from the
computer; to flash it, hold BOOT while you plug it in, or send the update over
the air: it waits for the wake. Before it sleeps, the console prints one line
with what the time awake went to, in ms since the start: Wi-Fi, network time,
online, the first welcome, the sleep poll and the grant.

## Configuration

Copy the example config in an example project:

```powershell
Copy-Item .\include\nivalo_config.example.h .\include\nivalo_config.h
```

`include/nivalo_config.h` is ignored by git because it contains device credentials.

A sketch that needs more than the starter API constructs `NivaloDeviceConfig`
and calls `device.begin(config)`. It combines MQTT, pin-map, optional secondary UART, watchdog, NTP, and buffering
settings. `begin` returns `false` when the device cannot run a session, for
example when its boot counter is missing (re-claim the device).

### Product identity, staging and production

Each image carries one product ID and security version, set per environment at
build time. For production:

```ini
build_flags =
    -DNIVALO_ENVIRONMENT_PRODUCTION=1
    -DNIVALO_PRODUCT_ID=\"<product UUID>\"
    -DNIVALO_SECURITY_VERSION=<1..2147483647>
    -DNIVALO_API_ORIGIN=\"https://iot-api.nivalo.io\"
```

A project from the starter template sets the product ID and security version
in `src/nivalo_build_identity.cpp` instead (Build identity).

The `Esp32Only` example's advanced sketch (`src/advanced/main.cpp`) reads
`NIVALO_API_ORIGIN`; whenever it is set, it must be the environment's origin
(Build profile).

Staging and production use **different product IDs**, so an image signed for one
environment never installs on a device of the other. The advanced sketch
builds staging in `featheresp32-staging` (product
`064c6fb6-a7f6-4646-87e3-5df87e8634f1`, `https://iot-api-staging.nivalo.io`;
`featheresp32` before release 1.0.0, which made that name Hello's) and
production in `featheresp32-production` (product
`66f13a6e-6d3c-48ef-845c-86f18297e55b`, `https://iot-api.nivalo.io`).
`esp32-s3-devkitc-1-staging` builds a staging image for an Espressif
ESP32-S3-DevKitC-1 with 8 MB quad flash. It is a USB and CI build only, not for
OTA releases: it shares `featheresp32-staging`'s firmware product ID and security
version, and the signer accepts one binary per product and version. Flash and
monitor it on the port marked USB (the S3's native USB-Serial/JTAG port, which
also carries `Serial`). `setLed` drives the kit's RGB LED through
`LED_BUILTIN`, and the SDK's status NeoPixel is off so that LED has one
driver. That is the LED on GPIO48 of the original board revision. Revision 1.1
kits have the RGB LED on GPIO38, so on them this example's `setLed` lights
nothing. On a v1.1 kit with the same 8 MB quad flash the rest of the firmware
works; Espressif also sells v1.1 kits with octal flash, which this profile
doesn't target. Using the onboard LED of a v1.1 kit takes a board variant with
the LED on GPIO38 and that firmware's own product ID: an image signed for one
product never installs on the other, so a build for one revision can't move
`setLed` to the wrong pin on the other.
These product IDs must be registered with the matching platform environment.
Raise `security_version` in `platformio.ini` with every release.

The product ID the device accepts is the one compiled into its running image;
moving a unit between environments takes a USB flash of the other
environment's image. Without `NIVALO_PRODUCT_ID` (for example an Arduino IDE
build) every OTA job is rejected. The SDK refuses to build a product ID that is
not a canonical lowercase UUID, a product ID without a security version or the
other way round, and a `NIVALO_API_ORIGIN` of another environment (Build
profile).

`NivaloMqttConfig::apiOrigin` names the API origin (`https://host[:port]`).
Firmware is downloaded only from that origin; without it every OTA job is
rejected.

## Runtime provisioning and claiming

`NivaloProvisioning` removes compiled production Wi-Fi and MQTT credentials.
On first boot it starts a `Nivalo-Setup-xxxxxx` access point protected by the
unit's setup code (below), a wildcard DNS captive portal and a non-blocking web
server. The user submits Wi-Fi plus an eight-character
one-use claim code. A claim joins Wi-Fi in attempts within a 45-second window
(`src/NivaloClaimWifi.h`). The SDK owns the retries: Arduino's auto-reconnect
is off until the claim's network is connected, so only the core's single
retry per boot runs beside them. An attempt ends 3 s after a disconnect the
station didn't cause (unless it associated again meanwhile), 10 s after an
association that got no address, after 15 s without either, or when the
window passes; the next one joins the claim's own network and password again.
Two attempts in a row that don't find the network, or three that the network
refuses (a 4-way or handshake timeout, an authentication failure: mostly a
wrong password), end the claim early with that reason; a third handshake
timeout with a lower transmit power still to try (below) gets that try first; otherwise the last
attempt's reason ends it once the window has passed. A single failed
association no longer decides a claim. A connection counts only when the
station associated since the join began and its configuration is exactly the
claim's network and password; any other counts as a failed attempt. The
warning that gives up lists how each attempt ended (its ESP-IDF disconnect
reason, `no address` or `timeout`). A claim that fails keeps its
pending attempt: the same code with corrected Wi-Fi, or a new code, starts it
again (over USB at once), and the next boot resumes it. Once connected,
provisioning starts SNTP and waits for a valid clock using bounded attempts
with backoff; claim HTTPS and MQTT identity validation fail closed until then.
"Valid" is the device clock of the MQTT session (an SNTP synchronisation in this
boot, at most 6 h old, no unrecovered backward step), shared by provisioning,
the session and OTA; a plausible wall clock retained over a warm restart does
not count.
Before its first HTTPS request, the device generates an ECDSA P-256 proof key
and a 32-byte MQTT credential and persists the entire pending attempt in
Preferences (see "Credential storage" below).
The request uses certificate-validating HTTPS and redirects are disabled. Claim codes,
passwords, response bodies, and signatures are never printed.

Some boards can't send reliably at the radio's full transmit power: they
associate, then lose their handshakes, DHCP or TLS (`src/NivaloWifiPower.h`).
So the SDK searches the steps (20, 15, 11 and 8.5 dBm) when connections fail.
A failure that points at too much power moves to the next lower step not yet
tried: a join the access point heard and then lost (an association without an
address, or reason 15, 204 or 39), a claim exchange or broker probe that got
no answer at all while the station was connected, or two such MQTT connects in
a row (an HTTP status, a CONNACK or a TLS error is an answer, and moves
nothing). A join the access point never heard moves to the nearest higher step
not yet tried, else back to where the join started (full power for a claim,
the board's own step otherwise); less power never helps a join that wasn't
heard. Each direction tries its steps once before starting over, and a
connection that works ends the search. A claim starts at full power, and the
step it succeeded at is kept in NVS (namespace `nivalo-radio`): the board
starts there on every boot, and its own failures move it for that boot only.
The setup access point runs at full power. The SDK leaves the power alone when
the sketch sets it (`WiFi.setTxPower()`), and when the sketch runs the station
itself without `NivaloProvisioning`. The console says each change.

The response contains only a non-secret device/MQTT identity; the MQTT password
never leaves the device. The body is read into a fixed 3072-byte buffer and
must match `device-claim-response.schema.json` exactly (canonical lowercase
device UUID, DNS host, printable-ASCII client ID and user name of at most 128
bytes, CA of at most 2048 bytes) before anything is probed or promoted
(`NivaloClaimResponse`, which copies every value out of the buffer before it is
wiped and freed). A lost response or reset reloads and retries the exact
same attempt, allowing the server to return the same identity idempotently.
Submitting the same still-pending code again reuses that attempt and its key
material while allowing new Wi-Fi input; a different code creates a fresh
attempt.
After the returned MQTT TLS identity connects successfully, credentials and the
device proof private key are promoted through an A/B Preferences slot: the inactive slot is
written and read back before the active selector changes. On boot, a pending
attempt whose proof key and MQTT credential match the active identity is treated
as already committed and cleaned up without repeating the claim exchange. This
reconciles a reset between the active-selector write and pending-record removal.
The selector is the commit point, so only the slot it names is used. A selector
that doesn't read as `A` or `B` (missing, which is also how NVS reads an entry
it erased after a failed CRC check; unreadable; or another value) proves
neither slot current: the other one could be older, or newer and never
committed. Then neither slot is used, whatever they hold. The board starts as
one without credentials (a pending claim continues, otherwise setup opens)
rather than connecting with credentials that may be stale, and the console says
so once. Nothing is erased: a claim or a USB provision commits again and writes
a selector. A selected slot that is missing, unreadable or damaged also means
no credentials, and the other slot isn't used either. A commit writes no slot
when the selector is there but can't be read, after reading it twice more: it
could name either slot, so writing "the other one" could overwrite the live
credentials. The commit fails, and the console says why. Once a commit has
written the selector, a selector or credentials that don't read back are read
twice more; if they still don't, the commit is unconfirmed rather than failed,
because the board may already be committed to the new slot. In both cases the claim stops instead of retrying or opening setup. Every start
also passes a readability gate first, before it recovers a USB stage or resumes
anything. The gate reads each claim record: the selector, both slots, the
pending claim's key and the older one it falls back to, and the USB stage. If
any of them is present but can't be read, the start stops: nothing is written,
no stage is recovered, no pending claim is resumed and setup doesn't open. A
missing or invalid record keeps the rules above. A failed or unverified
`factoryReset()` erase holds the board the same way, as does a foreign USB
stage that can't be discarded. A read that fails after the gate also stops the
start: the selector, the slot it names, or the pending claim. It is never taken
for no credentials or no claim.
Every guarded request runs the same gate again before it acts, not only the
start. That covers the claim exchange, setup (the setup button included), the
setup page's form, and a USB claim, provision or setup-code write. A record
that becomes unreadable after a clean start therefore holds the board then,
before anything is written. While the board may hold a claim it can't confirm,
it takes no claim, USB claim, USB provision or setup-code write, and opens no
setup. USB identification still answers. It logs the cause once, says so when
the cause was a lack of memory rather than storage, and keeps its pending
record. It reads the store again every minute, and once every claim record
reads, it restarts. That start finishes the claim from what the store holds:
the committed identity if the selector names it, otherwise the same pending
attempt. It restarts for this at most once per power-on; after that it stays
held until it's power-cycled. Only `factoryReset()` with an erase it can verify
(every record reads as absent) lifts the guard sooner. A failed erase leaves
setup closed.
The pending attempt is read with the native NVS API: only "not found" counts as
no attempt. A pending record that cannot be read is never taken as absent or
cleared; the start stops as above. One that reads but isn't an attempt is
handled as before: the unit runs only if its active identity's protocol state
already reads back, and otherwise reports an error until a restart (or the
setup button starts a new claim). No recovery acknowledgement and no
pending-record cleanup happen before the identity's journal and boot counter
read back.
Factory provisioning
therefore leaves no partial identity when Wi-Fi, HTTPS, validation, or storage
fails. Existing devices can enter setup mode by holding the configured button for
three seconds; submitting a blank claim code changes Wi-Fi, keeping the prior
identity, once the new network connects and the clock is valid. Connected means
an address on the station configured for the new name and password, joined
since the change began: a try of the old network that was running is ended
first, and a radio that refuses the new details fails the change at once, so a
mistyped password always leaves the old network saved. The identity
itself is then checked by the device's own MQTT session (a separate probe with
the same client ID would displace it). Calling `factoryReset()` explicitly
removes both slots and re-enters setup.

A commissioned unit that loses its saved WLAN for 20 seconds (at startup or
later), or cannot get a valid clock, opens the setup access point for a Wi-Fi
change and keeps the station running (AP+STA): the saved WLAN is tried every
30 s (`wifiRetryBaseMs`), each try with its 20 s window. While somebody is
joined to the setup access point, each try's search would take the radio from
them, so the next waits 30 s after the last one ends, then with doubling waits
up to 5 minutes (`wifiRetryMaximumMs`); once they leave, the 30 s apply again.
A station associated with the network but still without an address gets up to
60 s from its association before its try ends or the next one starts: a router
that has just come up has its Wi-Fi before it hands out addresses, and a new try
would start the join over. Once it has an address on the saved network, the
portal closes and the unit continues as at startup. An address of 0.0.0.0 (a
lease that ended) counts as none here too. Without a setup code the retries run without the
access point. The setup button opens the portal without these retries.
The portal's web server listens only on the access point's address
(`192.168.4.1`) and serves only clients from the access point's subnet, so the
station's LAN cannot reach it. The wildcard captive DNS runs only in AP-only
setup; during an outage open `http://192.168.4.1` directly.

Committing a newly claimed identity also prepares its protocol state: a fresh
command journal (`highWater` 0) for the new device ID and, if missing, the boot
counter. The pending claim is kept until both the credentials and that state
are durable and read back, and an interrupted commit is finished at boot.

A pending claim records the claim service it was made for (`claimOrigin`: the
scheme and host of `claimUrl`, lower-cased, and its port). It is stored under the
NVS key `pendingV2`, which older firmware never reads, so a downgrade cannot
resend it; the `pending` key older firmware wrote is still read when
`pendingV2` holds nothing. At boot a pending claim is continued only with its own
service, and only one this build may use: after a USB flash of another
environment's image, or when the record comes from older firmware that did not
store its service, the attempt is discarded unsent, the console says so, and
the unit starts as if it had no pending claim (claim it again). A committed
claim is still finished. The claim exchange checks the same before it sends
anything, so the image's own logic never sends a claim code or proposed
credential to another environment.

`NivaloProvisioning` lower-cases the scheme and host of its `claimUrl` once,
when it starts, and uses that form throughout, so a URL written in capitals is
admitted, recorded and sent alike. If that copy can't be allocated, `begin()`
stops with an error before anything touches NVS, so a pending claim stays as it
was and a restart resumes it.

After a USB downgrade across this change (to an SDK before the build profile),
claim the unit again. Older firmware never reads `pendingV2`, and the USB stage
only supersedes the key the running firmware uses, so an attempt from before a
downgrade-and-return can look pending again. A USB downgrade across SDK versions
is a deliberate developer action, not a supported path.

A claim code typed again for a unit that was just reflashed is a new request
from a person or the CLI and goes to the image's own claim service. A code is
single-use and valid only in its own environment's database, so the other
environment simply refuses it. This is by design.

Wi-Fi changes, credential resets and `factoryReset()` keep the setup code, the
OTA floor, the journal and the boot counter (section 15 of the spec).

Only a claim (a new device identity) initializes the journal and the boot
counter. Manually supplied USB credentials (`nivalo.cli.provision.v1`) only
update the device ID whose journal and boot counter read back on this unit,
keeping its high-water mark and boot counter. Anything else (an empty unit, such
as a replacement board given a previously used ID; a missing or unreadable
journal or boot counter; another device ID's history) is refused before anything
changes, so the device stays blocked rather than replaying an operation. Claim
such a unit instead. The compiled developer fixture
(`NIVALO_ENABLE_LOCAL_DEVELOPER_FIXTURE`, off in every stock profile) may also
initialize a unit with no protocol state at all; if its own journal and boot
counter were both lost it seeds them again, so never ship a fixture build.

### Switching environments

A board keeps its saved session (Wi-Fi, device ID, MQTT broker and
credentials, and the USB claim receipt) in NVS across uploads. A staging or
production image talks only to its own environment's MQTT broker, an exact
host and port of the platform (`src/NivaloSessionEnvironment.h`):

| Environment | Broker |
| --- | --- |
| production | `mqtt.nivalo.io:8883` |
| staging | `mqtt-staging.nivalo.io:8884` |

- **Every path is checked** before anything probes, stores or connects:
  - a claim response, on the setup access point or over USB, before the broker
    probe;
  - a USB provision, before its recovery stage is written;
  - a Wi-Fi change;
  - the saved session at boot;
  - an interrupted USB provision at boot, before recovery would commit it;
  - every MQTT connection and reconnection: `NivaloConnection::configure()`,
    which `NivaloDevice` and any sketch that uses it directly go through,
    refuses another endpoint before it stores one (`endpointRefused()`), so
    nothing connects there.

  The host is compared as a bare DNS name: letter case and one trailing dot
  don't matter, and an IP address, a URL or user information never matches.
  Another host, another port or the other environment's endpoint is refused. A
  moved broker therefore needs a new SDK release.
- **The saved session records its environment** since this check: a claim, a
  USB provision or a Wi-Fi change by a release image writes it. A session
  from older firmware has none, so its broker alone decides. A record that
  names the other environment is refused even with the right broker.
- **A refused session is set aside, not deleted.** At `begin()` the console
  says once which environment it belongs to (or that its broker is no
  environment's, naming the broker only when it is a bare host name), and how
  to go on. The image never connects with it and never acknowledges its claim
  receipt: a repeated `nivalo device claim` claims afresh. USB identification
  reports it. The board then starts as an unclaimed one: the setup access
  point opens, and a claim (USB or the access point) stores a new session that
  replaces it. Erasing the board (`pio run -e <environment> -t erase`), or
  `factoryReset()`, removes it.
- **An interrupted USB provision for a broker outside the build** is discarded
  at boot instead of being finished. The saved session stays as it is. If the
  stage can't be discarded, the start stops with an error, and a restart tries
  again.
- **The local developer fixture** (compiled-in credentials) is a
  developer-build feature: a staging or production build stops at `begin()`
  with an error.

A developer build (no environment flag) keeps the old behaviour: any broker,
any saved session, no environment recorded.

### Setup access point and setup code

Each unit has one owner-held setup code: 16 random uppercase Crockford Base32
characters (80 bits), printed on the unit's private card. It is the **WPA2
passphrase** of the setup access point and nothing else: it never appears in
MQTT, claim requests, logs or any cloud API. The access point admits one
station. There is no open access point: without a provisioned code the portal
does not start (`lastError()` and the serial console say so) and the unit can
still be set up over USB.

The code is provisioned over USB into the factory namespace `nivalo-fact`, which
no reset clears:

```json
{"schema":"nivalo.cli.setup-code.v1","requestId":"<32 hex>","expectedHardwareId":"esp32-...","setupCode":"<16 Crockford Base32>"}
```

The response is `{"schema":"nivalo.cli.setup-code.v1","requestId":"...","ok":true}`
and its check (`*xxxx`, below); the code is never echoed. Sending a new code rotates it: a running access point
is stopped (its stations are disconnected) and reopened with the new code before
the response is sent, so the old passphrase stops working at once. When the
access point cannot start, AP mode is switched off rather than left in an
earlier configuration.

**Limitation:** the portal itself stays on the Arduino stack and serves plain
HTTP on the isolated setup network. WPA2 with the setup code is the protection;
anyone who holds the code is inside the setup trust boundary. Secure boot, flash
and NVS encryption and a stronger provisioning channel are later ESP-IDF work.

### Setup button

Holding the setup button for 3 s, while the board runs, opens the setup access
point (the password-protected portal above). By default the SDK owns no pin:
`NivaloProvisioningConfig::setupButtonPin` is `-1`, and an off button never
configures or reads any GPIO (`src/NivaloSetupButton.h`). Only the sketch turns
it on: `Nivalo.setupButton(pin)` before `begin()`, or `setupButtonPin` with
`NivaloProvisioning`. A board profile with a BOOT button (the S3 and C3 kits)
doesn't turn it on by itself. `NIVALO_BOOT_BUTTON` is the board's BOOT button:
the profile's setup button (none on the Feather), else GPIO9 on the ESP32-C3 and
C6 and GPIO0 on the ESP32, S2 and S3. Hello opts in; a product sketch that drives that
pin, or wires a peripheral to it, calls `Nivalo.setupButton(-1)` (or leaves the
call out).

When it is on, the pin is configured (input, pulled up for an active-low
button) only once provisioning starts, after boot, so the pin's reset-time
strapping is left to the ROM. Holding BOOT through a reset still enters the ROM's
download mode. The button arms only after the pin has read released for 0.5 s,
so a button held through startup, or a pin something holds low, never opens
setup. A press counts once it has been stable for 50 ms; held for 3 s, and still
held at that moment, it opens setup once, and the button arms again only after
a stable release. A short press is never taken for a hold, even when the service
was busy (a network call) for longer than 3 s meanwhile.

On a board with a USB-to-UART bridge and the usual two-transistor auto-reset
circuit, GPIO0 is also driven by the bridge: a serial terminal that asserts DTR
without RTS holds it low, like a held button. One that sets both lines alike
leaves it released.

A board without a button is set up over USB, and a claimed one whose Wi-Fi is
gone opens the setup access point by itself (above).

### Credential storage

The Wi-Fi password, the MQTT credentials, the claim proof private key, the
pending claim and the setup code are stored with Preferences (NVS).
`NivaloProvisioning` uses it only where NVS encryption is actually active (NVS
encryption with an `nvs_keys` partition under flash encryption; the flash
encryption eFuse alone does not count), unless `allowPlaintextNvs` is set.
`storageProtected()` reports which one is in use.

**The example's boards use plain NVS.** Stock original ESP32 Feathers and the
ESP32-S3-DevKitC-1 run without flash encryption, and the
core's prebuilt libraries are built without NVS encryption, so every `Esp32Only` environment
and the starter template build with `NIVALO_ALLOW_PLAINTEXT_NVS=1`. Anyone with physical access to a unit
can read the Wi-Fi password, the MQTT credentials and the claim proof key from
its flash. Recovery from a lost or tampered unit: revoke (retire) the device in
the platform, which disables its credential, and re-claim the hardware, which
issues a new identity; change the Wi-Fi password if it may have been read. Flash
and NVS encryption come with the later ESP-IDF re-platform.

Compiled developer fixtures exist only inside
`NIVALO_ENABLE_LOCAL_DEVELOPER_FIXTURE`, which defaults to `0`.

### Setup over USB

`NivaloProvisioning` also owns the versioned USB/UART boundary used by the
Nivalo CLI and the console's installer. It serves every serial stream the
board has (`src/NivaloSerialPorts.h`), at 115200 baud 8N1 (on USB the baud rate
is only line coding):

| Chip and build flags | `Serial` | UART0 | The chip's USB | Served |
| --- | --- | --- | --- | --- |
| ESP32, or USB CDC on boot off without `NIVALO_SDK_USB_CDC` | UART0 (`HardwareSerial`) | `Serial` | not served | `Serial` |
| ESP32-S3, C3 or C6, `ARDUINO_USB_MODE=1`, `ARDUINO_USB_CDC_ON_BOOT=1` | USB Serial/JTAG (`HWCDC`) | `Serial0` | `Serial` | both |
| ESP32-S2, `ARDUINO_USB_MODE=0`, CDC, MSC and DFU on boot off, `NIVALO_SDK_USB_CDC=1` | UART0 (`HardwareSerial`) | `Serial` | TinyUSB CDC, started by the SDK | both |
| ESP32-S2, `ARDUINO_USB_MODE=0`, `ARDUINO_USB_CDC_ON_BOOT=1` | TinyUSB CDC (`USBCDC`), started by the core | `Serial0` | `Serial`, identify and info only | both |

So a board whose USB connector goes to the chip itself (Unexpected Maker ProS3,
Seeed XIAO ESP32-C3, LOLIN S2 Mini) is set up over that cable, and one with a
USB-to-UART bridge, or a 3.3 V adapter on UART0, over UART0. With CDC on boot
off and the SDK's USB off (no `NIVALO_SDK_USB_CDC`), only `Serial` (UART0) is
served; `HWCDC USBSerial` is then left alone.
`ARDUINO_USB_CDC_ON_BOOT` on the original ESP32, which has no USB of its own,
fails the build.

**The ESP32-S2's USB belongs to the SDK** with `NIVALO_SDK_USB_CDC=1` (the
`esp32s2` chip target sets it, with CDC, MSC and DFU on boot off, since any
of them makes the core start USB first; another combination fails the build,
`src/NivaloSerialFlags.h`). The core then starts no CDC and no USB before `setup()`,
and `nivaloBeginStockSerial()` (`Nivalo.begin()` calls it) makes the CDC on
interface 0, gives it a receive queue for a whole request, and only then
starts USB (`src/NivaloUsbStart.h`). Nothing is enumerated before that, so no
host can send into a smaller queue, and no queue is replaced while USB runs.
The CDC enumerates whether or not anything is written to it, and the core's
1200-baud and DTR/RTS resets into download mode work on it. On such a build:

- `Serial` is UART0. The sketch's own text reaches the USB port through
  `Nivalo.log()` (or a `NivaloConsole` line with `NivaloProvisioning`), not
  `Serial.print()`.
- A sketch that starts USB itself (`USB.begin()`, or another `ESPUSB`'s, for
  HID or MIDI of its own) before `Nivalo.begin()` keeps it: the SDK leaves the
  running USB alone, serves setup on UART0 only and says so on the console.
  Interfaces the sketch registers before then (HID, MIDI) are enumerated with
  the SDK's CDC.
- When memory for the whole-request queue runs short, the CDC gets the core's
  256-byte one and the port is **read-only**: it answers identify and info, and
  refuses claim, provision and setup code `{"ok":false,"reason":"read-only-port"}`
  as soon as the request's schema and request ID, its first two members (both
  clients write them first), have arrived. So a claim longer than the queue,
  which loses its tail and its line end, is still answered (one whose schema
  and request ID come later is refused at its line end); the rest of it is discarded up to its line
  end, or for the rest of its five-second frame lifetime when that is lost.
  info's `state` part says `"port":"read-only"` there, and identify names no
  `device`. Without any queue the port isn't served at all (USB still runs, for
  the resets into download mode). Nor is it when the core couldn't create its
  USB task, which `USB.begin()` doesn't report (the SDK looks for the task
  after it): nothing then enumerates. Each is said on the console and in info's
  `state` part (`usb`); UART0 is served as ever, and its frame buffer is
  allocated before the USB port's, so a USB port left without one never takes
  UART0's setup with it.
- The core has one CDC interface. A `USBCDC` of the sketch's shares it with the
  SDK's: whichever object's `begin()` ran last receives what the host sends.
  Don't make one; write to the port with `Nivalo.log()`.

An S2 build with CDC on boot gets the core's CDC as `Serial`, started before
`setup()` with a 256-byte receive queue that a host may already be sending
into, so the SDK leaves the queue alone and the port is read-only, as above: a
claim longer than the queue that arrives while the service is busy loses
bytes, and is refused `read-only-port`. As with the SDK's own start, the port
isn't served without the core's USB task, nor without any receive queue (the
core's `begin()` couldn't make even the 256-byte one, nor could the SDK's after
it); UART0 alone is served then, and info's `usb` says `unavailable`. A native-USB-only board such as the LOLIN S2 Mini is set up over its
USB with the `esp32s2` chip target, or another build with
`NIVALO_SDK_USB_CDC=1` and CDC, MSC and DFU on boot off.

A sketch that runs its own USB configuration, or uses UART0
for its application, passes its stream as `NivaloProvisioningConfig::cliSerial`
(that stream only) or sets `enableCliSerial` to `false`; the console then
writes nothing to UART0 either. That holds where the S2's USB is the core's
(CDC on boot) and isn't served for setup too (no receive queue, or no USB
task): the console's lines, and a `log.output` of `Serial`, still go to the USB
through the SDK's writer (DTR or not, dropped while no host has the port, never
waited on), so a terminal opened later gets the lines after it, and to UART0
only while setup is served there. The starter API starts
the streams; a sketch that uses `NivaloProvisioning` directly starts the ones
it wants (`nivaloBeginStockSerial()` starts both with their receive buffers
sized). Each runs once per boot: a second `nivaloBeginStockSerial()` touches no
port and returns what the first found (a USB start that failed waits for the
next boot: the core's descriptor builder keeps what a failed start added), and
a second `NivaloProvisioning::begin()` changes nothing and returns false.

- **Receive buffers.** USB Serial/JTAG (S3, C3, C6) drops whatever doesn't fit its
  receive queue, 256 bytes by default, and TinyUSB CDC (S2) the rest of a USB
  packet after ten ticks without room, while the CLI and the console send a
  request in one burst: a claim at its longest is already over 256 bytes.
  `nivaloBeginStockSerial()` (the starter API calls it; a sketch that uses
  `NivaloProvisioning` directly calls it instead of `Serial.begin()`) sizes each
  stock port for a whole request (4,097 bytes) before it starts it; on the S2
  with `NIVALO_SDK_USB_CDC`, before USB starts. A port started earlier keeps
  its size (also the S2's CDC when the core starts it); the function returns
  false, `nivaloStockSerialProblem()` says why, and `NivaloProvisioning::begin()`
  puts that on its console when it serves the stock streams (the starter API's
  does), once it knows where setup is served: on UART0 too when that is the
  only setup port. A sketch that serves them otherwise says it itself.
- **TinyUSB and DTR.** TinyUSB CDC (S2) writes nothing while the host holds
  DTR low (`USBCDC::write()` returns 0), and the CLI and the console keep DTR
  low, since DTR and RTS reset the chip or select download mode on boards with
  an auto-reset circuit and on the chip's own USB. So the SDK writes to it
  through TinyUSB directly whenever the bus is ready (configured and not
  suspended), DTR or not, through a 512-byte queue that feeds the 64-byte FIFO
  as the host reads (`src/NivaloUsbTxQueue.h`). Bytes wait in it across a USB
  suspend, a transfer left in the FIFO is started again after the resume, each
  chunk is dropped at its deadline (a reply's own), and nothing is kept for a
  host that went away. Clients need not touch DTR or RTS.

Both streams are served at once, without one affecting the other
(`src/NivaloCliSession.h`):

- each has its own 4 KiB frame buffer, five-second frame lifetime and 256
  bytes of reading per pass, and they take turns, so a partial request on one
  never takes bytes from the other;
- every reply, including a claim's that comes later and a held provision's, goes
  to the stream and request ID that started it;
- one change at a time, across both streams and the setup page: while a USB
  claim, the setup page's claim or Wi-Fi change, or a claim resumed at boot is
  in progress, while a provision waits for the identity gate, or while the
  board is about to restart after a provision, any other provision, claim or
  setup-code request, on either stream, is answered
  `{"ok":false,"reason":"busy"}`, and the setup page answers 503, before
  anything reads or writes NVS. Every stream goes on being read, and identify
  and info are always answered;
- on the SDK's streams a reply is queued and then pumped out at once, until it
  has left or its deadline passes, before the service goes on to anything that
  may block it for seconds (a broker connect, a claim exchange). The S2's
  TinyUSB queue moves into the 64-byte FIFO only when the service pumps it, so
  a reply left there while the service blocked would expire: a claim's answer
  was lost that way until #115. Each reply has its own deadline, 250 ms after
  it was queued: nothing of it is written after that, a later reply never
  extends it, and the S2's TinyUSB queue keeps it too. Only a stream that
  replied is pumped, and only its own port. A host waiting for an answer
  takes it within milliseconds; one that doesn't read costs the service at
  most those 250 ms, never more: a USB host that stops reading, or a cable
  pulled out mid-reply, never holds up UART0, Wi-Fi or the sketch for longer,
  and startup doesn't wait. A
  stream the sketch passes in that isn't one of these gets each reply in one
  write, as before. Before a restart, queued replies get up to 250 ms and the
  SDK's own streams 30 ms more; nothing calls `flush()`, which waits without a
  deadline on a UART with flow control;
- the console's lines go to both streams, each through its own queue, so a USB
  host that doesn't read never holds up UART0, and UART0 gets them only while
  the SDK serves it. A request silences the console on its stream until reboot,
  also when the console was configured to write there.

The requests:

- `nivalo.cli.identify.v1` returns the factory MAC address and hardware ID,
  both from the chip's six factory bytes in eFuse (`src/NivaloHardwareId.h`;
  on the ESP32-C6 the default MAC is eight bytes, which neither uses),
  and two optional members older CLIs ignore: `environment`, the environment
  the image is built for (`staging`, `production`, or `developer` for a build
  without an environment flag), and `session`: `ok` (a saved session in use),
  `none`, `other-environment` or `unknown-environment` (a saved session set
  aside; Switching environments). A third optional member, `guard`, is
  present only while the claim guard holds the board (below:
  Troubleshooting, a storage fault): `unconfirmed`, `unreadable:<record>`,
  `erase-unverified` or `stage-undiscarded`. A fourth, `device`, is the
  first 8 hex digits (`7c9e6679`) of the device ID a USB provision would be
  admitted for. That is the ID in the board's command journal, which
  `nivalo.cli.provision.v1` compares the request's against (below), not the
  saved session's. `device` is present whenever such a provision would be
  admitted, whatever `session` says: the guard doesn't hold the board, USB
  provisioning is on (it never is in a developer fixture build), and the
  journal and boot counter read back. A session set aside by a reflash for
  another environment, or cleared by a credential reset, leaves the journal,
  so `device` stays. Without it the board takes no USB provision, and the CLI
  refuses to provision a board whose `device` is missing or names another
  device. It is a check against provisioning mistakes, not security: the ID
  isn't secret, and two devices share a prefix with probability 2^-32. Every
  reply, at its longest and with its check, fits one 256-byte frame (below);
- `nivalo.cli.info.v1` reads what the running image is, one part per request,
  and changes nothing: `{"schema":"nivalo.cli.info.v1","requestId":"<32 hex>","part":"<part>"}`.
  Every reply repeats `part` and the board's `hardwareId`, so a client can tell
  the parts came from the same board; a member the image doesn't know is left
  out. A request with another part or another member is answered `"ok":false`.

  | Part | Members |
  | --- | --- |
  | `image` | `firmwareProductId` and `securityVersion` from the image descriptor (none for an image that installs over USB only) |
  | `hardware` | `chipTarget` the image was built for (a chip target of the Starter template); `layoutId` once the SDK measures it |
  | `origin` | `environment` (`staging`, `production` or `developer`) and `apiOrigin`, the origin a claim code goes to (left out above 64 bytes) |
  | `state` | `setupCode`: a valid setup code is stored; `claim`: `claimed`, `claiming` (a claim is in progress), `none`, or `unknown` while storage can't say (the claim guard holds the board, storage wasn't read, or a pending claim may have been written in part); `port`: `read-only` when the port the request came on takes no changes (the S2's USB with a small receive queue, above), else left out; `usb`: the chip's USB setup when it isn't as it should be, on any port: `read-only`, or `unavailable` (the S2's USB couldn't start, has no receive queue or USB task, got no frame buffer, or is the sketch's), else left out |
  | `claim` | `failure`: while `state`'s `claim` is `none`, why the last claim since boot failed (one of the claim's reasons below), until the next claim starts, else left out. A part of its own, so a client that checks the `state` part's members reads a board that failed a claim as before; firmware from before it refuses the part |

  A client checks `origin` and `image` before it sends a claim code: the code
  only ever goes to the origin the image was built for, and the image says so
  before any secret leaves the browser. These are the image's own statements,
  not attestation: they catch a wrong build or environment;
- `nivalo.cli.setup-code.v1` stores the unit's setup code (above);
- `nivalo.cli.wifi-scan.v1` lists the Wi-Fi networks a claim could join, so a
  client can offer a list instead of a typed name.
  `{"schema":"nivalo.cli.wifi-scan.v1","requestId":"<32 hex>"}` starts a scan
  and answers `count` once it is done, in 2 to 6 seconds (at most 15); the
  service, both ports included, goes on meanwhile. `{...,"index":<n>}`
  answers network `n` of the last scan: `index`, `ssid`, `rssi` (dBm) and
  `secure` (it asks for a password). The list holds at most 16 networks,
  strongest first, one entry per SSID at its strongest signal, only visible
  names of 1 to 32 bytes of printable UTF-8, and only networks the stock core
  can join: open, or WPA2/WPA3 personal (`src/NivaloWifiScan.h`). The chips'
  radios are 2.4 GHz only, so a 5 GHz network never appears. A scan is
  refused `{"ok":false,"reason":"busy"}` while another runs, a change holds
  the board or Wi-Fi is joining (a claim, a commissioned unit's outage
  retries), and a claim is refused `busy` while a scan runs; an index past
  the list, another member or no scan yet is `"ok":false`. The station is
  switched on for the scan and the radio put back as it was found; the setup
  access point stays up. A radio change while it runs (a claim from the setup
  page, the access point opening, a provision's restart) ends it: its request
  is answered `busy`, and the radio stays as the change left it. A scan starts
  only while Arduino's scanner has taken the completion of every scan before
  it (one of the board's, a sketch's, one that was ended or given up), and
  only when the scan the core then reports is the one the board started (the
  core's start mark and mode say so; a sketch's synchronous scan begun at the
  same moment answers `busy`, while an asynchronous one can't be told apart,
  one more reason a sketch that scans turns the offer off, below), so no other
  scan's result answers it; a scan counts as done only when the
  core says it no longer runs, and its results are never freed while the radio
  may still be storing them. A completion Arduino loses on the way (its event
  allocation failed when the heap ran out) leaves scans refused until the
  board restarts; a client then takes a typed name. The scan treats Arduino's
  scanner as the SDK's own: a sketch that runs Wi-Fi scans itself (also from a
  Wi-Fi event callback) calls `Nivalo.offerWifiScan(false)` before `begin()`
  (or sets `NivaloProvisioningConfig::offerWifiScan` to `false`), and every
  scan request is answered `busy` before the radio is touched. A scan another
  one took over (a second completion counted, or the board's marks gone) is
  answered `busy` too, its results left alone;
- `nivalo.cli.claim.v1` accepts that exact hardware ID, one bounded Wi-Fi
  object, and an eight-character one-use code matching
  `tests/cli_claim_request_v1.json`. It reuses the captive portal's
  authoritative HTTPS proof flow: the ESP32 creates and durably stages its
  P-256 proof and MQTT credential, performs the certificate-validating HTTPS
  exchange and MQTT TLS verification itself, and acknowledges only after the
  A/B identity commit and pending-secret cleanup. Its success response contains
  only the request ID, hardware ID, device ID, and success state; proof keys and
  MQTT credentials never cross the serial boundary. A claim that is refused,
  or fails on the board, is answered `{"ok":false,"reason":"<reason>"}` (#113),
  and info's `claim` part keeps it as `failure` (above) until the next claim
  starts:

  | Reason | What happened |
  | --- | --- |
  | `wifi-not-found` | the board saw no 2.4 GHz network of that name |
  | `wifi-refused` | the network refused the board, mostly a wrong password |
  | `wifi-failed` | no connection within the Wi-Fi window for another reason |
  | `wifi-lost` | the board joined the network and lost it before the claim finished (also when an exchange or broker probe failed with the network down) |
  | `time` | no network time (NTP, UDP port 123), which TLS needs |
  | `unreachable` | Nivalo's claim service couldn't be reached (DNS, TCP, a handshake timeout, HTTP 5xx, 408 or 429) |
  | `tls` | the secure connection failed (an mbedTLS error: a certificate, the board's memory) |
  | `too-slow` | no complete answer within 40 s |
  | `refused` | the service refused the code (unknown, expired, used, locked, or the plan is full: one answer for all of them, so the board tries the same attempt again like any other failure) |
  | `broker` | the code was accepted, but the MQTT broker refused the new identity |
  | `storage` | the board couldn't store the claim, may hold one its storage can't confirm, or takes no USB claims (plain NVS not allowed) |
  | `invalid` | the request doesn't fit this board (another hardware ID, a field out of bounds, another environment's claim service) |
  | `interrupted` | the setup button, the setup page or an erase ended the claim |
  | `busy` | another change holds the board, or a Wi-Fi scan runs (never a `failure`) |
  | `claimed` | the board is claimed already, with another code or other Wi-Fi details (never a `failure`) |
  | `read-only-port` | the port the request came on takes no changes (above; never a `failure`) |
  | `too-large` | the request is longer than the 4 KiB a line may be (below; never a `failure`) |
  | `failed` | anything else |

  A failed exchange is tried again with backoff, up to three times for a USB
  claim (five for one from the setup page or resumed at boot). A USB claim not
  done within 150 s of its request ends then, in whichever phase it waits
  (joining Wi-Fi: `wifi-failed`; network time: `time`; a retry wait or a
  sketch's handler still running: the last attempt's reason, or `too-slow`),
  after the storage gate (a board that may hold a claim it can't confirm
  answers `storage`); an exchange already running finishes first. An exchange and its broker probe take at most about 95 s, so a USB
  claim's answer comes within about four minutes; Add device waits five (a
  client that waits less may miss it). Any refused claim request gets a
  reason; an oversized one `too-large`, and one with more after it on its
  line `invalid` (both below);
- `nivalo.cli.provision.v1` accepts one exact Wi-Fi object and seven-field MQTT
  TLS identity matching `tests/cli_provision_request_v1.json`, writes a
  durable recovery stage, commits to the inactive Preferences slot, verifies
  both the slot and active selector, replaces any older claim with a verified
  non-secret tombstone, confirms that device ID's protocol state reads back (see
  the identity rules above; a request those rules refuse changes nothing),
  clears the stage, and only then acknowledges and restarts;
- input is NDJSON bounded to 4 KiB, 256 bytes of work per loop, and a five-second
  frame lifetime; partial, malformed, oversized, extra-field, and unsupported
  requests fail closed. The 4 KiB hold every request built from backend-issued
  credentials (plain ASCII), whatever the Wi-Fi name and password: a provision
  with every field at its limit and the Wi-Fi fields escaped as the platform CLI
  escapes them is 1,844 bytes. A longer request (up to 5,684 bytes with every
  field escaped six-fold) is answered `{"ok":false,"reason":"too-large"}` on its
  first byte past the 4 KiB, when its schema and request ID are among the
  object's members in those 4 KiB (both clients write them first; a nested
  object's don't count), and the console says why. Sent at once, it is longer than
  the port's receive buffer, so its tail and line end are lost: the rest of it
  is discarded up to its line end, or for the rest of its five seconds when
  that never comes, and the request after that is answered;
- a line is one request: one JSON object, and nothing after it but whitespace
  (spaces and tabs; a `\r\n` line end is fine). A request line carries no
  check; the `*xxxx` is the responses' alone. A request cut off before its
  line end stays on the board as a partial line for up to five seconds, and
  the next request's line end completes it (#111). Such a line, or any with
  something else after its object, runs nothing: it is answered
  `{"ok":false,"reason":"invalid"}` with the first object's schema and request
  ID (when its schema is known and its ID valid), the request the board would
  have run. The request after it gets no answer: a client waiting for its ID
  times out, and sent again on its own line, it runs; whether to send it
  again is the client's choice. A line the framer drops anyway (a `\r` that
  isn't right before the line end, as when a `\r\n` sender's `\n` is lost)
  gets no answer at all. The console's frame reset (`\0\n` at the start of
  every link) discards a partial line before it can join anything;
- each response is a frame: `\n`, its JSON,
  `*` and a check, and `\n`, so the line reads `{"schema":...}*xxxx`. The
  check is the JSON's CRC-16/CCITT-FALSE (polynomial `0x1021`, initial value
  `0xFFFF`, not reflected, no final XOR; `123456789` gives `29b1`) as 4
  lower-case hex digits. The CLI verifies it before it reads any member.
  CLIs and console installers that don't know the check can't read these
  lines, so the platform that verifies it ships before firmware that sends it.
  The leading `\n` ends whatever the port left of anything before it, so every
  response is a line of its own; the CLI skips the empty line. USB Serial/JTAG
  (Arduino-ESP32's `HWCDC`) loses bytes while the host is not reading. A write
  keeps what fits in its 256-byte buffer, so every frame, at its longest, is
  at most 256 bytes; the guarded identify reply is exactly 256. The SDK writes
  only what the buffer has room for, so none of its writes waits (a larger
  write waits while the host keeps taking bytes, and returns short after about
  2 s without progress). A write made while the driver thinks the host is gone
  drops the oldest queued bytes to make room. A `flush()` waits while the host
  makes progress, and once it finds the host gone drops everything still
  queued, including bytes a write had reported written. A response can
  therefore reach the host cut short or with a piece missing, but the next
  one is a whole line all the same. The CLI skips a damaged line: its check
  fails, or it carries another request's ID. A piece lost from the middle can
  leave JSON with the right request ID and a wrong value (a MAC short of some
  digits); the check refuses it. A CRC-16 lets a damaged line through with a
  chance of about 2^-16, and the CLI's field checks still apply to it. The
  command is then run again. The claim response is not flushed: on this
  driver a `flush()` that finds the host gone drops it, and one with the host
  stalled holds up the loop;
- provisioning accepts only TLS ports `8883`/`8884`, a canonical device UUID,
  bounded identities, and an open or valid WPA passphrase. The request and all
  credential values are wiped from the line buffer and never echoed or logged.

After a successful claim, NVS retains only the code's SHA-256 receipt
with the active identity. If USB is lost after the commit but before the
terminal response, repeating the same serial request returns the committed
device ID without another HTTPS exchange. A different code cannot replace an
active identity through this factory serial path; use the explicit reset or
audited transfer workflow. The receipt is a local recovery discriminator, not
an authentication credential: it is never returned or logged, is accepted only
over the physical serial boundary for the exact hardware ID, and is never
stored when NVS is unavailable to provisioning (no NVS encryption and no
`allowPlaintextNvs`). A later Wi-Fi change or direct credential replacement invalidates
the receipt.

Boot recovery completes a durable CLI stage before it considers a prior captive-
portal claim. A reset or write failure at any transaction boundary therefore
leaves a retryable stage and cannot acknowledge an identity that the next boot
would silently replace.

Serial identification remains available when storage is unavailable, but serial
provisioning is rejected unless NVS encryption is active or `allowPlaintextNvs`
is set. A compiled local developer
fixture also disables serial provisioning because it would otherwise mask the
committed identity after restart. Set `enableCliSerial` to `false` for products
that do not expose this physical provisioning surface.

The claim wire contract is published in `nivalo-protocol/specs/device-claim-v1.md`.
The platform backend and console implement the matching organization-scoped
code issuance, QR/countdown display, bounded expiry and failure lockout,
code/IP/hardware rate limits, serializable one-use consumption, proof and replay
validation, audited hardware transfer, idempotent exact retry, one-way MQTT
credential verification, and password-free response contract. That platform
change still requires staging deployment and end-to-end acceptance with an
encrypted physical board before the claim flow can be described as live.

The CLI request fixture is also bound to an immutable `nivalo-platform` commit
by `tests/serial_claim_contract_pin.json`. CI runs the offline, deterministic
check below; it needs no cross-repository credential or network request:

```powershell
python tests/validate_serial_claim_contract.py
```

When intentionally advancing the platform contract, compare the ESP32 fixture
directly with the file at the pinned platform commit before updating the pin:

```powershell
python tests/validate_serial_claim_contract.py `
  --platform-repository ..\nivalo-platform
```

The optional command reads the pinned object with `git show`, so it neither
depends on nor changes the platform worktree's current branch. The platform
repository is private today; do not add an unauthenticated CI checkout or copy
a credential into this repository. A future live cross-repository checkout
must use a separate read-only deploy identity. The immutable pin remains the CI
authority until such an identity is provisioned.

## Troubleshooting: a storage fault (the claim guard)

The board stops claiming when its credential storage can't confirm what it
holds, because it may hold a claimed identity it can't read. Found at boot, it
also stops connecting: no cloud session starts.
The serial console says so once, starting with `setup stopped:` or `storage:`.
USB identification then reports `guard`, one of:

- `unreadable:<record>`: a claim record (`active`, `slotA`, `slotB`,
  `pendingV2`, `pending` or `cliStage`) is there but can't be read, or there
  wasn't memory to read it. A plain `unreadable` means a record failed at boot
  but read when the board looked again to name it;
- `unconfirmed`: a claim's (or a USB provision's) commit found the slot
  selector unreadable before it wrote anything, or switched it but couldn't
  read back what it wrote;
- `erase-unverified`: an erase failed or couldn't be verified;
- `stage-undiscarded`: an interrupted USB provision for another environment's
  broker couldn't be discarded.

What still works: the sketch's `setup()` and `loop()`, its variables, functions
and local behaviour, and USB identification. What doesn't: claiming (the setup
Wi-Fi, the setup button, USB claim), USB provisioning and setup-code writes.
The cloud session depends on when the fault was found:

- at boot, no cloud session starts;
- while the board runs (a USB request, the setup button, or a claim attempt
  finds a record unreadable on a board that is already connected), claiming and
  setup stop, and the session that is up continues until the next restart.

Recovery:

1. **Wait.** The board reads the store again every minute. Once every claim
   record reads, it restarts once, and that start finishes from what the store
   holds: the claimed identity, or the same pending claim.
2. **Power-cycle it.** It restarts by itself for this at most once per
   power-on. A store that read again after that waits for a power cycle. A
   brown-out reset, or a wake from deep sleep, is no power-on: it doesn't give
   the board another restart, and one that lost the count leaves it none. On the
   ESP32-C3, C6 and S3 the chip reports a chip-level brown-out as a power-on,
   and on the C3 and S3 a super watchdog reset too, so there one of them can
   give the board one more restart.
3. **Free memory** if the console says there wasn't memory to read a record.
   That fault can hold a board whose flash is healthy: the sketch leaves too
   little heap. Free memory in the sketch, or power-cycle the board, before you
   erase anything.
4. **Erase it** if the fault persists, which means the flash is failing or the
   record is damaged beyond reading. `pio run -e <environment> -t erase`
   erases the whole flash, then install the sketch again and claim the board
   again. A sketch that uses the provisioning API directly can call
   `factoryReset()` instead: it lifts the guard only when it can verify the
   erase.

## What the serial console shows

At 115200 baud the board says what it is doing: a two-line banner once per
boot, one line each time the phase changes, and the next step whenever a person
has to act. A fresh board claimed over USB, then an OTA update:

```text
Nivalo library 1.0.0 | firmware 0.3.1 | esp32-standalone | ESP32-D0WDQ6 | production
Nivalo product 66f13a6e-6d3c-48ef-845c-86f18297e55b | security version 2 | credentials in plain NVS (readable with physical access)
Nivalo setup: not claimed, and no setup code is stored, so the setup Wi-Fi is off. Next: nivalo device setup-code --port <port>, or claim over USB: nivalo device claim --port <port>
Nivalo claim: claim request received over USB
Nivalo Wi-Fi: connecting to "Workshop"
Nivalo Wi-Fi: connected to "Workshop" (192.168.1.42); waiting for network time
Nivalo claim: network time OK; exchanging the claim code with iot-api.nivalo.io
Nivalo claim: claimed as device 3f2b6c1e-8d4a-4b7e-9c1f-2a5d6e7f8a9b
Nivalo setup: ready as device 3f2b6c1e-8d4a-4b7e-9c1f-2a5d6e7f8a9b; Wi-Fi and network time are OK
Nivalo MQTT: connecting to mqtt.nivalo.io:8883 as device 3f2b6c1e-8d4a-4b7e-9c1f-2a5d6e7f8a9b
Nivalo MQTT: online as device 3f2b6c1e-8d4a-4b7e-9c1f-2a5d6e7f8a9b (1 function, 1 variable)
Nivalo OTA: update accepted: security version 3, 1027 KB; downloading
Nivalo OTA: downloaded 25%
Nivalo OTA: downloaded 50%
Nivalo OTA: downloaded 75%
Nivalo OTA: image downloaded and verified
Nivalo OTA: new image selected; restarting
...
Nivalo OTA: update installed and confirmed; now running security version 3
```

Other lines name the setup access point to join, why Wi-Fi failed (network not
found, password refused) and when it is tried again, why the clock, the claim
or the MQTT connection failed and the back-off, a refused OTA update and why
(another product, a security version that is not higher, an untrusted key, a
bad signature), and, after an update restarted the board, whether the new image
runs or the board started its previous one. A saved session of another
environment is named once at startup, with what to do (Switching
environments). Messages are shown only for what actually happened.

- **No secrets.** The Wi-Fi password, claim and setup codes, MQTT password,
  keys, request and response bodies and signed download URLs are never
  printed. SSIDs, the access point name, the device ID and host names are; a
  configured URL is reduced to its host (no user information, port, path or
  query), and `NivaloMqttConfig::host` must be a plain host name or address
  (a value with a scheme, `@`, `/`, `?` or whitespace is refused by `begin()`).
- **Whole lines, and nothing waits for them.** Reporting code only formats a
  message into a twelve-line queue. Each line is at most 128 bytes with its
  line ending (what a UART's TX FIFO takes at once), so a longer message
  becomes several lines, the rest indented after `Nivalo `. `loop()` (and the
  OTA download loop) writes a line to `Serial` in one write, and only once
  `availableForWrite()` can take all of it. Until then the line waits, so a
  full UART, an absent USB host or one that stopped reading never holds
  anything up, and no line is ever half written. A full queue drops its oldest
  line; once it drains, the board says how many were dropped and prints the
  banner and the current phase again. A `sink` or another `output` is called
  only from `loop()`, never inside an operation, and gets each line whole; the
  SDK's own ports (`Serial`, and UART0 beside the chip's USB) are written like
  `Serial`, also when named as the `output`. One thing waits for the lines: an
  MQTT connection try, which can hold the board for seconds, waits up to a
  second for the lines still queued for `Serial`, so the last try's lines come
  out before the next try. A port that took no line through such a second
  (nobody reads it) isn't waited for again until it takes one, UART0 beside the
  chip's USB is never waited for, and nothing waits while a new version is on
  trial.
- **The CLI has its port to itself.** Once a provisioning CLI request starts
  on a port (its first `{` is read), nothing more of the console's is written
  to that port until the board restarts. Restart the board to see its status
  there again (storing credentials over USB restarts it; a USB claim does
  not). The CLI writes its own responses, one line each (see "CLI serial
  provisioning"). Console lines start with `Nivalo ` and have control bytes
  replaced, and the CLI ignores every line that is not its NDJSON response.
- **A port that takes less than it offered gets nothing more.** If a port
  takes less of a line than `availableForWrite()` said it had room for (or
  another `output` takes less than the line), the console writes nothing more
  to it until the board restarts. That cut line costs no CLI response: each
  starts on a new line. Nothing is stored wrongly. The console keeps track of
  four such ports (the CLI's included); should a fifth need it, all console
  output stops until restart.
- **No flooding.** A line prints when something changes, not for every retry:
  a reconnect loop prints its reason once and once more when the back-off
  reaches its longest wait, and the SDK never queues the same line of its own
  twice in a row. Every `Nivalo.log()` line of the sketch is printed.

`NivaloProvisioningConfig::log` and `NivaloDeviceConfig::log`
(`NivaloLogConfig`) control it; the default is `NIVALO_LOG_INFO` on `Serial`.
Set `level` to `NIVALO_LOG_WARNING`, `NIVALO_LOG_ERROR` or `NIVALO_LOG_OFF`,
`output` to another `Print`, or `sink` to receive each line instead:

```cpp
void consoleLine(NivaloLogLevel level, const char *line, void *context) { Serial1.println(line); }
// ...
provision.log.sink = consoleLine;
deviceConfig.log.sink = consoleLine;
```

`NivaloDevice::startResult()` says whether a failed `begin()` may succeed later
(`NIVALO_START_RETRY`, for example out of memory) or not
(`NIVALO_START_PERMANENT`: invalid configuration, or a device that must be
claimed again); the advanced `Esp32Only` sketch and the starter API's service
retry only the first. The console line says which.

Storage is not touched by the console: the credential records
(`NivaloCredentials.cpp`), the store, the USB provisioning commit and the
setup-code read (`NivaloProvisioningStoreCore.h`) and how a boot continues
(`NivaloProvisioningBoot.h`) are the previous code, moved out of
`NivaloProvisioning.cpp` so a host test runs every boot state through them and
through a copy of the previous version and compares every NVS call. The
console only reports from values already read: a selected slot whose text is
damaged ("this start has none") or that is missing, saved credentials no
selector names, and a damaged USB provisioning stage (ignored and kept, as
before). The changes to the previous code are the slot selection and the
commit refusal above (issue #44), which the host test checks against the
previous version without its slots.

**Quiet reads (#45):** an erased or ordinarily claimed board no longer prints
`nvs_get_str len fail: cliStage NOT_FOUND` and the like for optional keys that
are not there (the USB stage, the selector, a slot, the setup code). The store
reads them through `NivaloQuietPreferences`: the same `nvs_get_str()` calls as
Arduino's `Preferences::getString()`, in the same order on its own handle, into
the same stack buffer, with the same result and fallback for every error, and
only the line for a missing key left out, whether the key is missing at the
length lookup or gone by the read. Every other read failure is still logged.
The host test holds the calls and outcomes to the previous version's, and its
logged lines, key by key and in order, to the previous version's less those.

## MQTT session (protocol v1.1 and v1.2)

All topics are `nivalo/v1.1/devices/{deviceId}/{route}`: uplinks `telemetry`,
`events`, `state`, `definitions`, `availability`, `commands/{id}/ack` and
`ota/{id}/ack`; downlinks `commands/{id}` and `ota/{id}`, subscribed at QoS 1.
Every envelope is `nivalo.iot.v1.1` with a fresh `messageId` and a `sentAt` from
the device clock. Every message the device builds is re-checked with the strict
scanner and the 3072-byte limit before it is published.

MQTT uses certificate-validating TLS on production port `8883` or the isolated
staging port `8884`; no other provisioned broker port is accepted. Configure new
sketches through `NivaloMqttConfig`. The built-in CA bundle trusts the current
ISRG Root X1/X2 chains, and a custom broker CA can be supplied with
`caCertificate`. The connection is MQTT 3.1.1 with a clean session and a 60 s
keepalive.

Plain MQTT is only available through the explicit
`NIVALO_MQTT_TRANSPORT_PLAINTEXT_LOCAL` transport and is restricted to
single-label, `.local`/`.lan`, loopback, link-local, or RFC1918 broker hosts.
The library rejects plaintext for `mqtt.nivalo.io` and other public hosts. Do
not use `setInsecure`; certificate and hostname validation are part of the
default connection contract.

**Clock.** The clock is valid only after an SNTP synchronisation in this boot,
at most 6 h old by the monotonic timer, with no backward step of more than 2 s
since (it becomes valid again when a synchronisation reaches the last trusted
instant). UTC is the last trusted synchronisation plus monotonic time. The
library observes every SNTP synchronisation from before `setup()`; an
application must not install its own SNTP notification callback. Without a
valid clock the device opens no TLS/MQTT connection and sends nothing.

**Presence.** A persisted boot counter is advanced once per boot, before any
connection; a RAM connection counter is advanced before every CONNECT attempt.
`(boot, connection)` is the session epoch. Before each CONNECT the Last Will is
rebuilt (fresh envelope, `end`/`will`, QoS 1, retained). After CONNECT every
SUBSCRIBE packet (commands, OTA and v1.2's `x/down`) must be written
(PubSubClient cannot observe SUBACK); otherwise the device disconnects and retries. Then it publishes the retained
`birth` (with its firmware identity and `targets: ["esp32"]`), refreshes its
capability catalog and repeats the last terminal ACK. The birth also reports
`firmware.otaSlotBytes`, the size of the inactive OTA slot that an update is
written to (`esp_ota_get_next_update_partition(NULL)->size`, the same limit the
OTA precheck applies). The platform uses it to offer only images that fit the
board's partition layout. The field is left out when there is no OTA partition,
or when its size isn't whole 4 KiB sectors between 64 KiB and 16 MiB; without
it, the birth is what it was before the field existed. It needs a platform
that accepts it (nivalo-protocol#12): the v1.1 objects are closed, so an older
gateway rejects a birth that carries it. After it come (nivalo-protocol#14),
each left out when unknown: `firmware.chipTarget`, the chip target the image
was built for (the core's `CONFIG_IDF_TARGET_*`; the ROM loader boots only its
own chip's images, so it is the chip the image runs on, and the SDK reads
nothing back from the silicon to say so); `firmware.layoutId`, the
layout measured at boot (`src/NivaloLayout.h`: the SHA-256 of the 0x0c00 bytes
of flash at 0x8000 is a known layout's, `min4m-v1`, and the device runs from
one of its OTA slots and would update into the other; an older table, as on the
r1 packs or the S3 kit's 8 MB layout, reports none); and
`firmware.firmwareProductId` with `firmware.securityVersion`, the running
image's descriptor (none for a USB-only image). They too need a platform that
accepts them before an image that sends them is shipped. Last comes
`firmware.acceptsSessionStamp: true` (nivalo-protocol#7): the SDK takes the
envelope's `session` on its downlinks, so the platform stamps them with the
session they were published for ("Safe actuators", below). Every SDK before it
drops a downlink with an envelope member it doesn't know, which is why the
platform stamps only for a birth that asks. It too needs a platform that
accepts it: every API and gateway instance first, then this SDK. While connected it sends
a non-retained `heartbeat` every 600 ± 30 s with uptime, heap, RSSI and dropped
telemetry batches. `device.shutdown()` publishes the retained `end`/`shutdown`
and then sends DISCONNECT; if that end message could not be published it closes
the connection without DISCONNECT, so the broker publishes the Will instead.
After `shutdown()` the device stops observing the clock and takes no command
until it is started again: any deadline check refuses.
Heartbeats are free; a device needs no runtime telemetry for health. The Will
is built in the device's own buffer, and the MQTT packet buffer (4 KiB) and
every copied setting are checked before the boot counter advances, so a start
that runs out of memory changes nothing and can be retried (the example retries
every 30 s).

Connection management is non-blocking between attempts: failed attempts use
exponential backoff from 1 to 60 seconds plus up to 25% random jitter. While
the station has no address (it isn't joined, or its address is 0.0.0.0, as at
once when a lease ends) nothing is tried, no name lookup either, and the
back-off doesn't grow; when it has one again, the back-off starts over and the
next attempt goes at a random moment within a second, so boards behind one
router don't all arrive at once. A start that waited for its Wi-Fi (it opened
the outage's setup Wi-Fi first, as after a power cut that took the router too)
waits that moment before its first attempt as well; any other start tries at
once. An update's download try without an address fails at once. One
attempt blocks the loop, bounded by a 5 s TCP connect, a TLS handshake bound
and a 5 s MQTT socket timeout, plus up to 15 s of DNS that the Arduino core does
not let us shorten; an OTA request adds an 8 s response timeout. These are
estimates, about 35 s besides the handshake, not a guaranteed total: each
timeout bounds one wait. The handshake verifies Let's Encrypt's ECDSA chain
(three P-384 signatures) in software: about 6 s on an ESP32-C3 and 11 s on an
ESP32-S2. It gets what the watchdog leaves after those 35 s, up to 30 s: 25 s
at the default watchdog, 15 s at the minimum. The loop
registers/resets the ESP task watchdog by default (60 seconds, at least 50,
configurable through `NivaloDeviceConfig`) and feeds it before each blocking
write; a `begin()` that fails unsubscribes the task again. Below 90 seconds, a
board whose network hands it several name servers that don't answer can
restart before it connects: DNS alone can then take about 40 s.

### What a board reports (protocol v1.2)

A sketch needs no code for this. Every birth carries `x`: why the board
restarted (`reset`), the SDK's version and commit, the running program's ELF
SHA-256 (`image`), the flash family, the highest command number it has taken
(`cmd`) and, after a crash, that crash. After the birth and the catalog the
board polls on `x/up`; Nivalo's answer on `x/down`, the welcome, proves that the
platform took this connection. Until the first welcome of a connection the poll
goes again 2, 7 and 17 s after it was sent and every 30 s after that, each time
after the same birth. After every welcome the board sends the present value of
every variable, so the console shows fresh values after a reconnect. A platform
that doesn't answer polls costs one retained birth and one small poll every
30 s; the board works as before. Dates run to the end of 2099, in 64-bit time.
The virtual board speaks v1.1.

**Sleep** (section 8.5, `Nivalo.sleepFor()`). Every birth on a board offers
`sleep`. Before a sleep the board polls with `backBy`, when it will be back:
the planned wake, 20 s for the next start to reach Nivalo, and 5 % of the sleep
for the slow clock. Only Nivalo's `sleep` with that `backBy`, or no answer
within 15 s of the poll's first send, lets it go; then the retained end carries the same `backBy`, and
the timer ends before `backBy` even if the clock runs 5 % slow. After `wait`
(or `none`) it asks again once 5 s have passed without a message. A board whose
connection didn't agree `sleep` sleeps with a plain end, once 5 s have passed
without a message if its last welcome said `wait`. The board keeps the last
join's channel and access point in RTC memory. A start after the SDK's own
sleep, or one whose sketch asked to sleep, joins with them and skips the Wi-Fi
scan, and looks up the broker's address while it waits for network time; a
failed join forgets them.

**Crashes.** The core writes a core dump to flash when the program crashes
(every layout has the partition). At the next start the SDK keeps a short
record of it (when, the task, up to 16 instruction addresses, the program's
image when it is the one running) and erases the dump. The record goes with
every birth until a welcome says Nivalo has stored it; crashes after it are
only counted. A crash while the network was down is reported at the next start
that gets online. The serial console says so in one line at the start.

**The SDK's commit.** A git checkout (PlatformIO's git install, or a local
`symlink://`) gets it from `scripts/nivalo_sdk_commit.py`, the library's build
script, when the checkout has no changes. An archive (the registry's release,
or a GitHub download added to the Arduino IDE) has it written into
`src/NivaloSdkCommit.h` by `git archive`. Any build may set
`-DNIVALO_SDK_COMMIT=\"<40 hex digits>\"`. Otherwise the birth leaves it out.

**A new owner.** The catalog's record, the crash and the stored readings belong
to the device identity they were made under. A claim writes the new identity
first and then erases them, so a reset in between leaves nothing of the earlier
owner usable: the new device starts at catalog revision 1 with nothing retired
and with no stored readings. A record made by an SDK before v1.2 names no
identity and counts as the present one's; the first start names it.

### Readings kept while offline (protocol v1.2)

A reading that `Nivalo.telemetry()` (or a changed `Nivalo.variable()`) can't
send because the board is offline goes to flash with its own time, and arrives
afterwards, in order, once. This starts with `Nivalo.begin()`, also on a board
that starts without a network. `telemetry()` returns true for it. While offline
at most one reading per name is kept every 60 s; a thinned one returns false.
`Nivalo.keepReadings(seconds)` changes that, and `Nivalo.keepReadings(0)` keeps
none. Raw text over 64 bytes isn't kept while offline: `telemetry()` returns
false for it. On their way to flash, readings wait in a queue of 1 KB, about 30
of a short name, a number and a unit, while the library's task is held in a
name lookup or a handshake that gets no answer; one that doesn't fit returns
false.

- **What Nivalo does with it:** a reading that arrives at most two minutes after
  it was taken, and isn't older than the newest live one of its name, counts as
  live: it is the board's present value, and alerts and rules see it. An older
  one goes to the history only, at its own time.
- **Where:** the partition named `spiffs`, which every layout has. 128 KiB holds
  about 3,800 readings: 2.6 days at one value a minute, 6 hours at ten. When it
  is full the oldest readings stay and the new ones are counted, so the chart
  shows the gap and why. A reading taken before the clock was valid gets its
  time once the clock is valid in the same start; otherwise it is counted too.
  One taken after the clock stopped being valid (six hours without network
  time) is dated from the last valid time.
- **Through a sleep** (`Nivalo.sleepFor()`): the board keeps its time through
  its own sleep on the chip's slow clock. A start that ends in that sleep
  without network time dates its readings by it, while it may be off by at most
  5 minutes: Nivalo allows the slow clock 5 % of the time since the last network
  time, so about 95 minutes of sleep and wakes. Beyond that they are counted as
  lost, as before. So are the readings of an outage's short wakes when no wake
  had network time (a power cut in the outage) and the network needs more than
  10 s to join: up to seven, until the next wake that keeps its minute. A
  reading so dated that lies ahead of the board's clock (at
  most those 5 minutes) waits until the clock is there; one further ahead, from
  a network clock that was wrong once, goes as before. The kept clock dates
  readings and nothing else: Nivalo's
  messages, TLS and the sleep's own timing wait for network time. A power cut, a
  reset, a crash, another firmware or a deep sleep the sketch starts itself
  ends it. At the first network time after it, the console says how far off it
  was: `clock: kept through 1 h 30 min of sleep, off by 2.410 s ahead (at most
  284 s)`.
- **A sketch with its own files** (SPIFFS, LittleFS, FAT) calls its file
  system's `begin()` before `Nivalo.begin()`. A partition that holds its files is
  never touched, and the serial console then says once that readings aren't
  kept. A partition that held stored readings loses them once the sketch formats
  it.
- **Power cuts:** a cut at any moment loses nothing that was stored and repeats
  nothing that the server received. A reading taken within about a second
  before the cut may be lost without being counted: it hadn't reached the flash.
  When the flash is full, a cut can also leave uncounted some of the readings
  lost in the minute before it.
- **What it costs:** writing to flash never holds up the sketch, but erasing a
  4 KiB sector stops code that runs from flash on both cores for about 45 ms.
  That happens once per sector of new readings: every 13 minutes offline at ten
  values a minute, every two hours at one. At ten values a minute, offline half
  the time, a sector of readings wears less than 1 % of its rated life a year;
  a connection lost every two minutes, day and night, wears the two sectors
  that keep the log's state about 2 % a year.
- Nivalo sends the kept readings only to a platform that agrees in its welcome.
  The format is described at the head of `src/NivaloReadingsLog.h`.

## Telemetry, events and state

Telemetry is batched: one message carries up to 8 samples and 24 readings, each
sample observed at its own time. Usage is counted per 16 readings plus one per
event, so batching costs nothing extra.

```cpp
device.addTelemetry("temp", 21.125, "C");     // opens a sample at the first reading
device.addTelemetry("humidity", 41.5, "%");
device.nextTelemetrySample();                // the next reading starts a new sample
device.addTelemetryRaw("door", "open");
device.flushTelemetry();                     // publishes the batch
```

A full batch is published automatically. `publishVariables()` publishes every
registered variable as one sample, `publishTelemetry(name, value, unit)` one
reading at once, and `publishRuntimeTelemetry()` `uptime_s`, `wifi_rssi` and
heap figures as one sample. An invalid reading (bad name, unit or value, or a
name already in the sample, case twins included) is refused and leaves the
pending sample unchanged; only a full batch is published to make room. A
telemetry message that cannot be copied into the offline buffer counts as
dropped. Values are exact decimals with at most six
fractional digits within ±4294967295.999999; names, units and raw text follow
the protocol's limits and are refused otherwise. Publish methods return 1 only
for an actual MQTT publish.

Set `mqtt.telemetryBufferCapacity` from 1 through 8 to keep telemetry messages in
RAM while offline. Buffered messages keep their bytes (`messageId`, `sentAt`);
when full, the oldest is discarded and counted in the heartbeat's
`droppedBatches`. The buffer is volatile.

`publishEvent(name, data, severity)` sends `data` as structured JSON when it is
strict JSON and as `raw` text otherwise; `publishState(name, valueJson)` sends a
state value. The `state.` event prefix is reserved.

## Application functions and variables

Functions take a JSON object of arguments and report what happened:

```cpp
bool ledState = false;

bool validSetLed(JsonObjectConst arguments)
{
  return arguments.size() == 1U && arguments["state"].is<bool>();
}

NivaloFunctionOutcome setLed(JsonObjectConst arguments)
{
  ledState = arguments["state"].as<bool>();
  digitalWrite(LED_BUILTIN, ledState ? HIGH : LOW);
  return NIVALO_FUNCTION_SUCCEEDED;
}

NivaloFunctionMetadata metadata;
metadata.displayName = "Set LED";
metadata.argumentExample = "{\"state\":true}";
metadata.returnType = "void";
metadata.dangerLevel = "operational";
metadata.validateArguments = validSetLed;

device.function("setLed", setLed, metadata);
device.variable("ledState", &ledState);
```

`metadata.dangerLevel` is `safe`, `operational`, `disruptive` or `dangerous`.
It starts as `NULL`, which states no level: the catalog leaves it out and the
cloud never reads that as `safe`. A function that switches an output should
state one.

The arguments are the exact bytes received, parsed once into the object that
the validator and then the handler see; nothing is re-serialized in between, so
a value such as `0.9999999999` reaches the handler as sent. Integers keep their
exact value; every other number is the correctly rounded `double` of its
original token (`strtod`), not ArduinoJson's approximation, so a validator that
allows at most 1 also refuses the exact decimal of 1 + 2⁻⁵². A number that object
cannot represent (non-finite, an integer outside 64 bits, a nonzero value that
underflows to zero) is refused as `invalid_command` before the claim, like
`null`. The validator runs before the operation is claimed (`false` rejects it
as `invalid_command`). The handler and its arguments are prepared before the
claim, and the completion token and argument view are armed before the final
clock and deadline reading, so that reading is immediately followed by the
handler call; a rejection by that reading withdraws the token. The handler is
called at most once and returns:

| Outcome | ACK |
|---|---|
| `NIVALO_FUNCTION_SUCCEEDED` | `succeeded` |
| `NIVALO_FUNCTION_FAILED` (the effect certainly did not happen) | `failed` / `handler_failed` |
| `NIVALO_FUNCTION_UNKNOWN` (the effect may have happened, e.g. a timeout after an output changed) | `indeterminate` / `execution_unknown` |
| `NIVALO_FUNCTION_PENDING` (still running; report the outcome later with `device.completeFunction(token, outcome)`) | `running` to duplicates until then |

A handler that returns `NIVALO_FUNCTION_PENDING` reads its invocation token with
`device.functionToken()` while it runs. `completeFunction(token, outcome)` may
be called from any task: it only queues the outcome, and `device.loop()`
journals it on the executor; the device stays busy until that terminal result
is durable. A stale or unknown token (an earlier invocation, a duplicate
completion) is refused and changes nothing.

Handlers run from `device.loop()` and must not call it. `requestDefinitions` is
built in. Reserved names (`flash`, `requestDefinitions`, `firmware.*`, `ota.*`
in any case) and case twins of one kind are refused. Capacity is 8 functions
and 12 variables; supported variable types are signed and unsigned `int`/`long`,
`float`, `double`, `bool`, and Arduino `String`.

**Catalog.** Register before the first connection. At the first connection the
library compares the registered definitions with the catalog it reported last
(revision, digest and names are kept in NVS): an unchanged catalog keeps its
revision, any changed definition, rename or removal advances it and is stored
before it is published. Removed names are kept as tombstones and re-sent as
removes; a case-only rename always travels as its remove and upsert pair. There
is room for as many removed names as a sketch can have, 20 variables and
functions and 16 settings, so a change to a wholly different sketch always fits:
when it is full the oldest go first (of them, first those that aren't a live
name's case twin), never one the change at hand removes; their removes went out
with every refresh since, and the server keeps them. The record holds the newest
16 removed variables and functions, as library 2.0.0's does, and the oldest of
more in a record beside it, so a board that goes back to a sketch built with
2.0.0 still reads its record and reports that sketch's catalog. A change that
cannot be represented, a live name with two retired case twins (renaming one
name twice by case only), is refused: nothing is stored or published, the stored
history stays, and the device logs it. A version on trial whose catalog is
refused isn't kept (see "Updates on trial (protocol v1.2)"). A stored catalog that cannot be read is never treated as a
first enrollment or written over; the refresh is retried while connected, as is
any refresh that did not complete. After every birth and on
`requestDefinitions` the whole catalog is published in packets of at most 8
operations; `requestDefinitions` succeeds only when every packet was
published (`failed`/`handler_failed` when none was, `indeterminate` when some
were). Registrations after that are refused.

## Command execution

Generic commands and OTA jobs share one per-device sequence and one durable
journal: the highest consumed sequence and the record of that operation (ID,
class, SHA-256 of the exact payload bytes, phase, result), one NVS blob that is
read back after every write. All journal transitions run on one executor in
`loop()`; the MQTT callback only validates, fingerprints and copies the
downlink while PubSubClient's buffer is intact.

| Delivery | Device action |
|---|---|
| sequence below the high-water mark | `indeterminate` / `replay_suppressed` |
| same sequence, ID, class and payload bytes | `running` while busy, else the journaled result |
| same sequence, anything different | `failed` / `id_conflict` |
| higher sequence while busy, or without room for its ACKs | dropped, not consumed |
| higher sequence | validate, check the clock, journal `claimed`, ACK `accepted`, re-check the clock and the monotonic deadline, run once, journal and ACK the result |

The deadline is derived at the claim from `expiresAt` (in microseconds, from the
clock's anchor) and only ever made earlier, by every SNTP sample as it arrives;
expiry is checked on a fresh reading right before the effect. A `claimed`
generic record found at boot becomes `indeterminate` / `execution_unknown`. The
last terminal ACK is repeated after every birth and with every heartbeat from
RAM (no NVS write per heartbeat). ACKs that can't be sent yet wait in a queue of
six, in order (`NivaloAckQueue.h`). A full queue never pushes one out: a new
command is consumed only while there is room for its two ACKs, the last free
slot is kept for the active command's result, and a repeat of a queued ACK is
sent once, by the queue. If the journal is missing, corrupt or cannot be
written, the device accepts no
downlinks until it is re-claimed (`device.needsReclaim()`). Envelope `firmware`
metadata on an operation route is `invalid_command` (firmware placement).

### Safe actuators

An application that switches physical outputs (relays, heaters, valves) needs
to know more than a handler's arguments. These calls change nothing the device
sends, stores or decides, except the opt-in broker probe and the handler's own
ACK message:

- `device.functionContext(&context)` (`NivaloInvocation.h`): while a handler
  runs, and until a `PENDING` handler's result is recorded:
  - the command's ID and `commandSeq`;
  - `issuedAtMs` and `expiresAtMs` (the payload's times);
  - this delivery's envelope `sentAtMs` (when the platform published it);
  - the session epoch the delivery arrived in and `receivedAtMs` (the
    device's monotonic timer);
  - the delivery's session stamp, `sessionStamped` with `stampedBoot` and
    `stampedConnection`: the session the platform published it for, after it
    had processed that session's birth (nivalo-protocol#7). There is none from a
    platform that doesn't stamp yet, or for a session whose birth it hasn't
    processed (once it has seen the session at all). A delivery published before
    a reconnect the platform hadn't seen yet carries the previous session's
    stamp, which differs from the epoch it arrived in, or none if the previous
    session's firmware didn't ask for stamps. The session check refuses both.

  The three times are on the platform's clock. Returns false otherwise. Call
  it on the task that runs `loop()`.
- `device.session()` (`NivaloSession.h`):
  - `established`: this connection's CONNACK arrived, both subscriptions were
    written and the birth was published. It ends at once on any disconnect the
    transport knows of, `shutdown()` included, and a lost epoch is never
    established again.
  - `subscribedAtMonotonicMs`: when the broker granted both subscriptions (the
    second SUBACK with a success return code, 0x00-0x02; a refusal or a
    reserved code never counts).
  - `confirmed`: a complete packet from the broker (its CONNACK, a downlink, a
    PINGRESP; partial reads do not count) arrived within `confirmWindowMs`.
    `confirmedSinceMonotonicMs` and `confirmedForMs` say since when that has
    held without a gap of `confirmWindowMs`. Each packet confirms until its
    time plus the window in force then. Changing the probe interval never
    extends or restores a confirmation; only a new packet does.
  - The window is 70 s without probing, because PubSubClient pings after 60 s
    of inbound silence. `device.probeBroker(seconds)` (5-55, 0 = off, the
    default) sends an MQTT PINGREQ after that much silence, which makes it
    `seconds` + 10 s. That is the only wire addition here (MQTT lets a client
    ping at any time). A PINGREQ that could be written only in part closes the
    connection.
  - The session's epoch and `establishedAtUtcMs`, the device's clock, for
    display only.
- `nivaloPublishedForSession(context, session)`: the session check, a proof
  (below). `nivaloPublishAgeWithin(context, maxQueuedMs)`: a filter on how
  long a command waited at the platform. `nivaloArrivedAfterRearm(context,
  session, rearmDelayMs)`: the re-arm heuristic for platforms that don't stamp.
- `device.utcNowMs(&utcMs)`: the device's trusted UTC clock, false while it is
  not valid.
- `device.onOta(hook, context)`: called with `NIVALO_OTA_PHASE_STARTING` after
  an OTA job passed its prechecks and was claimed, before anything is
  downloaded; with `NIVALO_OTA_PHASE_FAILED` when the job ends without a
  restart (download refused, aborted or indeterminate, image or activation
  rejected, storage error); and with `NIVALO_OTA_PHASE_RESTARTING` right before the restart that
  follows selecting the new image (or a selection that may have happened; the
  old image may then start again). A job refused before its claim reports
  nothing.
  - The hook runs synchronously inside `loop()`. It must only latch outputs
    and return within milliseconds: no blocking, publishing or network waits,
    and no call to `loop()`.
  - At STARTING the job is claimed and its deadline runs: the hook's time
    delays the download, uses up the job's lifetime and counts against the
    task watchdog of that loop pass.
  - It returns nothing and cannot change any OTA decision. The download
    itself then blocks `loop()` until it ends.
  - The starter API's `Nivalo.onOta()` runs on the sketch's task instead
    ("Updates", above).
- `device.setFunctionMessage(text)`: 1-95 bytes of text sent as the `message`
  of the invocation's terminal ACK (spec 10.5), for example why a call failed
  and when it can work. The code stays `handler_failed`; the platform stores
  the message as the command's status message.
  - It is fixed when the result is final: when the handler returns one, or
    when a `PENDING` completion is queued. After that it can no longer change.
  - It travels with that one result, also in an ACK sent later (no valid
    clock yet, offline) or repeated with a heartbeat. It is never sent on
    another answer to the same sequence (`replay_suppressed`, `id_conflict`),
    nor on any other or built-in command.
  - Set it in the handler, or before `completeFunction()`, on the loop task.
    It is kept in RAM, so an ACK repeated after a restart carries none.

**Switching an output on after a reconnect.** A command that arrives now may be
a leftover: queued at the platform during an outage, or published before the
device reconnected and delivered to the new session. Device and server clocks
are not compared, because SNTP gives no bound on their offset. What an
application does:

1. **Order.** `commandSeq` is allocated per device, increases with every
   command or OTA job, and is never reused (spec 10.1). The device keeps the
   highest one it consumed in NVS across restarts and sessions, and refuses
   anything lower before any handler runs (`replay_suppressed`). So a handler
   never sees a command older than one already executed, and a stale on cannot
   override a newer off command. Record `commandSeq` per output anyway and
   refuse a lower one: that stays true however else the output changes.
2. **The session check, `nivaloPublishedForSession(context, device.session())`**
   (spec 10.4, nivalo-protocol#7). It is a proof, not a heuristic.
   - **What passes.** The delivery carries a session stamp, the stamp is the
     epoch it arrived in, and that session is still established when you call
     it. The platform stamps a publication only after it processed that
     session's birth, and the device publishes its birth only after it asked
     for both subscriptions. So nothing published for an earlier session, or
     before this session's birth, passes, and no re-arm delay is needed.
   - **When to call it.** Right before you energize, on the loop task, with a
     fresh `device.session()`. A pass from before a wait or a hand-off doesn't
     count, so a `PENDING` handler that switches later checks again then.
   - **What it needs.** A platform that stamps (nivalo-platform#452). Without a
     stamp it returns false, so an on is refused until the platform stamps.
   - **A refusal is final.** The command ends as `failed` / `handler_failed`
     with your message. A later, correctly stamped publication of the same
     command is answered from the journal, so the operator sends it again.
   - **Only on the full `NivaloDevice` API**, which gives handlers
     `functionContext()`. The starter API (`Nivalo.h`) doesn't expose the
     command context.
3. **`nivaloPublishAgeWithin(context, maxQueuedMs)`**: the platform published
   this delivery at most `maxQueuedMs` after issuing the command (`sentAt` minus
   `issuedAt`, both the platform's clock). The session check says nothing about
   when a command was issued: one issued during a short outage and published
   after the new birth passes it. This filter drops commands that waited in the
   platform's queue: an outage, a restart, a busy device. The gateway polls
   every second, so 5000 ms leaves room. It bounds only the time from issuance
   to publication. The way to the device and the wait for the handler are
   outside it, so it is no limit on a command's age when it takes effect; the
   lease below bounds what an on can do.
4. **A lease of the output's own time.** Switch the output off after a fixed
   time unless a new command renews it. Use the device's monotonic timer,
   from a task or timer that runs even while `loop()` blocks, and do not tie
   it to the session, which only covers lost contact. This bounds what any
   on can do once contact is lost. Whether an output may turn itself off is a
   product decision: a pump or a heater usually should, a light schedule
   perhaps not.

**On a platform that doesn't stamp yet.** Every delivery there is unstamped,
so the session check refuses every on. Until the platform stamps, an
application can use the re-arm heuristic instead:
`nivaloArrivedAfterRearm(context, session, rearmDelayMs)`. It passes when the
delivery arrived in the current session at least `rearmDelayMs` after the later
of two moments:

- the broker granted both subscriptions;
- the broker started being heard without a gap (a gap of `confirmWindowMs`
  restarts it from the next packet; nothing else restores it).

Clean sessions and non-retained commands (spec sections 1 and 2) mean nothing
published before the subscription arrives. **This is a heuristic.** It assumes
a publication that left the gateway in time reaches the device within the
delay. The gateway stamps `sentAt` before sending. It gives each publish 5 s
for its PUBACK and then drops its connection (nivalo-platform#455), but bytes
already on their way can still arrive. A 30 s republish gets a fresh `sentAt`
while an earlier attempt may still be in flight. 60 s, with `probeBroker(10)`
and a 5000 ms queue age, covers ordinary reconnects. It does not cover a
publication held up longer than that anywhere between the gateway and the
device. Never use it as a fallback for an unstamped delivery on a platform
that stamps: an unstamped publication from an earlier session can pass it.

The handler (`now()` is the device's monotonic ms, `esp_timer_get_time() / 1000`). The
heater's state and its deadline change together, in one critical section, and the deadline is set
before the output is energized. That way the lease timer, which runs on another task, never sees
the heater on with an old deadline:

```cpp
static const int64_t OnLeaseMs = 15 * 60000;      // the output's own lease
uint32_t lastSeq = 0U;                            // the command that last set the output (loop task only)

// Guarded by heaterLock: the output, its pin and its deadline change only together.
portMUX_TYPE heaterLock = portMUX_INITIALIZER_UNLOCKED;
bool heaterOn = false;
int64_t heaterOffAtMs = 0;                        // off at this time unless renewed

static void driveHeater(bool on, int64_t offAtMs)
{
    portENTER_CRITICAL(&heaterLock);
    heaterOffAtMs = offAtMs;                      // the deadline first, then the pin
    heaterOn = on;
    digitalWrite(HEATER_PIN, on ? HIGH : LOW);
    portEXIT_CRITICAL(&heaterLock);
}

NivaloFunctionOutcome setHeater(JsonObjectConst arguments)
{
    NivaloFunctionContext context;
    if (!device.functionContext(&context))
    {
        return NIVALO_FUNCTION_FAILED;
    }
    // Never let an older command undo a newer one.
    if (context.commandSeq < lastSeq)
    {
        device.setFunctionMessage("refused: a newer command already set this output");
        return NIVALO_FUNCTION_FAILED;
    }
    if (!arguments["on"].as<bool>())
    {
        driveHeater(false, 0);  // off is never refused
        lastSeq = context.commandSeq;
        return NIVALO_FUNCTION_SUCCEEDED;
    }
    // Published for the session the device is in now, read right before the effect...
    if (!nivaloPublishedForSession(context, device.session()))
    {
        device.setFunctionMessage("refused: not published for this connection; send it again");
        return NIVALO_FUNCTION_FAILED;
    }
    // ...and not held at the platform.
    if (!nivaloPublishAgeWithin(context, 5000U))
    {
        device.setFunctionMessage("refused: waited too long at the platform; send it again");
        return NIVALO_FUNCTION_FAILED;
    }
    driveHeater(true, now() + OnLeaseMs);  // renewed only by another command
    lastSeq = context.commandSeq;
    return NIVALO_FUNCTION_SUCCEEDED;
}

// In a timer or task that runs even while loop() blocks:
portENTER_CRITICAL(&heaterLock);
if (heaterOn && now() >= heaterOffAtMs)
{
    heaterOn = false;
    digitalWrite(HEATER_PIN, LOW);
}
portEXIT_CRITICAL(&heaterLock);
```

## Firmware updates (OTA)

OTA jobs arrive on `ota/{id}` with a format-2 manifest. Before any download the
device checks, in order: the `keyId` is in the compiled trust store, the ECDSA
P-256 signature over
`NIVALO-FIRMWARE-SIGNATURE-V2\n{target}\n{productId}\n{securityVersion}\n{sizeBytes}\n{sha256}\n`,
the product ID equals this image's, the security version is above
`max(running image's security version, committed floor)`, the size fits the
inactive slot, and the URL's origin equals `apiOrigin` (scheme, host, effective
port). A job's URL is lowercase `https://` with a lowercase host; any other is
refused as `invalid_command` when the job is received. In a staging or
production build that origin must also be the environment's API origin (the
same host and port), whatever `apiOrigin` the sketch configured: the download
URL is not covered by the signature. Otherwise the job is refused before any
download (`ota_rejected`, and the console names the environment's host).

The download runs alone, on every chip: once the update is accepted and the
broker has that acceptance (a PINGREQ behind it has its answer, or 10 s have
passed), the board publishes its graceful `end` (reason `shutdown`), sends
DISCONNECT and downloads with no other secure connection open, so an update
never needs more memory than the board's own connection. While it downloads,
about half a minute and more on a slow line, nobody can call a function and the
console shows the board offline; what the sketch reports meanwhile goes to flash
as while offline (Readings kept while offline). A try that couldn't start or
broke off (no connection, a transfer that broke off or stalled, HTTP 5xx, no
memory for it or for preparing the update slot) is tried again from the start, up to three more times, 5, 15
and 45 s apart, while the update's deadline allows it (the console says
"download failed (…), trying again in 15 s"); a wrong image (size, digest,
signature, chip, layout), HTTP 4xx or a write into the update slot that fails
never. A verified image restarts the board
as before; any other result connects again and is reported on that connection,
still `failed` / `ota_rejected`, with a message that says what happened ("The
download failed 4 times: no connection to the server"). Before that restart
(and before going back from a trial) the sketch's `onOta` callback hears
RESTARTING; then its reports close (they return false from there on), and what
it reported that isn't sent and the readings waiting for flash go to the store,
so nothing it was told is kept is lost. An update is the board's own work for a
sleep (`Nivalo.sleepFor()`), the waits between tries included: a board that
asked to sleep downloads, restarts, tries the new version, and sleeps once its
trial is over, a minute after the download at the earliest when it failed.

The image then streams over certificate-validating HTTPS without redirects
straight into the inactive slot; exactly `sizeBytes` bytes (an exact
Content-Length is required), the SHA-256 and the embedded product ID and
security version must match, and `esp_ota_end()` validates it. An image whose
header names another chip is refused after its first 16 bytes. On a measured
layout the update is written only to the layout's other OTA slot, and that is
checked again just before the slot is selected. A chip-target recipe's image
(its descriptor names a chip target) is refused after the download, before it's
selected, when it names another chip target, when the board's flash is octal
(the recipes drive flash in DIO; on an ESP32-S2 or S3 the eFuse flash type says
octal, or the running image was built for octal flash), or outside a measured
`min4m-v1` layout (`docs/board-packs.md`). These checks are the installed
firmware's: a board on an SDK from before one of them doesn't make it.

What a refused download leaves in the slot matters because a bootloader
fallback can start it: after a selected image stops loading, the board's loader (a pack's, from ESP-IDF 4.4, or
the build's own, from 6.1, after a PlatformIO upload) leaves
otadata selecting it, and the slots it tries before the running image depend on
the partition table. A job refused before `esp_ota_begin()` (a wrong slot size,
an HTTP error, a Content-Length that isn't `sizeBytes`) leaves the slot as it
was. `esp_ota_begin()` erases the image's sectors first, and may fail after
that. From then on the image's first 32 bytes (with the header's magic byte)
are held back and written only after the size, digest, identity and descriptor
checks above accepted it, so a download refused, cut off or stopped before then
leaves nothing a bootloader fallback could start. (Right after
`esp_ota_begin()` those bytes are read back, and a slot whose first bytes
aren't erased is refused before any write.) Once they are written, ESP-IDF
still validates the image; if that fails, or writing them fails, the slot's
first sector is erased and read back. The job is a definite refusal only when
the slot then holds no image (erased, or a first byte that isn't the magic as
the bootloader reads it); otherwise it ends `indeterminate` /
`execution_unknown`, without a restart (that could start the candidate before
the pending record and the activation reading exist). The image must
contain the descriptor magic exactly once at any byte offset, overlapping
occurrences included. The download starts only while the clock is valid and the
deadline allows it, and stops as soon as a fresh reading shows the job can no
longer be activated (`expired` or `clock_unsynced`). A pending record
(sequence, product, version, size, digest) is written and read back, the clock
and deadline are re-checked on a reading taken after that write, and only then
is `esp_ota_set_boot_partition()` called, exactly once. A definite refusal is a
zero-effect `ota_rejected`; an uncertain activation keeps the claim and reboots.
A job that ends without selecting its verified image (the pending record can't
be written, that reading refuses it, or the selection is refused) first erases
the slot's first sector and reads it back, as above, before it stores its
result. Otherwise a bootloader fallback could start the image later, past its
deadline and with nothing left to reconcile: an ordinary reset starts it when
otadata selects that slot while another image runs (a selected image that
stopped loading, or a factory app installed with `boot_app0.bin`, which selects
`ota_0`). The result (`storage_error`, `expired`, `clock_unsynced`,
`ota_rejected`) stands only when the slot then holds no image; otherwise the job
ends `indeterminate` / `execution_unknown`, also without a restart.
At boot, before connecting, a claimed OTA record with a matching pending record
is reconciled by hashing exactly `sizeBytes` bytes of the running slot: on a
match the floor is raised to at least the installed version (a higher floor is
kept) and read back, then `succeeded` is journaled, then the pending record is
cleared; otherwise (a different image, or a pending record that is missing or
damaged) `indeterminate` / `execution_unknown`. The pending record is only ever
cleared after the terminal result is durable. When the pending record cannot be
read, or the installed image runs but the floor cannot be read, the claim and
the pending record stay as they are and the reconciliation is retried every
10 s; meanwhile the job is answered `running` and nothing new starts. A
committed floor record that cannot be read disables OTA (every job is
`ota_rejected`) and is left in place for recovery; it is never taken as "no
floor". The protocol state uses the native NVS API, where only "not found"
means absent; any other read error is "unreadable".

### Updates on trial (protocol v1.2)

On a board whose boot loader goes back to the previous program when a new one
restarts unconfirmed (ESP-IDF app rollback), every update starts on trial
(`specs/cloud-mqtt-v1.1.md` section 11.5), and the birth offers `trial`. The
SDK knows such a boot loader by its bytes (`nivaloRollbackLoader()` in
`src/NivaloLayout.cpp`, the ones proven on a board: today the ESP32-S3 chip
pack's), or because this start found the running image unconfirmed, which
only such a loader makes of a newly selected image. A board on another
loader (the other chip packs', the ESP32-C6's being the 4.0.0 core's own)
offers `trial` only while it runs one, from the start that found its image
unconfirmed until that start ends; the update runs its trial all the same. A
loader joins the list once a board has shown it going back. A board that offers
`trial` takes only images whose descriptor trailer says they handle it (an
image from an SDK before v1.2 would keep itself at its first start, whatever
it does); one that doesn't takes them as before. The trial is the SDK's in an
image with a product identity: it defines Arduino's `verifyRollbackLater()`
there, so such a sketch must not define its own (it fails to link). A USB-only
image doesn't get it and doesn't say it handles the trial. A board running
from a slot its boot record doesn't name (the boot loader started it by its
fallback) refuses every update before the download, since a failed one
couldn't go back: install the firmware once over USB.

The new version is kept once, within 300 s of its start and in one MQTT
connection, Nivalo has welcomed it and the sketch's check said yes
(`Nivalo.onTrial()`, `NivaloDevice::onTrial()`); without a check, once
`loop()` has run for 10 s of that connection. Then it is marked valid, the
floor is committed, `succeeded` with `confirmed` is journaled, the pending
record is cleared and the result is ACKed; a reset in between finishes the rest
at the next start. Before the mark, a record of its own takes a real write (NVS
skips a rewrite of the bytes a record holds), and the deadline and the
connection are read again; a mark that fails or can't be read back restarts
the board with the records as they are, and the next start decides. When the check says no, or the time runs out (the network
down included), the reason (`self_check`, or `no_server` without a welcome) is
written beside the pending record, the image is marked invalid and the board
restarts into the previous version, which reports `failed` / `went_back`. A
hang, a crash or a power cut writes no reason: the RTC watchdog, armed at
program start before NVS, the network and `setup()`, resets a program still
unconfirmed after 360 s, the boot loader goes back, and the previous version
reports `watchdog` or `reset` from its reset reason. A boot loader record that
can't be read at the start counts as unconfirmed. While on trial the device
is busy (other commands wait, a redelivery is answered `running`) and writes
nothing the previous version can't read: the stored catalog stays as it is and
nothing of the new declarations is published until the version is kept, and an
NVS partition that doesn't open cleanly at the start (which Arduino might
erase) sends the board back at once instead. A version whose catalog the board
refuses (see "Catalog" under "Application functions and variables") goes back
at once too, with `self_check`. An image installed some other way that starts unconfirmed, with no
claimed update, runs the same trial without a job to report; a claimed update
the running image can't be matched to is never kept, and goes back. Setting a
board up ends the trial: it restarts into the previous version with the new
settings.

The way back is the boot loader's, for an update that isn't confirmed. After
going back by hand to firmware made before 1.2, Nivalo keeps showing the newer
firmware's functions until the next update.

Populate `firmwareSigningKeys` with ECDSA P-256 SubjectPublicKeyInfo PEM values
selected by exact `keyId`; an empty trust set rejects every OTA job. The SDK
carries the release public key of each environment in
`src/NivaloFirmwareTrust.cpp` (production `nivalo-prod-2026-11`, staging
`staging-d364850176bd64cd`), with a slot for the previous key during a rotation.
The build profile and the starter template trust the selected environment's
keys (Build profile), and so do the `Esp32Only` example's Hello and its
advanced sketch's staging and production builds (`nivaloBuildFirmwareTrust()`, environment chosen by
`NIVALO_ENVIRONMENT_STAGING` or `NIVALO_ENVIRONMENT_PRODUCTION` in
`platformio.ini`). Such a build with a key slot defined anywhere else
(`nivalo_config.h`, a build flag) fails to compile; a developer build without an
environment may define its own `NIVALO_FIRMWARE_*` keys, never with a `test-` key
ID. A bundled key without its PEM, with the other slot's key ID or with a
`test-` key ID fails the SDK's build. The public key is the SubjectPublicKeyInfo of
`Nivalo.<IoT|Staging>.Firmware.ArtifactSigning.CurrentPrivateKeyPkcs8Base64`,
derived in memory (as `nivalo-platform/infrastructure/nivalo-vm/Write-NivaloEnvFiles.ps1`
does for the console). Provision
only public keys on devices. For rotation, first deploy firmware that trusts
both the new current key and the immediately previous key (in
`src/NivaloFirmwareTrust.cpp`, the new key as current and the old one as
previous; sign that firmware with the still-trusted old key), begin signing
artifacts with the new key after that firmware is established, and remove the
previous key only after the fleet migration window closes. A new SDK release
alone changes no flashed board; a unit that missed the overlap needs USB
recovery. Private signing keys
belong in the signing service's guarded key store, never in this repository,
device configuration or test fixtures; release key IDs never start with
`test-`.

This is application-level downgrade protection. Physical flash access, NVS
erase and bootloader bypass are outside it; secure boot, flash encryption and
hardware rollback are later ESP-IDF work.

## Secondary MCU bridge

Bridge builds (`NIVALO_HAS_SECONDARY_MCU=1`) keep compiling and forward the
MCU's telemetry and events over NivaloLink and UART as v1.1 uplinks. They do not
advertise MCU execution or STM32 OTA in v1.1: the birth lists only `esp32`,
commands run only on registered ESP32 functions, and MCU definitions and
command status frames are not reported. STM32 SWD programming was removed from
the command path (it remains in history at `4e0368d`,
`src/NivaloDeviceOta.cpp`). The DAP fork now returns every transfer failure
instead of passing it off as success or hanging in its error handler (issue
#31, `third_party/adafruit-dap-nivalo/README.md`); an STM32 OTA handler that
comes back must act on those results and use `programPrepare()`,
`programFlash()` and `verifyFlash()`, which return them.

NivaloLink invalid SPI frames are aggregated into at most one
`esp32.nivalolink.frame_invalid` event per minute after the initial report.
After forwarding a command, the bridge waits for the secondary MCU's
`DATA_READY` signal before polling for response frames. Bridge builds send a
payload-bounded, identifier-free NivaloLink HELLO at link startup and every 30
seconds.

`NivaloPinMap` replaces fixed SWD and NivaloLink SPI constants. Defaults preserve
the original board wiring, while products can supply their own map before begin.
Bridge builds use the repository-local maintained Adafruit DAP fork under
`third_party/adafruit-dap-nivalo/`. It vendors official tag `1.8.3` with commit,
license, and per-file hash provenance, adds STM32 ID `0x421` and transfer error
reporting in maintained source, and uses explicit local dependency paths—never
a build-time patch.

## Virtual board

A sketch and this SDK compiled for Linux x86-64, so Nivalo Build can run the sketch as a **virtual device**
before anyone owns a board (nivalo-platform#487). The sketch, the starter API, the device's executor, journal,
catalog, uplinks and MQTT session are the real SDK. Only the board underneath is replaced, by `virtual/`:
an MIT implementation of the Arduino-ESP32 4.0.0 surface the SDK and common sketches use.

Build it with CMake (`virtual/NivaloVirtual.cmake`; the file's header lists the three dependencies). Each
library is the SDK for one recipe and environment, and a program is a sketch linked against one:

```cmake
include(virtual/NivaloVirtual.cmake)
nivalo_virtual_tools()   # nivalo-virtual-init, nivalo-virtual-gate
nivalo_virtual_library(sdk_esp32_staging CHIP esp32 ENVIRONMENT staging)
nivalo_virtual_program(light LIBRARY sdk_esp32_staging SOURCES src/main.cpp PRESET NIVALO_PRESET_FEATHERESP32)
```

The SDK compiles its environment, chip and board decisions into its own files, so a library serves one recipe:
- **A chip target:** `esp32`, `esp32s2`, `esp32s3`, `esp32c3` or `esp32c6`, with `NIVALO_PORTABLE_TARGET`.
- **A reference kit:** `BOARD NIVALO_BOARD_FEATHER_ESP32`, `NIVALO_BOARD_S3_DEVKITC_1_N8` or `NIVALO_BOARD_C3_DEVKITM_1`, for the lessons that build as their kit.

A preset is a define for the sketch's files only, as in the board recipe. The chip's SoC constants are ESP-IDF
6.1.1's, so a sketch's pin checks, and the SDK's refusal of a preset built for another chip, decide as they do for
the board, whatever order a sketch includes its headers in (the recipe defines `ESP_PLATFORM`, as the board's does).
C++ compiles as gnu++20, the board's dialect. `COMPILE_ONLY` builds a library without optimization,
for a recipe that is only compiled.

**What a virtual device has:**

| Part | On the virtual board |
| --- | --- |
| Start-up and time | `setup()`, then `loop()`. A `loop()` that returns at once is limited to 100 calls a second, which only a sketch busy-polling `millis()` notices. `millis()`/`micros()` count from the program's start and aren't cut to 32 bits: a run lasts at most an hour, so neither wraps, and a sketch's `unsigned long` (64-bit on the host) subtracts as on the board. `esp_timer_get_time()` is 64-bit microseconds. The host's clock is the time source: `configTime()` reports a synchronised clock at once and again every 15 minutes. |
| FreeRTOS, `esp_timer`, the task watchdog | Tasks, delays (`delay()` is a FreeRTOS delay, as on the board), queues, mutexes, semaphores and notifications on threads, with 1 kHz tick semantics. A task that deletes itself ends its thread. One deleted by another task never takes an item, a semaphore or a notification again: it ends at once in a delay or notification wait, within a second on a queue or semaphore, otherwise at its next such call. A deleted task's record is freed (a thread that isn't a FreeRTOS task gives its record back when it ends), and as on FreeRTOS a deleted task's handle must not be used again: calls on one are refused until a new task reuses its memory. Timers run in deadline order on one thread, and a periodic one at most every 50 us, as ESP-IDF's. A watchdog that panics restarts the board. |
| Pins and ADC | `pinMode`, `digitalWrite/Read`, `analogWrite` and `ledc*` keep a pin table of the GPIOs the chip has. Each pin keeps what the chip keeps: input and output enables, open drain, pulls, its output latch, and what drives it. As on the board, `digitalWrite` sets the latch of a pin `pinMode` has made a GPIO, which drives the pin only while it is an output (and is applied when it becomes one). As Arduino-ESP32 3 and later, it changes nothing on a pin without a `pinMode` yet, or one LEDC or the ADC has taken since (`ledcAttach`, `analogWrite`, an `analogRead` or `analogReadMilliVolts` that samples it; `ledcDetach` leaves it without one), and one serial line gives the core's words, `IO 4 is not set as GPIO. Execute pinMode(4, OUTPUT) first`, so a check finds a sketch that sets an output's level before its mode; `gpio_set_level` needs no mode. A `pinMode` on a pin LEDC holds gives its channel back first, so PWM can attach it again later. An input reads its pull until an input from outside sets its level (Inputs, below), and a pin whose input is disabled reads 0. `gpio_set_direction` changes the enables and keeps the pulls, `gpio_reset_pin` disables both with the pull-up on, and every change is one step, so two tasks configuring and writing a pin at once end as on the board. The kits' RGB LED (`LED_BUILTIN` on the S2, S3, C3 and C6 variants) shows as an output on its data GPIO, on while lit. `rgbLedWrite`, `rgbLedWriteOrdered` and the old `neopixelWrite` light it, or an LED on any pin that can be driven, while a colour isn't 0; the colour isn't shown. LEDC follows the pinned HAL and driver: a pin is attached to one channel, and a new channel takes the timer of an attached pin with the same frequency and resolution, or a free one; the clock is the chip's (the 40 MHz XTAL on the S2, S3, C3 and C6; on the ESP32, as its automatic choice, the 1 MHz REF_TICK, then 80 MHz APB, then RTC8M for low-speed channels) with the driver's divider range, so a frequency the board can't make is refused and the frequency returned is the board's; a channel drives only the pins routed to it now; `analogWrite`'s frequency and resolution apply to its outputs at once. ESP-IDF's `gpio_*` take physical GPIOs only and return ESP-IDF's errors. A call the board's HAL refuses has no effect, and one serial line says so, once per pin. `analogRead` gives mid-scale at the returned resolution (2048 at 12 bits; `analogReadResolution` takes 1 to 16; the ESP32's `analogSetWidth` sets sampling, not that) and `analogReadMilliVolts` 1650 mV, or the voltage an input gives the pin, on the chip's ADC pins (ADC1's and ADC2's, ESP-IDF 6.1.1's, `NIVALO_VIRTUAL_ADC_GPIO_MASK` in `soc/soc_caps.h`); others read 0. On the C6, GPIO24 to GPIO30 (its module's flash) are refused as GPIOs it doesn't have. Interrupts are recorded. In a check, and in a wired device run, the file's DHT22 answers on its pin (below). |
| I²C | `Wire`, and `Wire1` on a chip with two buses, as the core's `TwoWire`. On the C6, `Wire1` is its LP I²C and starts only on GPIO6 and GPIO7, as on the chip. Nothing answers on them: every address is unanswered, and one serial line says so per address. In a check, and in a wired device run, the file's sensors answer on `Wire` (below). As the core's lock does, a transaction holds its bus, from `beginTransmission()` or `requestFrom()` through the `endTransmission()` that stops or fails (or the `requestFrom()` after one that doesn't), so two tasks' transactions never interleave. Each task reads the bytes its own `requestFrom()` received: on the board the bus has one buffer, but another task's transaction takes the bus's time before it could touch it, and here a transaction takes none. |
| 1-Wire | `OneWire.h` is the virtual board's own: OneWire 2.3.8's class, which DallasTemperature uses unchanged, on a virtual bus instead of the GPIO registers, each call as long as the library's time slots. Nothing answers: a reset finds no device, and one serial line says so per pin. In a check, and in a wired device run, the file's DS18B20 answers on its pin (below). A board build uses the real OneWire. |
| Serial | Every `Serial` object writes to the board channel. Nothing arrives on them. |
| Wi-Fi and network | A connected station with a synthetic signal (−55 dBm). The SDK's broker connection is the only way out: a plain MQTT stream over the run's relay (`NIVALO_VIRTUAL_MQTT_SOCKET`), which holds the TLS session. It accepts only the identity's broker host and port, and a connect or a write waits at most the client's timeout, so a relay that stops reading closes the connection instead of stalling the device. `WiFiClient` and `HTTPClient` refuse at run time with one serial line. |
| Storage | `nvs_*` and `Preferences` in one file (`NIVALO_VIRTUAL_STATE_FILE`), or in memory. As on the board, where every set and erase is written to flash before it returns, every change is written to the file (whole, to a temporary file, then renamed) before it returns, and `nvs_commit()` has nothing left to do. A change whose write fails changes nothing, for any handle. There is one partition, `nvs`: a named one is refused. A read-only open of a namespace that was never created fails, `nvs_flash_erase()` erases the file too, and a file that can't be read fails every read instead of passing for an empty store. |
| Identity | `/in/identity.json` (`NIVALO_VIRTUAL_IDENTITY`): the device ID, broker host and port, and the client ID and username, both `device-<the ID's 32 hex digits>`. The password is a placeholder unless the file gives one (which must meet the claim's rules); the relay supplies the real one. The Wi-Fi network is a placeholder. The build's environment holds the broker to the platform's endpoint, as on a board. The virtual provisioning is ready at once and never opens a setup access point, a CLI or USB. Only the sandbox's first start, on a store that held nothing when the program started (a sketch may save its own settings before `Nivalo.begin()`), gives the device a fresh identity, and only at the program's first `begin()`; any other must find this device's complete history and keeps it, and anything else ends the run as state lost. The fresh store starts from the file's `seed`, the floors the platform allocated for the attempt (below). |
| The store seed | `"seed": {"bootBase": B, "catalogBase": C, "floor": {"sequence": F, "operationId": "…", "class": "command"}}` in the identity (`virtual/sdk/NivaloVirtualSeed.h`). B is at most 4294966271 and C at most 2147482623, so each attempt's range of 1024 fits. F is at least 1, the operation ID's last 8 hex digits are F, and the class is `command` or `ota`. `floor` may be null, and a missing or null `seed` means all zeros, a store as fresh as a new board's. Any other member or value refuses the identity. On the sandbox's first start the store begins with the boot counter at B, so the attempt's boot epochs are B + 1, B + 2, … (the SDK advances it once per start). Its journal is at F, with operation F recorded as done, `indeterminate`/`execution_unknown`, under a zero fingerprint. So an operation below F is `replay_suppressed`, F itself `id_conflict` (whatever it carries), and the first one above F runs. With C above 0 the catalog record is at revision C, so the sketch's first catalog is C + 1. Without one, as on a new board, the first is 1. The boot counter is written last, so a first start that dies midway leaves a store the next start won't admit. A restart keeps the store as it is, claims included, and never seeds again. The kept store must still fit the attempt: a boot counter from B to B + 1023, a journal of at least F, and a catalog record from C to C + 1023 (or none, only when C is 0). Otherwise the run ends as state lost, because the device would publish outside its ranges. The identity file is read strictly: a repeated member or a NUL inside a string refuses it. |
| Firmware updates | None. The build has no product ID, so the SDK refuses every update before any download, and there is no flash, partition or layout. The birth names no chip target or layout. Its hardware is "Nivalo virtual ESP32" (or S2, S3, C3), and its version label is `virtual`. |
| Restarts | `ESP.restart()`, `esp_restart()`, a watchdog or a crash ends the program. `nivalo-virtual-init` starts it again with the store as it was, and the inputs as they were (below), and tells the program it isn't the first start. The program reports a restart it asked for itself; init reports a crash or another exit on the board channel, before the next start. After 5 restarts within 60 s init gives up and says so there. A stop (SIGTERM or SIGINT to init) ends the program, and a start is released only after init's last look for one, so nothing starts after a stop. |

**Not available**, as a compile error at the `#include`: `WiFiUdp.h`, `WebServer.h`, `DNSServer.h`, `esp_now.h`, `BLEDevice.h`, `Update.h` and `Adafruit_NeoPixel.h`, wherever the include stands (also after the SDK's own headers, which use some of them internally). Each says the board build still uses it. `SPI.h` is refused the same way in the sketch's own files, and `SPI` isn't declared through the SDK's headers. A library's header may include it (Adafruit BusIO's does, for sensors it also drives over I²C): then `SPI` exists, nothing is on its bus, every read gives 0, and one serial line says so. The GPIO register macros (`portOutputRegister` and the rest) give a register that drives no pin, said once on serial. Anything else the virtual board doesn't define fails to compile where it's used. The core's log macros are empty, as at the board's `CORE_DEBUG_LEVEL` 0.

**The board channel** (`NIVALO_VIRTUAL_BOARD_SOCKET`, or stdout and stderr as text when unset) carries framed
records: serial bytes, pin states, pin snapshots, restarts, dropped-serial counts, check results and the answers to
inputs, which the reader sends on the same connection (Inputs, below). `virtual/core/include/NivaloVirtualBoard.h`
defines them. Writes never block the sketch:
- **Serial** can be dropped when the reader falls behind, and is cut at 8 MiB per run, across restarts, with one
  notice, which stays pending until a reader has taken it.
- **A pin's latest state** is never dropped. Pin records go out at most every 20 ms, one per slot (a snapshot when
  several pins changed), so at most 50 a second. A snapshot of every pin follows each reconnect and each drop, and a
  reader that goes away is noticed even while the board is idle. The channel opens before `setup()`, so every start
  shows its pins (and any pending notice) even if the sketch stays quiet; without a reader it tries again every
  200 ms, whatever the sketch does meanwhile.

**Starting a run.** `nivalo-virtual-gate -- <program> [arguments]` is a sandbox's first process (a program named without a slash is the working folder's, never one `PATH` finds); on Nivalo Build,
`/opt/nivalo/virtual/nivalo-virtual-gate -- /opt/nivalo/virtual/nivalo-virtual-init /run/program/program`. It gives
each unset path its sandbox location (`/run/nivalo/board.sock`, `/run/nivalo/mqtt.sock`, `/state/nvs.bin`,
`/in/identity.json`) and checks them. Then, before anything else runs, it asks the run supervisor over the board
channel for a go-ahead (`G`, answered by `A` with a whole-run limit in seconds, or by `X`). Without one within 30 s,
or when a check fails (said on the board channel), it starts nothing. With one it disarms its 30 s, writes the
receipt `K` (the program starts now; the supervisor counts an end as the program's own only after it) and runs the
program under `/usr/bin/timeout --signal=KILL <limit>`, the run's hard backstop. A `K` it can't write starts nothing. `nivalo-virtual-init` needs
`NIVALO_VIRTUAL_STATE_FILE`.

The SDK itself changes only under `NIVALO_VIRTUAL_BOARD`, and board builds are unaffected:
- the reporter's word to check mode about each reading it takes (`NivaloServiceWake.h`);
- the service task's idle wait, which blocks until there's work instead of ticking at 1 kHz, and the wake-ups that end
  it (`NivaloServiceWake.h`: an outbox record, a handler's result, a log line);
- the bridge's `SPI.h` include (declared for the bridge's own file only), and the setup access point's
  `WebServer.h` and `DNSServer.h`;
- a fixed-layout status pixel;
- no chip target in the birth;
- protocol v1.1: no `x` in the birth and no poll, unless a local run against a platform that answers polls
  builds it with `-DNIVALO_VIRTUAL_V12=1` (Nivalo Build's relay refuses `x/up`).

A Hello built from this branch and from `main` in the same path differs only in the 65 bytes of the embedded ELF
hash, which moved line numbers change.

### Checks

A `checks.txt` says what a sketch should do, and the virtual board's **check mode** runs the sketch against it and
answers one result per line. `checks/grammar.md` is the language, with the results and refusals, and
`checks/examples.json` holds files with what each means:

```text
checks 1
sensor room bme280 at 0x76
start room.temperature 25 C
within 2s pin 4 is low
set room.temperature 27 C
for 59s pin 4 stays low
within 61s pin 4 is high
within 61s fan is true
set room.temperature 26 C
within 61s pin 4 is low
```

A sketch that leaves the fan off answers `{"line":7,"state":"failed","atMs":61110,"seen":"pin 4 was still low after 61 s"}`,
and line 10 is `notChecked`, "line 7 failed".

- **Starting one.** `NIVALO_VIRTUAL_CHECKS` names the file, which comes in as the identity does (Nivalo Build:
  `/in/checks.txt`). The whole file is checked before the sketch starts: one that can't run is a single answer with
  its line and column. Results are `C` records on the board channel (`check <JSON>` lines on stderr without one),
  each at most 2,048 bytes (`seen` keeps 256 characters, `checks/grammar.md`),
  ending with `{"done":true,"atMs":…}`; the program ends once they have left, within the run's 120 seconds (else with
  status 3), and `nivalo-virtual-init` ends with it: a check is never started again. The device has the check's own identity and an empty store, every time.
- **One thread, the check's clock.** `setup()`, `loop()`, the SDK's task and esp_timer's callbacks (the sketch's
  own timers' too) take turns, and the clock jumps to what is due next: `delay(300000)` ends at once, 300 s later,
  a timer's callback runs at its time, and a `loop()` that polls without waiting gets 10 ms a round. `millis()`,
  `micros()`, `esp_timer_get_time()`, the time of day (from 2026-01-01 00:00 UTC) and the sensors'
  conversion times follow it, so the same file and sketch give the same answer every time. `std::chrono` doesn't:
  checks move Arduino's clock and `time()`, not the C++ library's. At each moment the file goes first, then the
  sketch, and a sketch that waits by reading the clock (also with `yield()` or `delay(0)` in its loop) gets there,
  stopped wherever the file has something due: after a thousand reads at one moment each read takes 1 ms.
- **No network.** Nivalo is answered inside the program: the device is connected a second after `Nivalo.begin()`,
  its values, states and events go to the checker (a reading as the sketch makes it, though the SDK sends it in a
  batch), and `call` runs a function through the SDK's dispatcher, with its checks. The program can't open a socket: a try ends the check, and a host that can't forbid them runs none.
- **Inputs:** pins with the sketch's pulls, analog pins in millivolts, and the file's sensors, read by their unchanged
  libraries. Each answers as its datasheet says, at the level its library speaks; a conversion samples the inputs at
  its start and takes its time on the check's clock, so a value that changes meanwhile counts from the next one:
  - BME280 and BMP280: registers, forced and normal mode, the filter.
  - INA219, on a 0.1 ohm shunt: registers, high byte first and signed; calibration, gain and bus range, the
    conversion-ready and overflow bits; 532 us per 12-bit conversion, up to 68 ms averaged, the shunt's and then the
    bus's.
  - Si7021 and SHT31: commands and their CRCs (the Si7021's words ending in binary 10 for humidity, 00 for
    temperature); until the datasheet's longest conversion time has passed, a read isn't acknowledged, or is held for
    the clock-stretching commands.
  - BH1750: its instructions; the typical 120 ms per measurement at high resolution, 16 ms at low, as the library's
    `measurementReady()` waits (a slower part isn't simulated).
  - DS18B20, alone on its pin and externally powered: the 1-Wire bus above, with reset, search, match and skip, a
    conversion of 94 to 750 ms by resolution, the scratchpad with its CRC (85 C until the first conversion) and the
    EEPROM. DallasTemperature reads -55 C itself as disconnected (-127).
  - DHT22: the board's start signal answered with the 40 bits as levels, each `digitalRead()` taking 1 us of them,
    so DHT sensor library's pulse counting decodes them without the host's clock; the answer's time passes on the
    check's clock at its end. As on the AM2302, each answer carries the measurement made at the answer before.

  A pin the file drives is never the sketch's output.
- **Said by name, never guessed:** the sketch's own tasks or interrupts, SPI, `Wire1`, an address or a pin no
  sensor answers on, an analog read of a sensor's pin, what a sensor's model leaves out (the Si7021's and SHT31's heaters, their commands it doesn't
  know, the BH1750's measurement time, the INA219's ADC below 12 bits, a DS18B20 alarm search), the GPIO registers
  and a restart end the check as `notChecked`; 120 real seconds, a million rounds of
  `loop()` or a million timer callbacks end it as `notFinished`. Wiring, power and timing need a real board.

### Inputs

While a device runs, the reader of its board channel (the editor, through Nivalo Build) can change what its sensors
and pins read, with the checks' own `set` and `release` lines:

```text
set room.temperature 27 C
set pin 5 low
set analog 3 1650 mV
release pin 5
```

- **Wiring.** `NIVALO_VIRTUAL_WIRING` names a checks file (Nivalo Build: `/in/checks.txt`). Its sensor and start
  lines wire the run before `setup()`; its other lines don't run. The sensors answer as in a check, from their start
  values, on the board's own clock: the I²C ones on `Wire`, a DS18B20 or a DHT22 on its pin. A file that can't be
  read, that the language's reader refuses, or whose sensor or start lines the chip refuses (as a check's: a GPIO it
  doesn't have, an input-only one for a sensor, one without an ADC for a voltage) wires nothing: one serial line names
  the line and says why, and the board starts as without it. Without a file, pins and analog pins still take inputs.
  `NIVALO_VIRTUAL_CHECKS` wins over it.
- **On the board channel.** The reader sends `I` records, a number and one line each, and the board answers each with
  an `O`, applied or refused with why, ahead of everything else it has waiting (`NivaloVirtualBoard.h` has the records
  and every refusal's words). A number above the last input's is read as a check reads its line, after the wiring's
  sensor lines, and then on the chip: a line that isn't set or release, a GPIO the chip doesn't have, a voltage on one
  without an ADC, or a level or a voltage on the sketch's own output is refused. Applied or refused, it is the last
  input from then on. The last number again gets the same answer and changes nothing, so an answer that was lost can
  be asked for again; a lower number is refused as out of order. A record shorter than 5 bytes, or numbered 0, gets
  no answer.
- **What an input does.** It holds until another input changes it, and the sketch sees it at its next read. A pin's
  level wins over its pull until `release`, which any pin takes. An analog pin reads the voltage. A sensor's field
  changes from that moment, so a conversion that had started keeps what it sampled. What the board shows of a pin
  stays what the sketch does with it.
- **Restarts.** The last input's number and answer, and the latest value of every input, stay in the run's memory,
  which `nivalo-virtual-init` keeps across starts, and are applied again before the next `setup()`. A new run starts
  from the wiring.
- **Tasks.** Sensors may be read from several tasks while inputs change them: every entry into the sensor models takes
  one lock, and each I²C transaction holds its bus (above).
- **Not in a check.** In check mode every input is refused, "a check takes no inputs", and a check's results stay as
  without them.

`tests/host/virtual_inputs_sketch.cpp` runs a fan on GPIO 4 above 26 C, wired by `tests/host/inputs_wiring.txt` with
the room at 24 C. Input 1, `set room.temperature 30 C`, gives this on the board channel:

```text
+0 ms    O 1 applied
+151 ms  P GPIO 4, output, high
+151 ms  serial: room 30.00 C
```

The BME280's conversion that was running when the input came still had 24 C, and the next one takes 113 ms at the
library's oversampling.

## Host tests

The protocol units are Arduino-free and compiled unchanged for the host. The
tests replay `nivalo-protocol`'s `fixtures/v1.1` against them:

- `nivalo_v11_wire_tests`: every message in `messages.json` through the strict
  scanner and the downlink receiver, and the schema fixtures of every payload
  the device receives;
- `nivalo_v11_execution_tests`: `vectors/command-execution.json` (journal,
  deadline, clock validity, fingerprints, OTA install and boot reconciliation,
  power loss) through the real parser and executor;
- `nivalo_v11_ota_tests`: `vectors/ota.json` (canonical bytes, signatures and
  mutations, prechecks), the image descriptor and the record encodings, and the
  build environment's download origin (a release build refuses a download on
  another environment or port; a developer build has none; a job URL with its
  scheme, or its host, in capitals is answered `invalid_command` when received,
  before any precheck);
- `nivalo_ota_download_tests`: an update's download alone (`NivaloOtaDownload.h`):
  a failed first try followed by a good one, a wrong image or an HTTP 4xx never
  tried again, the tries stopping at the deadline (also in a wait), four tries
  at most with their waits, one result for every download, the connection
  ending only once the acceptance has reached the broker or after 10 s, and a
  try's transfer (`NivaloImageTransfer`) on a fake stream and slot: a write into
  the slot that fails is one opening of the slot and one result, a stream that
  closes, ends short or stalls is tried again; with the sleep (`NivaloSleep`): no
  sleep while an update downloads, a minute from its end, a sleep poll that ends
  with the download's connection; and before the restart after an update, every
  reading the sketch was told is kept (`NivaloClosing.h`, on the flash model);
- `nivalo_connection_station_tests`: no MQTT connect while the station has no
  address (also joined at 0.0.0.0), at a start without one or after it went,
  the back-off unchanged meanwhile, and, once it is back, a try within a second
  with the back-off started over; a start with an address tries at once, one
  after an outage within a second, not at once;
- `nivalo_outage_retry_tests`: the saved Wi-Fi's tries in an outage
  (`NivaloOutageRetry.h`): every 30 s with nobody on the setup Wi-Fi, the
  growing waits while somebody is, somebody coming or leaving in between, the
  waits after a connection and after a second outage, and an association
  without an address yet: no try ends or starts for 60 s after it, no longer;
- `nivalo_v11_catalog_tests`: a port of the reference merge proven against
  `vectors/capability-merge.json`, then fed the firmware's own refresh packets
  across releases (unchanged, changed, removed, renamed, and 20 names replaced
  by 20 others, twice);
- `nivalo_v11_uplink_tests` and `nivalo_v11_uplink_reference_model`: every
  uplink the builders produce is replayed through the protocol's reference
  model (`tests/protocol_v1_1.py`) by `tests/validate_v11_uplinks.py`;
- `nivalo_v11_store_tests`: the real `NivaloDeviceStore` on a map-backed
  stand-in for the native NVS API (`tests/host/fakes`) with injectable lookup
  and read errors: what a credential change may do to the journal and the boot
  counter, and unreadable floor, journal, pending and catalog records. Also the
  virtual board's store seed ("Virtual board"): its contract, a second run
  seeded after a nonzero sequence (boot counter written last, deliveries below,
  at and above the floor), catalog bases of zero and above, a failed catalog
  write leaving a store no start admits, and a kept store that lost or rolled
  back one of its floors. And the way back to 2.0.0: its catalog record code
  (`v200_catalog.h`, generated from 2.0.0's source) reads what this version
  stores with 20 removed names, also after a cut between the record and the
  names beside it, and a record 2.0.0 stored reads as it is, without a write;
- `nivalo_provisioning_store_tests`: the provisioning store (credential
  records, USB stage recovery and USB provisioning, slot selection, boot
  decision, commit, setup code) against a copy of the previous version
  (`main` at 15a7fbd, `tests/host/main_15a7fbd_provisioning.h`), both with the
  real ArduinoJson and `NivaloDeviceStore` on a model of Arduino-ESP32
  Preferences over the same stand-in, for every boot state (fresh, interrupted
  claim, rotations, lost, damaged, invalid or unreadable selectors, slots,
  stages and pending claims, protocol state missing, of another identity or
  unreadable, write failures): the same NVS calls in the same order, the same
  results, logged errors and bytes. Where the selector doesn't read as `A` or
  `B`, no slot is used: the start is the previous version's on the same board
  without its slots, with no more NVS errors, the reason reported, and the boot
  writing what the previous version writes there, the saved slots and selector
  left as they were; a commit with a selector that can't be read writes nothing;
  also console URLs reduced to their host and
  MQTT hosts that are URLs refused; and, on the device's versioned pending key,
  that a pending claim made for another claim service (another environment,
  another port) or recorded without one (older firmware's `pending` key) is
  discarded at boot, in memory and in NVS, while one made for this image's
  service is continued and a committed one is still finished, that a new
  attempt is never written where older firmware reads, that claim origins
  compare scheme and host in any letter case, that a claim URL written in
  capitals, once normalized, passes every check the claim exchange makes, and
  that a claim URL whose copy can't be allocated stops the start before NVS
  (the restart resumes the pending claim, which boot recovery on an empty URL
  would discard); and that USB provisioning reports writing the stored
  credentials whenever it reached the commit, also when the selector write or
  a later step failed and the credentials in RAM stayed the old ones, and not
  when only the stage write failed;
- `nivalo_console_cli_tests`: the console and CLI responses on one shared,
  backpressured port (128 and 256 bytes of room): every console write is one
  whole line of at most 128 bytes, no console byte precedes a response on its
  line, nothing of the console's reaches the port once a CLI request starts
  (on `Serial` or another output), and the responses are whole frames on
  lines of their own; a port that takes less than it offered gets nothing
  more after its first short write, so at most the next response is affected;
  random interleavings of all of it;
- `nivalo_cli_reply_tests`: CLI responses on a model of USB Serial/JTAG that
  loses bytes while the host is not reading. Writes are cut short, queued
  bytes are overwritten, and a `flush()` drops a tail the write had reported
  written. Losses fall after every byte and at random, with the console on the
  same port. Every response that reaches the host whole is a line of its own
  that the CLI verifies, and every line it verifies is a response exactly as
  sent. With nothing lost, the bytes are each response's frame. The check is
  CRC-16/CCITT-FALSE. Every piece lost from the middle of a response that
  leaves its members with a wrong value fails the check, and a damaged line
  that passes it by chance fails a model of the CLI's field checks. Every response type
  at its longest is one frame within 256 bytes, built by the members the
  board sends, so a new member that doesn't fit fails the test;
- `nivalo_v11_claim_tests`: claim exchange responses through
  `NivaloClaimResponse` (validation and credential extraction, with the
  response buffer wiped before any value is read);
- `nivalo_build_config_tests`: the build profile accepts at compile time
  exactly the text and product IDs the device accepts at runtime (every string
  of up to three bytes, four-byte strings over the UTF-8 boundaries);
- `nivalo_build_config_accepts_*` and `nivalo_build_config_rejects_*`
  (`build_config_probe.cpp`, compiled as C++11): valid profiles resolve their
  environment, trust (and which keys a release profile's `NivaloDevice`
  accepts, answered with the SDK's own entries), claim services (a release
  profile's own only, in any letter case; any HTTPS service in a developer
  build, which may also bring its own keys), identity, board, status pixel and
  the profile flag a sketch sees (a kit preset's alias on its chip target, none
  without a preset);
  each invalid or conflicting input (both environments, another environment's
  origin or claim URL, a release build's own keys, resolved values set from
  outside the SDK, a malformed or half product identity, bad text, two boards, a
  board on another chip, a preset on another chip, two presets, another kit's
  preset in a kit build) fails to compile with its own message as an error
  (`compile_must_fail.cmake`);
- `nivalo_preset_pins_*_tests`: the pin choices of the lessons before
  nivalo-examples #37, compiled for a chip target with each kit's preset, give
  that kit's pins, and a chip target without a preset defines no profile flag
  (Board presets);
- `nivalo_firmware_trust_tests`: every key in `src/NivaloFirmwareTrust.cpp`,
  current and previous, is an ECDSA P-256 public key the device's Mbed TLS
  parses, with a unique key ID;
- `nivalo_claim_key_tests`: the claim's key (`src/NivaloClaimKey.cpp`), checked
  by Python's `cryptography`: each key is P-256, its private key is its public
  key's, its signature of a claim text verifies with ECDSA and SHA-256 as the
  platform checks it, and two keys differ;
- the readings log ("Readings kept while offline"), on a model of NOR flash
  that cuts the power at any write or erase (`tests/host/flash_model.h`):
  `nivalo_v12_stored_tests` runs the protocol's device vectors for stored
  readings; `nivalo_v12_stored_cuts_tests` runs a day of outages that fills
  the ring twice with a gap open, once with the power cut at every one of its
  writes and erases, again with a second cut at every write and erase of the
  repair after it, and with the sketch formatting the partition at many points,
  loses every third receipt, and compares what a model of the server got with
  what was measured, every reading accounted for;
  `nivalo_v12_stored_log_tests` checks the log's rules one by one (whose the
  partition is, torn first headers, a sketch's data inside a sector, restarts
  in one sector, damaged records in closed sectors and in the head, the clock
  record's room and its retry, a new run's first reading, short wakes with the
  log full, a start-over cut at every step and again in its repair, one
  whose writes or reads fail, torn swap intents, a take cut short, reads and
  allocations that fail, the run number behind a receipt, the send schedule);
  `nivalo_kept_clock_tests` runs one board through several starts with the clock
  kept through its sleep (`NivaloKeptClock.h`): starts without network time
  between two with it, the bound adding up past 5 minutes and back to 0 with
  network time, a slow clock's bound, no kept clock after a start that isn't the
  wake from a deep sleep, another firmware, a damaged record or a sleep of the
  sketch's own, a reading or gap dated ahead waiting for the clock, network time
  in a start (also during the drain before its sleep) dating its readings, and a
  reading an hour ahead or in 2100 holding nothing up;
- the virtual board ("Virtual board", Linux only): `nivalo_virtual_hello` builds the SDK and Hello for the
  ESP32-C3 chip target (production); `nivalo_virtual_preset_mismatch` and `nivalo_virtual_preset_header_first`
  check that a preset of another chip fails with the SDK's own message, whatever the include order;
  `nivalo_virtual_spi_after_sdk` and `nivalo_virtual_spi_hidden` that `SPI.h` stays refused after the SDK's headers
  and `SPI` isn't declared through them; `nivalo_virtual_storage` that the store keeps exactly the writes that
  succeeded (a failed one never becomes durable through another handle), decides freshness at start, refuses other
  partitions and erases its file on `nvs_flash_erase()`; `nivalo_virtual_provisioning_lost_boot` and `_both` that
  a second `begin()` on a store that lost its boot counter, or that and its journal, ends as state lost instead of
  re-seeding it; `nivalo_virtual_seed_runs` that an identity whose seed only a lenient reader takes (a NUL in a
  string, a repeated member) is refused and writes nothing, a sandbox's first start enrols from the identity's seed,
  a restart keeps the store (the boot counter the device advanced and a claim made before it included), and a
  restart that finds its catalog record or its whole store lost ends as state lost.
  `nivalo_virtual_inputs` drives a wired program's board channel under `nivalo-virtual-init` (`verify_inputs.py`):
  the numbering, every refusal's words, the pin rules, a record that arrives in pieces, and a restart that applies the
  kept inputs again and never the last one twice; `nivalo_virtual_inputs_tasks` reads two BME280s, a DS18B20 and a
  DHT22 from four tasks while inputs change them, and every reading must be one of the values set.
  `nivalo_checks_examples` reads every file of `checks/examples.json` as it says, and each `nivalo_checks_<run>`
  (`tests/host/checks_runs.json`) runs a sketch against a checks file twice and expects exactly its results both
  times: the fan example and the Temperature lesson, each also broken on purpose (threshold, pin, never read), the
  BME280 and BMP280 through the Adafruit libraries, a `call`, a socket, a missing sensor, the sketch's own timers,
  and the round and callback limits.
  With `NIVALO_VIRTUAL_MATRIX` (off by default, so CI stays under its 5 minutes) every other recipe is compiled:
  Hello on the other chip targets, each with its kit's preset, and the Feather kit's legacy project. The lessons are
  nivalo-platform's, whose packaging check builds every template on every recipe;
- `nivalo_handoff_tests`: the starter API's functions on the real executor,
  prepared arguments, invocation, handoff, handler adapter and sampled clock,
  against a fake platform with a durable journal, a settable clock under one
  lock, a handler timer on a clock the test moves and a GPIO that counts its
  writes. They check:
  - the sketch's pass takes the final clock reading under the lock and then
    calls the handler, after a sample that arrived after the offer shortened
    the deadline;
  - an expired deadline (UTC or monotonic) or an untrusted clock never calls
    the handler;
  - a duplicate while offered, held or done, a replay, a reset after the
    handler ran or while offered, and stale, repeated, early or speculative
    completions each apply the effect at most once, with each message on its
    own invocation;
  - the service keeps its MQTT and USB work going while an offer waits longer
    than the keepalive, and the sketch can take the offer while the service is
    inside that work;
  - an offer is withdrawn only once its deadline has passed. A take that lands
    between the service's check and its withdrawal wins, and its result stands.
    On two threads: a forced pickup and a forced withdrawal, a take racing a
    withdrawal at the deadline (2,000 rounds, exactly one wins each time), and
    3,000 free-running commands that each get exactly one result and run
    exactly when they succeed;
  - the handler timer restarts the board at 30 s while the service is blocked
    in a 45 s pass; `pending()` stops it; each invocation is timed from its own
    take, and a late callback of an earlier start does nothing;
  - a sample made while the check reads the time waits for the lock, so it's
    stamped after that reading, never left out of it; samples are judged in
    arrival order, so a step back after a sample near the deadline keeps the
    clock untrusted until UTC reaches that sample again; a sample that puts UTC
    past `expiresAt` expires the command at once; a 1 ms backward step can't
    revive a command whose deadline a millisecond reading would have
    stretched; and an early completion arriving between the service's step and
    its drain stays queued and applies;
  - an identity change withdraws an offer (never taken, `handler_failed`) and
    waits while a handler runs;
  - OTA phases: the download waits for the sketch's STARTING callback while the
    sketch stalls; a job that can no longer be activated meanwhile is never
    downloaded, and its phases still arrive in order; FAILED isn't waited for,
    and a command offered after it runs after it; RESTARTING is waited for
    only 2 s, feeding only the watchdog; an update is taken only with room for
    both its phases; `Nivalo.loop()` inside a callback does nothing and is
    reported once; a callback that doesn't return is bounded like a handler;
  - a command isn't consumed while there is no room for its ACKs (a repeat is
    still answered), and the last free ACK slot is kept for the active
    command's result; after shutdown a command is refused until a full start;
    a device that failed to start and was destroyed is never reached by a
    later sample, and an old owner's removal keeps a newer one's observer;
  - a registration whose string copy can't be allocated is refused;
  - arguments of the wrong type, missing, out of range or with a wrong key
    case never reach the output;
  - reply messages are kept or left out by the protocol's text rule;
- `nivalo_service_tests`: when the starter API's service starts its device (not
  before provisioning is ready, never twice, temporary failures again after
  30 s across the `millis()` wrap, permanent ones only with other credentials,
  never after a Wi-Fi outage alone). It restarts the board when another
  identity replaces the running one, ready or not, and whenever USB
  provisioning wrote the stored credentials, before or after a start. Every
  MQTT credential and the port are part of that identity and a Wi-Fi change is
  not, and the service's copy holds no Wi-Fi credentials, proof key or claim
  receipt. The bounded mailbox refuses
  when full without overwriting, gives each record whole, once and in order
  across the counter wrap, `discard()` drops only what was posted before it,
  and between two threads 200,000 records arrive whole and in order.
- `nivalo_dap_transfer_tests`: the maintained DAP fork's STM32 driver against
  a fake debugger and a model of an STM32F4's debug port, memory access port,
  SRAM, system reset and flash controller that can fail any word transfer.
  Block reads return exactly the target's bytes, a final partial word
  included, without writing past the buffer or using an unaligned word
  access; a faulted, short or mismatched reply, a failed register access or
  an unaligned block fails the call while the error handler returns; a block
  write of a partial word is refused and writes nothing; a blank or zero flash
  size or an unknown device fails `select()`, and nothing is erased (mass
  erase included) or programmed without a successful one; programming writes
  an odd-length image whole, at an address or at the offset `program_start()`
  returns, refuses an unaligned or out-of-flash write with the controller
  still locked, and reports a failed control register, word or lock write;
  verification and the checked CRC fail when a read fails; a flash that stays
  busy times out after 40 s of sleeping polls; `deselect()` starts the new
  image from its reset (also after a failed transfer, a write data error or
  a failed `select()`), never resumes the core where it stopped when a status
  read or the vector catch write fails or the reset request fails or is
  ignored, keeps it halted and reports it when the reset isn't confirmed,
  leaves a target alone once a later connect or `select()` (by another
  programmer or the same one, also from inside its error handler) supersedes
  it, and says so, and ends the selection, as any later connect or `select()`
  on the shared port does; and after a failed write (a write data error too),
  both reconnecting (with the reset) and retrying without a reset program and
  verify the known-good image. Built with AddressSanitizer where the compiler has it; MSVC skips it.

The execution tests also cover asynchronous completion tokens, correctly
rounded argument numbers, the order of arming, the final clock reading and the
handler call, pending-record cleanup after a failed or interrupted terminal
write, and boot reconciliation while the pending record or the floor cannot be
read.

`nivalo_v11_session_tests` cover the safe-actuator state:
- when a session counts as established and confirmed: only on its own CONNACK
  and later complete packets, never on partial reads, never again after a
  known loss, through reconnects, silence, probing and an unknown clock;
- the inbound MQTT framing;
- the publish-age and re-arm filters: commands queued through an outage, or
  arriving before the subscriptions were granted or within the re-arm delay
  (counted again after a gap, never restored by a probe change), are refused;
  SUBACKs with a refusal or a reserved return code (anything but 0x00-0x02)
  never count;
- the delivery's `sentAt` read from the envelope;
- the session check: the protocol's `session-stamp.json` check vectors, a
  command stamped for the previous connection refused in the new one, an
  unstamped command refused, a malformed stamp leaving the downlink
  unidentified, and the old filters unchanged by a stamp;
- that a handler's context and ACK message belong only to its own invocation
  and its final result (never a `replay_suppressed` or `id_conflict` answer,
  never changed after completion).

The execution tests also check the OTA hook's phases on every install, failure
and early-refusal path.

The presence, command-dispatch and ingest-metering vectors describe the server
and are not replayed here.

```sh
cmake -S tests/host -B build/host -DCMAKE_BUILD_TYPE=Release -DNIVALO_PROTOCOL_DIR=../nivalo-protocol
cmake --build build/host --parallel
ctest --test-dir build/host --output-on-failure
```

ArduinoJson 6.21.6's single header is vendored under
`tests/host/third_party/arduinojson`, and CMake checks its pinned SHA-256
before anything compiles it, after any edit too. CMake downloads Mbed TLS 4.1.1
with TF-PSA-Crypto 1.1.1 (the versions Arduino-ESP32 4.0.0 carries) by pinned SHA-256, and for the check tests
Adafruit BusIO 1.17.4, Adafruit Unified Sensor 1.1.15, the BME280 library 2.3.0 and the BMP280 library 3.0.0,
the same way. The reference-model
test needs Python with `jsonschema==4.25.1` and `rfc3339-validator==0.1.4`, and the claim key test
`cryptography`, an independent implementation that checks the SDK's keys and signatures.

CI is one Linux job for pull requests and pushes to `main`: the host CTest
suite against the pinned protocol commit (`.github/nivalo-protocol-ref`, which
the registry release tests against too), the claim and
DAP provenance checks, the Python tooling tests, Arduino Lint (specification),
and cached PlatformIO builds of the advanced sketch's ESP32-S3 staging build
(`esp32-s3-devkitc-1-staging`) and of the chip
targets from one render of the starter template
(`scripts/render_template.py`, this checkout as the SDK), each inspected with
`scripts/inspect_firmware_image.py` and its partition table and OTA selector
compared byte for byte with its chip pack's (and the C6's boot loader too), and
the S2's image must link the
core's PSRAM start while the ESP32's and S3's must not. When the packs' inputs differ from
the base (a pull request's base, or the previous head of a push to `main`; the
same path filter for both), it also verifies every board pack, composes the
template's images into them, and runs the template's own checks: the
kit renders, the product-bound Feather composed for staging and production and
refused for the other environment, the advanced sketch's
`featheresp32-production` (inspected with its product identity) refused by
the Feather's r2 pack and the ESP32 chip pack, the S3 and C3 kits' production
images composed and refused for staging, the 4 MB kits' r1 packs refusing
their production images (too large for the 1,280 KiB slots), and each chip
target's product-bound production image composed into its chip pack and
refused for staging, the C3 and C6 packs each refusing the other's image
(`docs/board-packs.md`, "Validation").
CI caches PlatformIO's folder (the platform and the packages the builds use, keyed by
the `platformio.ini` files), PlatformIO's build cache, and the host tests' ccache, so
unchanged objects are not compiled again: one entry for the builds every run makes, one
for the pack checks and one for the host tests, keyed by the sources they compile. Only
runs on `main` save an entry, right after its builds, and an objects or ccache entry
keeps only what that run read or wrote. So every branch starts from main's newest
objects, and the cache stays within GitHub's 10 GB. The host tests run beside the board
builds, once the caches are restored and at a lower priority, with their tests side by
side; the board builds, and the pack checks' builds, run three at a time, each in a
project folder of its own (`.github/ci/`).
The bridge example
(`examples/Esp32Stm32Bridge`) doesn't build with this core, and CI doesn't build it. Every other example environment
(the staging and NodeMCU builds), the Arduino-sketch build and the clean-cache
registry archive builds,
including the archived starter template built from GitHub at its stamped release
commit, run in the `Registry release` workflow (see `docs/registry-release.md`).

Repository builds pin PlatformIO 6.2.0, the pioarduino platform 61.04.00 by its
release's URL, and every external Arduino dependency to an exact version; the
framework-provided `SD` library remains local to the pinned platform. Checked by
SHA-256: Mbed TLS for the host tests, the vendored ArduinoJson, Arduino Lint and
the toolchain archives (the platform's toolchain packages name each archive's
SHA-256, and the installer checks it). Pinned by URL or version only: the
platform archive, the core and its prebuilt libraries, the toolchain packages
themselves, PlatformIO and the CI's Python tools. The Python environment the
platform installs for its build scripts takes PyPI packages by version range. The examples repository owns its cross-repository
builds against one immutable ESP32 commit, avoiding a circular CI dependency.

## Registry metadata

`library.json` (PlatformIO) and `library.properties` (Arduino Library Manager)
describe release 2.0.1 and its dependencies; the boot banner's
`NIVALO_LIBRARY_VERSION` (`src/NivaloConsole.h`) must match them. They are ready
for a later reviewed publication workflow; this repository change does not
publish externally, and until then a release is taken from GitHub at its commit
(PlatformIO Dependency). See
`docs/registry-release.md` for immutable tag rules, dry-run packaging, named
Actions credentials, Arduino readiness gates, and rollback/deprecation steps.

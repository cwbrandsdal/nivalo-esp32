# Updates on trial: the bench run (temporary, #144)

The sketches in `sketches/`, built by `build.sh`, are the bench run for updates on
trial (protocol v1.2, section 11.5; the SDK's README, "Updates on trial"). This
folder and `.github/workflows/bench-trial.yml` are removed before #144 is merged.
The board test takes the images built from the pull request's final code: the
workflow's run on the commit with review round 3's fix (`sdk-commit.txt`).

## Images for a product

Each image is a release of one product, and each one has a higher security
version than the one before it. The first one must be higher than every
release the product has had so far.

```sh
git clone https://github.com/cwbrandsdal/nivalo-esp32.git sdk
git -C sdk checkout <the commit in sdk-commit.txt>
python -m pip install platformio==6.2.0
bash sdk/.github/bench-trial/build.sh sdk images <product-id> <first-security-version>
```

Image *n* (`images/0n-<name>-esp32s3/firmware.bin`) gets security version
first + *n* − 1. `TARGETS="esp32s3 esp32c3"` builds for both chips. Without a
product ID and a number, the images are USB-only; that is what the branch's
workflow builds, as a check that every sketch builds.

## The run

The board starts on the product's release built with the released SDK (the
compiler image's SDK before this one: nivalo-esp32 41e7949, no trial),
installed over USB. Each update goes out once the previous one has a result.
The console shows "update: this version is on trial" at the start of each
trial. A kept version shows "update: the new version passed its trial and is
kept"; one that fails its trial shows "update: the new version failed its
trial; going back to the previous one" before it restarts.

| # | Image | What it does | By hand | Expected result | Runs on |
| ---: | --- | --- | --- | --- | --- |
| 1 | first-check-no | its check says no | after the result, restart the board once (reset button) | the released SDK's own answer, `indeterminate` / `execution_unknown`; it reconnects without being set up again (credentials and settings kept), and after the restart it is still the released version | released |
| 2 | fine | Hello | | `succeeded`, confirmed, about 10 s after the welcome (from the released SDK to this one) | released |
| 3 | check-yes | its check says yes 20 s after its start | | `succeeded`, confirmed | 2 |
| 4 | check-no | its check says no | | `failed` / `went_back`, `self_check`, as soon as it is online | 3 |
| 5 | no-network | drops Wi-Fi whenever it joins | | `went_back`, `no_server`, 300 s after its start | 3 |
| 6 | crash-setup | writes through a null pointer in `setup()`, 2 s after `begin()` | | `went_back`, `reset` | 3 |
| 7 | hang-loop | its `loop()` spins forever after 5 s | | `went_back`, `self_check`, 300 s after its start | 3 |
| 8 | hang-setup | hangs in `setup()`, never starts the SDK | | `went_back`, `watchdog`, about 360 s after its start | 3 |
| 9 | power-cut-trial | its check says yes only 120 s after its start | cut the power after "on trial", within those 120 s, and back on | `went_back`, `reset` | 3 |
| 10 | power-cut-kept | Hello | cut the power right after "is kept", and back on | `succeeded`, confirmed (after the restart, if the cut came first) | 3 |
| 11 | other-slot-check-no | its check says no | | `went_back`, `self_check`: the failed trial in the other slot direction (rows 4-9 go from version 3's slot, this one from version 10's) | 10 |
| 12 | power-cut-first-start | Hello | cut the power when the console says it restarts into the new version, before the new version's first line, and back on | `succeeded`, confirmed (the boot loader starts it on trial); or, if the cut came before the image was selected, `indeterminate` / `execution_unknown` and version 10 runs on | 10 |
| 13 | an image of the released SDK | an image without the trailer | | refused before the download ends, `ota_rejected` | 12 |
| 14 | `01-first-check-no-esp32s3` of the workflow's artifact (USB-only) | | install it over USB | it runs, and "on trial" never shows: no trial without a product identity. Then put the product's release back over USB | |

After a `went_back` the floor stays where it was. Each later image still has a
higher number, so it is taken. After rows 1, 4 and 11, restart the board once
by hand: it stays on the version it went back to. On a single-core chip (the
C3), hang-loop starves the idle task, and the task watchdog restarts the board
before the 300 s are up: `watchdog` there.

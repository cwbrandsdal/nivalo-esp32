# Updates on trial: the bench run (temporary, #144)

The sketches in `sketches/`, built by `build.sh`, are the bench run for updates on
trial (protocol v1.2, section 11.5; the SDK's README, "Updates on trial"). This
folder and `.github/workflows/bench-trial.yml` are removed before #144 is merged.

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

The board starts on a confirmed version of this SDK. (An update to it from
today's firmware is a trial too: the step from the released SDK.) Each update
goes out once the previous one has a result. The console shows "update: this
version is on trial" at the start of each trial. A kept version shows
"update: the new version passed its trial and is kept"; one that fails its
trial shows "update: the new version failed its trial; going back to the
previous one" before it restarts.

| # | Image | What it does | By hand | Expected result | Runs after |
| ---: | --- | --- | --- | --- | --- |
| 1 | fine | Hello | | `succeeded`, confirmed, about 10 s after the welcome | 1 |
| 2 | check-yes | its check says yes 20 s after its start | | `succeeded`, confirmed | 2 |
| 3 | check-no | its check says no | | `failed` / `went_back`, `self_check`, as soon as it is online | 2 |
| 4 | no-network | drops Wi-Fi whenever it joins | | `went_back`, `no_server`, 300 s after its start | 2 |
| 5 | crash-setup | writes through a null pointer in `setup()`, 2 s after `begin()` | | `went_back`, `reset` | 2 |
| 6 | hang-loop | its `loop()` spins forever after 5 s | | `went_back`, `self_check`, 300 s after its start | 2 |
| 7 | hang-setup | hangs in `setup()`, never starts the SDK | | `went_back`, `watchdog`, about 360 s after its start | 2 |
| 8 | power-cut-trial | its check says yes only 120 s after its start | cut the power after "on trial", within those 120 s, and back on | `went_back`, `reset` | 2 |
| 9 | power-cut-kept | Hello | cut the power right after "is kept", and back on | `succeeded`, confirmed (after the restart, if the cut came first) | 9 |
| 10 | an image from today's compiler image | an image without the trailer | | refused before download ends, `ota_rejected` | 9 |

After a `went_back` the floor stays where it was. Each later image still has a
higher number, so it is taken. On a single-core chip (the C3), hang-loop starves
the idle task, and the task watchdog restarts the board before the 300 s are up:
`watchdog` there.

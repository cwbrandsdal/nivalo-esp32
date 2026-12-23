# Sleep: the bench run (#157)

The sketches in `sketches/`, built by `build.sh` against the SDK's `main`, are the bench run for sleep (protocol
v1.2, section 8.5; the SDK's README, "Sleep"). A scratch branch with this folder and its workflow builds them on
GitHub's runners: the artifact `sleep-bench-<chip>` holds each chip's images. The images are USB-only: install one
over USB, then claim the board as usual. Each line below says what the board must show; a step that shows anything
else is a finding.

## sleep-minute (S3, C3, C6, ESP32)

One reading per wake, a minute's sleep asked on every pass.

1. **The console line before each sleep:** `sleep: awake N ms (Wi-Fi .., time .., online .., welcome ..,
   sleep poll .., granted ..); sleeping S s from <UTC>, granted, back by <UTC>`. Every mark is a number (none is
   `-`), `granted` is there, and `back by` is later than `from` plus `S`. Write down the marks of the first start
   (a scan of every channel) and of later ones (the kept channel and access point) separately.
2. **The console (iot.nivalo.io):** the board shows as asleep until `back by`, and is online again before it;
   never overdue.
3. **The readings:** `wakes` arrives once per wake, rising by one, none missing and none twice.
4. **A function sent while it sleeps,** asked for "when it wakes": at the next wake the welcome says `wait`, the
   function runs, its result is in the console, and only then does the board sleep (the `sleep:` line comes after
   the result).
5. **The router off:** the board sleeps a minute after its start without a word (`sleeping ... without a
   connection`); with the router on again, the next wake is online and its `wakes` reading arrives. The wakes
   without a router had no network time: their readings are counted as lost (a gap), never shown with a wrong
   time.
6. **The access point on another channel:** one slow start (the join with the kept channel fails and is
   forgotten), then fast ones again (the Wi-Fi mark back to the later starts' figure).
7. **An update at a wake** (on trial): the board downloads it, restarts, passes its trial and is kept, and only then
   sleeps; the `sleep:` line comes at least a minute after the download ended if the board was offline then.

## sleep-hour (S3, C6, ESP32)

An hour's sleep, for the slow clock's real error. Each start says `bench: woke at <ms> ms UTC`; the sleep line
before it gave the sleep's start (`from <UTC>`) and its timer. The error is (woke at - from) / timer - 1. Run it for
a few hours on each chip, and give the largest error measured: the SDK then uses twice that, at most 5 %. No wake
may come after `back by`.

## readme-example (S3, C3, C6, ESP32)

The SDK README's example as it is written: a reading in `setup()` on the line after `Nivalo.begin()`, and a
15-minute sleep. Claim it, then let it run for a few wakes.

1. **Every wake's `temperature`** arrives once, with the wake's own time, also on the C3 and C6 (one core), and with
   the readings partition full (fill it first with the router off for a day). With a full partition the reading is
   counted as lost, never dropped without a count.
2. **Stored readings first:** with readings waiting in flash, the console's MQTT log shows the welcome, then the
   stored batches and their receipts (`saved`), then the variables' snapshot, then the sleep poll (q 2); never the
   poll first.
3. **The wait for the store:** the time from `Nivalo.begin()` returning to the reading being taken (the `sleep:
   awake` line against sleep-minute's), in ms; at most 3 s, and with a full partition too.

## sleep-takeback (any chip)

BOOT held while awake takes the request back (`sleepFor(0)`); a wake pin pulled low wakes the board: BOOT on the
ESP32 and S3, GPIO2 to GND on the C3 and C6 (their BOOT, GPIO9, can't wake them from deep sleep). A 2-minute sleep.

1. **Taken back while the sleep poll is out** (hold BOOT just as the console shows the sleep poll): no sleep; the
   board goes on in a new connection, or starts over (`starting over`) if the end had gone.
2. **The wake pin:** pulled low while the board sleeps, it wakes before the timer; `bench: wake N, cause ..` names
   the pin (EXT0 on the ESP32 and S3, GPIO on the C3, EXT1 on the C6), and the start goes on as after any wake.

## Any chip, with any of the sketches

1. **A set and an update on trial that come at a wake:** the set is copied and reported, the update is kept or goes
   back, before the board sleeps; neither is lost. A set the sketch doesn't copy holds the board a minute at most.
2. **A phone joined to the board's own network** (setup, or the access point it opens when the router is away): the
   board doesn't sleep while the phone is joined.
3. **The C6:** a one-minute and a one-hour sleep (the wake's real offset against the 5 %), the quick join after the
   wake, the USB port back after it, and the wake pin (GPIO2, EXT1).

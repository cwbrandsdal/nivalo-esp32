# Sleep: the bench run (temporary, #157)

The sketches in `sketches/`, built by `build.sh`, are the bench run for sleep (protocol v1.2, section 8.5; the
SDK's README, "Sleep"). This folder and `.github/workflows/sleep-bench.yml` are removed before #157 is merged.
The images are USB-only: install one over USB, then claim the board as usual.

## sleep-minute (S3, C3, ESP32)

One reading per wake, a minute's sleep. What the board must show:

1. The console's line before each sleep: `sleep: awake N ms (Wi-Fi .., time .., online .., welcome ..,
   sleep poll .., granted ..); sleeping S s from <UTC>, granted, back by <UTC>`. The marks fill the plan's
   table in the pull request; the first start (a scan of every channel) and the later ones (the last channel and
   access point from RTC memory) separately.
2. In the console, the board shown as asleep until `backBy`, and back before it; never overdue.
3. The reading `wakes` arrives once per wake, rising by one.
4. A command sent while it sleeps waits for the wake when asked for "when it wakes", and the board stays awake
   for it (the welcome says `wait`) until its result is in.
5. With the router off: the board sleeps a minute after its start without a word (`sleeping ... without a
   connection`), and is back on the network when the router is.
6. After moving the access point to another channel: one slow start (the join with the kept channel fails and is
   forgotten), then fast ones again.

## sleep-hour (S3 and ESP32)

An hour's sleep, for the slow clock's real error. Each start says `bench: woke at <ms> ms UTC`; the sleep line
before it gave the sleep's start (`from <UTC>`) and its timer. The error is (woke at - from) / timer - 1. Run it
for a few hours on each chip, and give the largest error measured: the SDK then uses twice that, at most 5 %.

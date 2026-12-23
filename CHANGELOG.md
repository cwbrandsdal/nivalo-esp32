# Changelog

## 2.0.0

Protocol v1.2, for anyone who writes sketches. The first release since 1.0.0 that you could take (1.1.0, the move
to Arduino-ESP32 4.0.0, was a step on the way).

- **Arduino-ESP32 4.0.0** (pioarduino 61.04.00): the SDK, its board profiles and the starter template build with this
  core.
- **Why the board restarted, and crashes:** every start tells Nivalo why the board restarted, and a crash arrives
  with the task and the code addresses it happened in, also when the network was down at the time.
- **Updates on trial:** after an update the new version is kept only once, within five minutes, it has reached Nivalo
  and your check (`Nivalo.onTrial()`) has said yes, or without one `loop()` has run for 10 s; otherwise, or when it
  hangs or crashes, the board goes back to the version before by itself.
- **Settings:** `Nivalo.setting()` makes a variable a setting whose value you choose in the console, for one device
  or a whole product, kept on the board and there again after a restart; `Nivalo.onSettings()` tells you when values
  changed.
- **What a function changed:** `.reports("light")` on a function's options shows that variable as the control's
  position in the console.
- **Readings kept while offline:** readings taken without a network go to flash with their own time and arrive later,
  in order, once; `Nivalo.keepReadings()` sets how many.
- **Sleep:** `Nivalo.sleepFor(seconds)` lets a board on a battery measure, report and sleep between measurements;
  Nivalo shows it as asleep until it is due back, and keeps what you ask for "when it wakes".
- **Check mode for virtual boards:** a `checks.txt` drives a virtual board's inputs, sensors and clock and answers
  one result per line, so a sketch can be tested without a board.
- **Every `Nivalo.log()` line** is printed, also one that repeats the line before.
- **Removed names:** removing functions, variables or settings never gets stuck: when the board's room for removed
  names is full, the oldest go, never one of the change you just made.

### Coming from 1.x

A sketch written for 1.x builds and runs unchanged: nothing in `Nivalo.h` or `NivaloDevice.h` was removed
(`NivaloDevice::shutdown()` now takes an optional argument). What behaves differently:

- `Nivalo.telemetry()` and a changed variable now return `true` while offline when the reading is kept in flash, and
  `false` only when it isn't.
- A sketch with files of its own (SPIFFS, LittleFS, FAT) calls its file system's `begin()` before `Nivalo.begin()`,
  so the SDK leaves the partition to it; `Nivalo.keepReadings(0)` keeps no readings at all.
- With a product identity the SDK defines Arduino's `verifyRollbackLater()`, so a sketch that defines its own no
  longer links; a USB-only build may keep it.
- After an update, `loop()` has to call `Nivalo.loop()` regularly: without a check of your own, the new version is
  kept once `loop()` has run for 10 s of a connection Nivalo welcomed.

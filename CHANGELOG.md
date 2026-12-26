# Changelog

## 2.1.0

The library is for ESP32 boards alone. The STM32 bridge left the library in 2.1.0. Tag `stm32-bridge` keeps the last
version that builds it.

**With an ESP32 there is nothing to do, with two exceptions.** A sketch that uses `SPI` or `HTTPClient` includes
`<SPI.h>` or `<HTTPClient.h>` itself: `NivaloDevice.h` no longer does. A sketch that fills `NivaloDeviceConfig` fills it
by its members' names, as the advanced example does (`examples/Esp32Only/src/advanced/main.cpp`): in a list by position
the members after `mqtt` have moved. Otherwise a sketch written for 2.0.1 builds and runs as it is: what the board sends
and accepts, its updates over the air, `Nivalo.h` and `NivaloDevice.h` are as they were, and a board updated to 2.1.0
can go back to 2.0.1 and forward again (over the air each step needs a higher security version, as always).

**With the STM32 bridge,** a build that sets `NIVALO_HAS_SECONDARY_MCU` to anything but 0, or includes `NivaloBridge.h`,
stops with that sentence; tag `stm32-bridge` (library 1.0.0 on Arduino-ESP32 2.0.17) builds it. Gone with it:
`NivaloDeviceConfig`'s `pins`, `secondarySerial` and `secondaryBaud`, `NivaloDevice::begin(baud)` and
`begin(serial, baud)` (a sketch calls `begin(config)`), the messages a second controller sent over UART, the example
`Esp32Stm32Bridge`, and the copy of the debugger library, whose home is the repository `Nivalo_Adafruit_DAP`.

## 2.0.1

What real boards found in 2.0.0: outages, sleep, memory, and a sketch very different from the one before it. A sketch
written for 2.0.0 builds and runs as it is.

### When the network is away

- **The board goes on working.** Without an address on its Wi-Fi the library starts no connection, no name lookup and
  no download. With Arduino-ESP32 4.0.0 one lookup could hold it for about 14 s; now readings go to flash, the setup
  page answers and the console goes on all the while.
- **It is back soon.** The board looks for its Wi-Fi every 30 s, no longer after pauses that grew to 5 minutes (they
  still grow while somebody is on its setup Wi-Fi, which each try would disturb). It connects to Nivalo within a second
  of having an address, at a random moment, so that the boards behind one router don't all arrive at once.
- **More readings wait.** About 30 readings wait while a lookup or a handshake holds the library's task, no longer
  four. Before, `Nivalo.telemetry()` refused the fifth.
- **A reading the flash refuses is counted** on the console ("readings: 3 taken offline couldn't be kept so far").
  Before, it went without a word.
- **A new Wi-Fi is saved only when it works.** Details entered on the setup page while the board was trying its saved
  network replace it only once the board has an address with them. Before, a mistyped password could replace the saved
  network when that one came back at the same moment.

### A board that sleeps

- **Short wakes while the router is off.** After a wake without Wi-Fi the next ones last 10 s, no longer a minute. Every
  eighth still has its minute, and the sketch measures at each. With a wake every 15 minutes, a day without the router
  costs about 45 mAh instead of 160 (estimated).
- **Readings keep their time.** The board keeps the time through its sleep on the chip's slow clock, so a wake without a
  network stores its readings with it, for about 95 minutes of sleep since the last network time (the clock may be off
  by 5 minutes at most). Before, they were counted as lost. Messages, TLS and the sleep itself still wait for network
  time.
- **What you report before the sleep is taken or refused, never lost in between.** Once `Nivalo.sleepFor()` was called,
  each reading goes into the queue at once; when that is full, `Nivalo.telemetry()` returns `false` and you can offer it
  again. `Nivalo.logToConsole()` returns `false` once the board has decided to go, like the other reports.

### Memory

- **About 24 KB more for your sketch** on an original ESP32: with six variables 101 KB are free before the board
  connects, where 2.0.0 had 76. A sketch that kept 20 KB for itself never came online with 2.0.0; now 16 KB are left at
  the tightest moment. Messages wait at their real length, the library's task has 16 KB of stack on that chip instead of
  24 (an update, its deepest use measured, takes 6), and what a sketch with `Nivalo.h` never used is no longer there.
- **A sketch that comes online can be updated over the air.** The board clears the slot for the new version before it
  opens the download. Before, the download was open for those six seconds, and what arrived meanwhile ate the heap: a
  sketch that kept 20 KB was down to 3 KB free for a moment.
- **Too little memory is said in words,** for a connection, a claim and an update: "not enough free memory to connect:
  51 KB free, about 60 KB needed. Your sketch and its libraries must use less". An update that fails for it says so on
  the website too. README "Memory" says how much a sketch can keep and how to see it on the console.

### A sketch very different from the one before

- **The board reports the new sketch.** It has room for the names of all 20 variables and functions a sketch can drop, no
  longer 16. A sketch that dropped more at once was refused, and Nivalo went on showing the old one's functions. A board
  stuck like that heals with its next sketch built with 2.0.1, and one that goes back to a sketch built with 2.0.0 reads
  its record as before.

### Virtual boards

- **Inputs while it runs.** A sensor's value, a button or an analog pin of a virtual board can be changed while the sketch
  runs, with the lines a check uses (`set room.temperature 27 C`). The board says for each whether it took it, or why
  not. A restart keeps them; a check takes none.
- **`digitalWrite` before `pinMode` does nothing**, as on a board since Arduino-ESP32 3, and the core's line says so. A
  sketch that leaves a lamp on after a crash that way passed its checks before. After PWM, `pinMode` gives the pin back,
  and PWM works on it again.
- **The RGB LED's colour.** A sketch with `rgbLedWrite` compiles for a virtual board too; the LED shows on or off.

### `NivaloDevice` used directly

- A board claimed again as another device (`shutdown()`, then a new claim) no longer sends the earlier device's open
  telemetry batch, or the telemetry kept for it while offline, as the new one.

## 2.0.0

Protocol v1.2, for anyone who writes sketches. The first release since 1.0.0 that you could take (1.1.0, the move
to Arduino-ESP32 4.0.0, was a step on the way).

- **Arduino-ESP32 4.0.0** (pioarduino 61.04.00): the SDK, its board profiles and the starter template build with this
  core.
- **ESP32-C6:** a fifth chip, with its chip pack `esp32c6-min4m-r1`, a preset for the ESP32-C6-DevKitC-1 and the
  virtual board.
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
  in order, once; `Nivalo.keepReadings()` sets how many. A reading taken offline right after `Nivalo.begin()` waits
  for the store to open, at most three seconds, once per start.
- **Sleep:** `Nivalo.sleepFor(seconds)` lets a board on a battery measure, report and sleep between measurements;
  Nivalo shows it as asleep until it is due back, and keeps what you ask for "when it wakes". Every wait for Nivalo
  ends a minute after the latest of the call, the start, Nivalo's last message and the end of a function or an
  update, so a board that can't reach Nivalo still sleeps. Once the board has decided to go, `telemetry()`,
  `publish()`, `state()` and `reportChanges()` return `false`: nothing reported then would be sent.
- **Check mode for virtual boards:** a `checks.txt` drives a virtual board's inputs, sensors and clock and answers
  one result per line, so a sketch can be tested without a board. A sketch's own timers (`esp_timer`) run in checks
  too, each callback at its time; a periodic timer runs at most every 50 µs on the virtual board, as on the board.
- **Every `Nivalo.log()` line** is printed, also one that repeats the line before.
- **Retired names:** removing functions, variables or settings never gets stuck. A board keeps 16 retired variables
  and functions and 16 retired settings; when that is full the oldest go, never one the change you just made removes.
  Before, a board whose list was full refused every further change.
- **Updates over the air:** the download runs alone, on every chip: once the update is accepted, the board ends its
  connection to Nivalo, downloads with no other secure connection open and connects again after, so an original ESP32
  without PSRAM no longer runs out of memory for it. A try that finds no connection, breaks off or stalls, meets a
  server error (HTTP 5xx) or has no memory is tried again from the start, up to three more times, 5, 15 and 45 s
  apart, while the update's deadline allows it; a wrong image, HTTP 4xx or a write into the update slot that fails
  never. The result is still `failed` / `ota_rejected`, now with a message that says why, such as "The download failed
  4 times: no connection to the server". Before the restart for an update, once `onOta` has heard RESTARTING, the
  reports return `false`, and what they took and couldn't send yet goes to flash.
- **An original ESP32 without PSRAM has memory for one secure connection at a time,** and Nivalo's is that one: an
  HTTPS request of the sketch's own beside it fails, and the core words that as "Certificate verification failed".
  Use an ESP32-S3 or C3, or let Nivalo call the address.
- **Memory figures** in the board's health, its runtime telemetry and the service line count what a sketch and TLS
  can use: internal RAM that takes single bytes. On an original ESP32 they used to count instruction RAM too, which
  takes only whole 32-bit words.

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
  kept once the board has reached Nivalo and `loop()` has run for 10 s.
- While an update downloads, the board has no connection to Nivalo; the console shows it as updating, and nobody can
  call a function meanwhile.
- Once `onOta` has heard RESTARTING, `telemetry()`, `publish()`, `state()` and `reportChanges()` return `false`.
- An original ESP32 without PSRAM that runs 1.1.0 can't take an update over the air: its download runs out of memory
  beside Nivalo's connection. Install 2.0.0 over USB once; from 2.0.0 on it updates over the air.
- On an original ESP32 the free memory the board reports is lower than in 1.x: only what a sketch and TLS can use.

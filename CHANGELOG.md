# Changelog

## 2.0.1

- **No hang while the Wi-Fi is down:** a board whose station has no address tries no MQTT connection and no name
  lookup, which since Arduino-ESP32 4.0.0 blocked the board for about 14 s each time: readings still go to
  flash, the setup page answers and the console goes on meanwhile. The wait before the next try doesn't grow then, so the first try
  goes out once the address is there. An update's download try without an address fails at once, and the setup
  flow doesn't ask the broker about a new identity without one. A station still joined after its lease ended counts
  as having no address.
- **Back soon after the router:** while the board is without its Wi-Fi it tries it every 30 s, no longer after waits
  that grew to 5 minutes; they grow only while somebody is on the setup Wi-Fi, whose connection each try would
  disturb. A board joined to its router but still without an address gets a minute for it before the next try
  starts the join over. Once the board has an address again, MQTT's wait starts over: its next try goes within a
  second, at a random moment, so that boards behind one router don't all arrive at once; so does the first try of a
  start that waited for its Wi-Fi, as after a power cut.
- **A Wi-Fi change keeps the old network until the new one works:** a new network entered on the setup page while
  the board was trying its saved one is saved only once the board has an address on the new network with the new
  password. A mistyped password left the old network saved before too, except when the saved network came back in
  that moment: then the board saved the new details it had never joined with, and tried only those after a restart.
- **Short wakes while the router is off:** a board that sleeps with `Nivalo.sleepFor()` and got no Wi-Fi at its last
  wake goes back to sleep 10 s after a wake without a join, no longer a minute; every eighth such wake, and a wake
  that joins, still has its minute, and the sketch measures at every wake as before. At 15-minute wakes and about
  100 mA while the radio searches, a day without the router costs about 45 mAh instead of 160 (estimated, not measured
  on a bench).
- **Readings through a sleep:** a board that sleeps with `Nivalo.sleepFor()` keeps its time through the sleep on the
  chip's slow clock. A start that ends in that sleep without network time (the router off, say) dates its stored
  readings by that clock while it may be off by at most 5 minutes, which is about 95 minutes of sleep without network
  time; before, they were all counted as lost. A reading so dated that lies ahead of the board's clock waits until the
  clock is there. Nothing else uses that clock: messages, TLS and the sleep's timing still wait for network time. At
  the first network time after it, the console says how far off it was.
- **Readings kept while the board looks for the network:** the queue in front of the flash holds about 30 readings
  instead of four, so the readings of a minute wait while a name lookup or a handshake that gets no answer holds the
  library's task. Before, the fifth was refused (`Nivalo.telemetry()` answered `false`).
- **Less memory:** the library's queue of messages keeps each one at its real length, about 5 KB instead of 11.5. A
  sketch with `Nivalo.h` no longer carries the device's own telemetry batch (4.5 KB), and a board without the STM32
  no longer carries its link (2.1 KB). On the original ESP32 the library's task has 16 KB of stack instead of 24: its
  deepest use measured, over a connection and an update, is 6,044 bytes, and the longest chain its code allows is
  12,200 bytes; the other chips, and a build with the STM32 bridge, keep 24 KB. An update clears its slot before its
  download connects, no longer while that connection is open and what arrives waits in the heap, so the download
  takes no more memory than the connection to the broker: a sketch that comes online can be updated over the air.
  README "Memory" says how much a sketch can keep and still connect and take updates, and how to see it on the
  console.
- **Out of memory, said plainly:** a connection or a claim that fails for want of memory says so on the console, with
  the numbers, at its first failure and also at log level error: "not enough free memory to connect: 47 KB free,
  about 60 KB needed. Your sketch and its libraries must use less". TLS's own error decides when it has one (an
  allocation code is memory, any other is what it says); a handshake that only timed out, or ended with a refused
  certificate (Mbed TLS's words for a signature check it had no memory for), is memory when the lowest free fell under
  4 KB during the try, or was under 4 KB already with less than 60 KB free before it, and otherwise what it says. A
  broker name that isn't found is never taken for an earlier try's lack of memory. An update's download that fails
  for want of memory says so the same way, and its result says "not enough free memory: the sketch and its libraries
  must use less" instead of "no connection to the server"; it is tried again. The next try waits up to a second for
  the console's lines on `Serial`, so the line comes out before it, not after; not again while the port takes no line
  (nobody reads it), not for UART0 beside the chip's USB, and not while a new version is on trial.
- **A reading the flash refuses is said:** a reading taken offline that the flash refused (a read that failed as the
  store started) is counted on the console as lost, with the total since the start ("readings: 3 taken offline
  couldn't be kept so far"); before, it went without a word.
- **Before a sleep:** while a sleep is asked for, `Nivalo.telemetry()` puts each reading into the queue at once, as a
  message of its own, instead of gathering it for up to 5 s; with the queue full it returns false and keeps nothing of
  that reading, so it can be offered again. `Nivalo.logToConsole()` refuses once the sleep has its go, like the
  other five. The last pass before the sleep sends every message the queue holds, starting none after 10 s.
- **`NivaloDevice` under a new identity:** a sketch that uses `NivaloDevice` directly and starts it again as another
  device (after `shutdown()` and a new claim) no longer sends the earlier identity's open telemetry batch, or the
  telemetry kept for it while offline, as the new device.
- **Room for a wholly different sketch:** a board keeps up to 20 removed variables and functions, as many as a sketch
  can have, no longer 16. A sketch that dropped more than 16 names of the one before it was refused, and the board
  went on reporting the old sketch's functions and variables. The record holds the newest 16, as 2.0.0's does, and
  the oldest of more go in a record beside it, so a board that goes back to a sketch built with 2.0.0 reads its record
  as before (that sketch still meets 2.0.0's own limit of 16). A version on trial whose catalog the board refuses,
  which only a name renamed twice by case only can cause now, goes back at once, with `self_check`.
- **Inputs while a virtual board runs:** a virtual device's sensors, pins and analog pins can be changed while it
  runs, with the checks' `set` and `release` lines over its board channel, each answered as applied or refused with
  why. A checks file's sensor and start lines wire the run's sensors, which answer on the board's own clock, also to
  several tasks at once. A restart applies the inputs again; a check takes none. On the virtual board an I²C
  transaction now holds its bus, as on the board.
- **The virtual board's `digitalWrite` before `pinMode`:** as on the board since Arduino-ESP32 3, it changes nothing
  on a pin `pinMode` hasn't made a GPIO (or one LEDC or the ADC has taken since), and one serial line gives the core's
  words (`IO 4 is not set as GPIO. Execute pinMode(4, OUTPUT) first`). Before, it set the level as 2.0.17 did, so a
  check on a virtual board passed a sketch whose output stays on through a restart on the board. `gpio_set_level()`
  still works without a mode. A `pinMode` on a pin PWM holds gives its channel back, as on the board, so PWM after it
  works again.
- **The virtual board's RGB LED functions:** `rgbLedWrite()`, `rgbLedWriteOrdered()` and `neopixelWrite()` compile
  there and light the LED while a colour isn't 0, as `digitalWrite(RGB_BUILTIN, HIGH)` does. Before, a sketch that set
  the LED's colour didn't compile for a virtual board.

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

# Checks, version 1

A `checks.txt` file says what a sketch should do on a virtual board: which sensors it has, what they and the pins
read, and what the sketch must do in answer, within how much of its own time. The virtual board's check mode runs the
sketch against the file and answers one result per check (README, "Checks"). This file is the language;
`examples.json` beside it holds files with what each means or why it is refused. Anything that reads checks files
(the virtual board, the console) follows both.

## The file

- UTF-8 text, at most 16,384 bytes and 128 lines. Lines end with LF; a CR just before the LF is dropped. No other
  control character than tab may appear.
- On each line, spaces and tabs at either end are ignored. A line that is then empty, or starts with `#`, is a
  comment: it gets no result.
- Words are separated by one or more spaces or tabs. Keywords are lowercase and must be written as shown.
- Columns count bytes from 1. A time is a whole number with a unit: `ms`, `s`, `m` or `h` (`500ms`, `2s`, `5m`),
  from 1 ms to 6 h.
- A number is an optional `-`, digits, and optionally `.` with one to six digits (`27`, `-3.5`, `0.25`). No `+`,
  no exponent. The whole part is at most 9007199254740992 (2^53), so that it is held exactly.

The first line that isn't a comment is `checks 1`. Then come the sensors and the start values, then everything
else. The lines, with `<pin>` a GPIO number from 0 to 63:

| Line | Meaning |
| --- | --- |
| `checks 1` | This is a checks file, version 1. |
| `sensor <sensor> <part> at <address>` | A chip on `Wire` at that address (`0x76`: `0x` and two hex digits). |
| `sensor <sensor> <part> on pin <pin>` | A sensor with its own wire on that pin. |
| `start <input>` | A value from before the sketch starts. |
| `set <input>` | A new value, from now on. |
| `release pin <pin>` | Nothing drives the pin any more: a digital input reads its pull again, an analog one its default. |
| `advance <time>` | Let the sketch run for that long. |
| `call <function> <arguments>` | Call one of the sketch's functions, as Nivalo would. The arguments are the rest of the line: a JSON object of at most 1,024 bytes (`{}` for none), with no repeated key, at most 32 levels deep (the object is the first level, each value in it one more). |
| `within <time> <expectation>` | The expectation must hold at some moment within that time. |
| `for <time> <invariant>` | The invariant must hold the whole time. |

Inputs:

| Input | Meaning |
| --- | --- |
| `pin <pin> high`, `pin <pin> low` | Something outside drives the pin at that level. |
| `analog <pin> <millivolts> mV` | The pin is at that voltage: a whole number from 0 to 3300. |
| `<sensor>.<field> <number> <unit>` | The sensor measures that. |

Expectations, after `within`:

| Expectation | Holds when |
| --- | --- |
| `pin <pin> is high`, `pin <pin> is low` | The sketch has the pin as an output (push-pull or open drain) at that level. A pin with a PWM signal is neither, and so is a pin the file drives, from its `start` or `set` until its `release`. |
| `<sensor> was read` | The sketch read the sensor's measurement (its data, not its identity or settings). |
| `call succeeded` | Nivalo heard that the newest `call` above succeeded. |
| `<name> is <value>` | The newest value the sketch reported under that name equals the value. |
| `<name> is <number> +- <tolerance>` | The newest value is within the tolerance of the number. |

Invariants, after `for`:

| Invariant | Holds while |
| --- | --- |
| `pin <pin> stays high`, `pin <pin> stays low` | The pin is an output at that level, from the first moment to the last. |
| `<sensor> is not read` | The sketch doesn't read the sensor's measurement. |

Names:

- `<sensor>`: a lowercase letter, then up to 31 lowercase letters, digits and `_`. Not a keyword (`checks`,
  `sensor`, `start`, `set`, `release`, `advance`, `call`, `within`, `for`, `pin`, `analog`).
- `<name>` and `<function>`: a letter, then up to 63 letters, digits, `_`, `.` and `-`: the names a sketch reports
  and registers. An expectation that begins with `pin` is a pin's, and `call succeeded` is the call's, so a value
  reported as `pin`, or one called `call` compared with `succeeded`, can't be checked.
- `<value>`: `true`, `false`, `null`, a number, or a JSON string in double quotes (`"open"`).
- `<tolerance>`: a number of at least 0.

Parts, fields and units:

| Part | Placed | Fields |
| --- | --- | --- |
| `bme280` | at `0x76` or `0x77` | `temperature` in `C` (-40 to 85), `humidity` in `%RH` (0 to 100), `pressure` in `hPa` (300 to 1100) |
| `bmp280` | at `0x76` or `0x77` | `temperature` in `C` (-40 to 85), `pressure` in `hPa` (300 to 1100) |
| `ina219` | at `0x40` to `0x4f` | `current` in `mA` (-2000 to 2000), `voltage` in `V` (0 to 26, the bus voltage) |
| `si7021` | at `0x40` | `temperature` in `C` (-40 to 125), `humidity` in `%RH` (0 to 100) |
| `sht31` | at `0x44` or `0x45` | `temperature` in `C` (-40 to 125), `humidity` in `%RH` (0 to 100) |
| `bh1750` | at `0x23` or `0x5c` | `light` in `lx` (0 to 54612). A measurement takes the typical 120 ms (16 ms at low resolution), as the library waits: a slower part isn't simulated. |
| `ds18b20` | on a pin | `temperature` in `C` (-55 to 125) |
| `dht22` | on a pin | `temperature` in `C` (-40 to 80), `humidity` in `%RH` (0 to 100) |
| `bme680` | | A known name, not simulated yet: refused with "bme680 isn't simulated yet". |

A file has at most 8 sensors, each name, address and pin once. A sensor's pin isn't the file's to drive: no `start`,
`set` or `release` may name it. Each pin, analog pin and sensor field may be given one `start`. Sensors start at 20 C, 50 %RH, 1013.25 hPa, 0 mA, 0 V and 0 lx unless the file says otherwise.

## When things happen

The sketch's time starts at 0, where `setup()` begins; `start` values are in place before that. The lines run in
order, and the sketch runs all the time.

- At one moment the file goes first: what is due in it then runs (an advance that ends, the lines after it), then
  the sketch. So a sketch that wakes as an `advance` ends reads what the next `set` gave it, and a sketch that waits
  by reading the clock (`while (millis() < t) {}`) is stopped at every moment the file has something due.
- The clock also stops wherever one of the sketch's timers (`esp_timer`) is due, and its callback runs then. A
  periodic timer runs at most every 50 us, as on the board.
- Expectations and invariants that follow each other form a group. A group's lines are all watched from the same
  moment: the start (0) if nothing came before them, else when the line before the group was done. A group at the
  start watches `setup()` from its first instruction: a pin pulsed there, or a sensor read there, counts.
- An invariant gets its first look at the end of the moment it starts, after what the sketch does then; any change
  during that moment counts too.
- `within D` holds as soon as its expectation does, and fails at the end of D if it hasn't. `for D` fails as soon as
  its invariant doesn't hold, and holds at the end of D. Both ends of D count.
- A group is done when every line in it is. The next line runs at that moment. `set`, `release` and `call` are done
  at once; `advance D` is done after D. Lines after one another run at the same moment, in order.
- A value counts from the moment the sketch reports it (the SDK may send it later, telemetry in batches), also before
  the group began: `<name> is <value>` asks about the newest one.
- When a line of a group fails, the rest of that group is still decided, and every later line is `notChecked`.

Comparing values: a number matches a reported number, or reported text that is a number, that is exactly equal when no
tolerance is given, and within the tolerance when one is (give or take the rounding of the comparison itself). `true` and `false` match a reported boolean, or the text `true` or `false`. A string matches reported
text, or a reported JSON string, exactly. `null` matches a reported JSON null. The reports that count are telemetry
(a metric's value or text), state values, events (their data, or their text) and registered variables.

The file must add up to at most 6 hours of the sketch's time: every `advance`, plus the longest time of each group.

## Results

Before anything runs, the whole file is read. If something is wrong, the answer is one error, at its line and
column, and nothing runs:

```json
{"line":3,"column":8,"error":"no sensor named \"rom\" above"}
```

Otherwise every `within` and `for` line gets one result, as it is decided, and a last line says the run is over:

```json
{"line":4,"state":"passed","atMs":1000}
{"line":7,"state":"failed","atMs":61000,"seen":"pin 4 was still low after 61 s"}
{"line":9,"state":"notChecked","seen":"line 7 failed"}
{"done":true,"atMs":61000}
```

- `state` is `passed`, `failed`, `notFinished` (the run stopped before it was decided) or `notChecked` (it wasn't
  checked, and `seen` says why).
- `atMs` is the sketch's time, in milliseconds, when the line was decided; `notChecked` has none.
- `seen` says, in words, what was seen instead. It is for people to read, not for programs to parse. It keeps at
  most 256 characters: a longer one ends with `…` after 255, never cut inside a character, and a byte of the
  sketch's text that isn't part of a UTF-8 character shows as `�`. So a result line is never longer than 2,048
  bytes.
- A run that stops early still answers every line. Only `passed` and `failed` are verdicts: a run cut short, or a
  sketch that does something check mode can't follow, never fails a line.

What makes the run stop, with the words every undecided line gets:

| Cause | `state` | `seen` |
| --- | --- | --- |
| 120 seconds of real time | `notFinished` | `the check ran out of time (120 s)` |
| A million rounds of `loop()` | `notFinished` | `the check ran out of rounds of loop() (1,000,000)` |
| A million timer callbacks (a timer started again at once from its callback, or one so short that the clock can't move on) | `notFinished` | `the check ran out of timer callbacks (1,000,000)` |
| The sketch starts a task or an interrupt (a fade's end included) | `notChecked` | `the sketch starts its own task "blink"; checks run only setup() and loop()` (or interrupt) |
| The sketch uses SPI | `notChecked` | `the sketch uses SPI, which checks don't simulate` |
| The sketch uses a second I²C bus | `notChecked` | `the sketch uses Wire1; checks simulate only Wire` |
| Nothing is at an I²C address the sketch uses | `notChecked` | `nothing answers at 0x40. Add: sensor <name> <part> at 0x40` |
| Nothing is on a pin the sketch uses as a sensor's (a 1-Wire bus, or pulses counted after a start signal) | `notChecked` | `nothing answers on pin 4. Add: sensor <name> <part> on pin 4` |
| The sketch uses what a sensor's model leaves out (a heater, an alarm search, a command it doesn't know) | `notChecked` | `the sketch turns on the SHT31's heater, which checks don't simulate` |
| The sketch reads a sensor's pin as an analog input | `notChecked` | `the sketch reads pin 3 as an analog input, where the file has the sensor "probe"` |
| The board restarts | `notChecked` | `the board restarted at 12.5 s` |

## Errors

The words of each error, with what is between `<` and `>` filled in. The column is where the offending word starts,
or 1 for the line as a whole.

| Error | When |
| --- | --- |
| `the file is longer than 16,384 bytes` | Too long (line 1). |
| `the file has more than 128 lines` | Line 129. |
| `the file isn't UTF-8 text` | Invalid UTF-8 or a control character, at its line. |
| `the first line must be "checks 1"` | Anything else first. |
| `"<word>" isn't a line of checks 1` | An unknown first word. |
| `expected <what>` | A missing or wrong word: `<what>` is one of `a sensor name`, `a part`, `at or on`, `an address such as 0x76`, `a pin number`, `high or low`, `a number`, `a time such as 2s`, `a value`, `a tolerance`, `a name`, `a function name`, `an expectation`, `an invariant`, `a unit` and `pin`. |
| `"<word>" is left over` | Something after a complete line. |
| `sensor and start lines come first` | One after another kind of line. |
| `there are more than 8 sensors` | The ninth. |
| `"<sensor>" is already a sensor` | A name twice. |
| `<address> already has a sensor` | An address twice. |
| `"<part>" isn't a part checks know` | Not in the table. |
| `<part> isn't simulated yet` | A known part that isn't (the table above). |
| `<part> is at <addresses>` | Another address than the part's: `bme280 is at 0x76 or 0x77`, `ina219 is at 0x40 to 0x4f`. |
| `<part> is on Wire, not on a pin` | `on pin` for an I²C part. |
| `<part> is on a pin, not on Wire` | `at` for a part on a pin. |
| `pin <pin> already has a sensor` | A second sensor on a pin. |
| `pin <pin> has a sensor` | A `start`, `set` or `release` of a sensor's pin. |
| `pin <pin> is driven by the file` | A sensor on a pin that a `start` above drives. |
| `no sensor named "<sensor>" above` | An undeclared sensor. |
| `<part> has no <field>` | A field the part doesn't measure. |
| `<field> is in <unit>` | Another unit. |
| `<number> <unit> is outside <min> to <max>` | Out of the part's range, or analog outside 0 to 3300 mV. |
| `"<target>" is started twice` | A second `start` for a pin or field. |
| `the arguments must be a JSON object of at most 1,024 bytes` | Not a JSON object, a repeated key, more than 32 levels deep, or too long. |
| `call succeeded needs a call above it` | No `call` before. |
| `the checks add up to more than 6 hours` | Too much sketch time in all (line 1). |

The virtual board also refuses, at its line, a pin its chip doesn't have (`GPIO 52 doesn't exist on the ESP32-C3`),
a pin it can't be (`GPIO 34 is input only` for `is high`, or for a sensor on it), and an analog pin without an ADC (`GPIO 5 has no ADC on the
ESP32`): the console can't know the chip from the file alone.

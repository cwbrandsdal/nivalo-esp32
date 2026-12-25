// The virtual board's own interface (README, "Virtual board"): what the Linux stand-ins for Arduino-ESP32
// share, and the contract with the program that runs a virtual device (nivalo-virtual-init) and with Nivalo
// Build's run supervisor. Sketches don't use it.
//
// Board channel. Everything a person sees of the board (serial output, pin states, restarts) leaves on one
// stream: the Unix socket named by NIVALO_VIRTUAL_BOARD_SOCKET (Nivalo Build: /run/nivalo/board.sock), or,
// when that variable is unset, stdout (serial) and stderr (pins, restarts) as text, for a local run.
// Records on the socket are framed: one kind byte, a 16-bit little-endian payload length, the payload.
//   'S'  serial bytes, as written (at most 1 KiB per record)
//   'P'  one pin: pin (1 byte), mode (1 byte, NivaloVirtualPinMode), value (4 bytes LE: 0/1, or a PWM duty),
//        PWM resolution in bits (1 byte, 0 for a digital pin)
//   'N'  a snapshot: a count (1 byte, at most 48), then that many 'P' payloads; every pin the sketch set up
//   'R'  a restart: the reason as text. A restart the program asks for (ESP.restart(), a watchdog) sends it
//        just before the program ends; for a crash or another exit, nivalo-virtual-init sends it on its own
//        connection, before the next start
//   'D'  serial was dropped: the bytes dropped since the last 'D' (4 bytes LE)
//   'C'  in check mode, one result as a line of JSON (README, "Checks"); never dropped. Without the socket it is
//        a line "check <JSON>" on stderr
//   'O'  an input's answer (below): the input's number (4 bytes LE), 0 (applied) or 1 (refused), then for a
//        refusal why, as UTF-8 text of 1 to 256 bytes without a control character; never dropped, and ahead of
//        everything else the program has waiting
// Writes never block the sketch. Serial may be dropped when the reader falls behind (then a 'D' record
// follows), and a run writes at most 8 MiB of it across restarts, then one notice. A pin's latest state is
// never dropped: it stays pending until written, and a snapshot follows every reconnect and every drop. The
// reader's closing the socket is noticed even while the board is idle.
//
// Inputs (README, "Inputs"). On the program's connection the reader may send records, framed the same way. The
// program reads one kind and skips every other:
//   'I'  an input: its number (4 bytes LE, from 1), then one set or release line of the checks' language
//        (checks/grammar.md), as UTF-8 text of 1 to 256 bytes, without a line end: "set room.temperature 27 C",
//        "set pin 5 high", "set analog 34 1650 mV", "release pin 5"
// and answers each with an 'O' record, in the order they came. Numbers rise, though not always by one (the reader
// may give up on one and send the next):
// - A number above the last input's is read with the language's own reader, after the wiring's sensor lines, and on
//   the chip, then applied or refused; either way it is the last input from then on. A refusal says why in the
//   reader's words, or in one of these: "an input is one line of 1 to 256 bytes of UTF-8, without a line end or a
//   control character", "only set and release lines are inputs", "GPIO <pin> doesn't exist on the <chip>", "GPIO
//   <pin> has no ADC on the <chip>", "GPIO <pin> is the sketch's output; an input can't drive it", "a check takes no
//   inputs". <chip> is "ESP32", "ESP32-S2", "ESP32-S3", "ESP32-C3" or "ESP32-C6".
// - The last input's number again gets the answer it got, and isn't read or applied again (an answer that was lost).
// - A lower number is refused, "input <n> is out of order: the last was <last>", and changes nothing.
// - A payload of fewer than 5 bytes, or one numbered 0, gets no answer.
// An applied input holds until another input changes it; the sketch sees it at its next read. A pin's level wins over
// its pull until it is released. A pin the sketch has as an output (push-pull, open drain, PWM, the kit's LED) can't
// be set, and what the board shows of a pin stays what the sketch does with it: the level an input gives shows only
// on an input. A restart of the board keeps the last input's number and answer and the last value of every input in
// the run's memory (NIVALO_VIRTUAL_RUN_FD), and applies those values again before setup(); a new run starts from
// nothing. In check mode every input is refused, "a check takes no inputs", and a check's results are as without them.
//
// Wiring. NIVALO_VIRTUAL_WIRING names a checks file (Nivalo Build: /in/checks.txt, the file a check reads) whose
// sensor and start lines wire a device run before setup(): its sensors answer as in a check, from their start values,
// on the board's own clock. A file that can't be read, that the language's reader refuses, or whose sensor or start
// lines the chip refuses (as a check's: a GPIO it doesn't have, an input-only one for a sensor, one without an ADC for
// a voltage), wires nothing: one serial line names the line and says why, and the board starts as without it.
// NIVALO_VIRTUAL_CHECKS (check mode) wins over it.
//
// Only GPIOs the chip has exist (ESP-IDF 6.1.1's masks); records always carry a physical GPIO. The kits' RGB LED,
// which the S2, S3, C3 and C6 variants number SOC_GPIO_PIN_COUNT + its GPIO (LED_BUILTIN), shows as an output on its
// data GPIO, on while lit. A call on another pin has no effect and one serial line says so, once per pin, as the
// board's HAL logs.
#ifndef NIVALO_VIRTUAL_BOARD_H
#define NIVALO_VIRTUAL_BOARD_H

#include <stddef.h>
#include <stdint.h>

// Exit codes nivalo-virtual-init reads: a restart the sketch or the SDK asked for (ESP.restart(), a
// watchdog, an overdue handler) and a store that can no longer be trusted (the run ends).
#define NIVALO_VIRTUAL_EXIT_RESTART 3
#define NIVALO_VIRTUAL_EXIT_STATE_LOST 4

enum NivaloVirtualPinMode : uint8_t
{
    NIVALO_VIRTUAL_PIN_UNSET = 0,
    NIVALO_VIRTUAL_PIN_INPUT = 1,
    NIVALO_VIRTUAL_PIN_INPUT_PULLUP = 2,
    NIVALO_VIRTUAL_PIN_INPUT_PULLDOWN = 3,
    NIVALO_VIRTUAL_PIN_OUTPUT = 4,
    NIVALO_VIRTUAL_PIN_OUTPUT_OPEN_DRAIN = 5,
    NIVALO_VIRTUAL_PIN_PWM = 6,
    NIVALO_VIRTUAL_PIN_ANALOG = 7
};

// Microseconds since the program started, on the monotonic clock; never wraps in practice.
uint64_t nivaloVirtualMicros();
// Host tests only: moves that clock on by us at once (outside check mode, which has its own).
void nivaloVirtualAdvanceClockForTest(uint64_t us);
// Opens the board channel; main() calls it before setup(), so every start is shown even if the sketch stays quiet.
void nivaloVirtualBoardStart();

// Serial output (every Serial object writes here).
void nivaloVirtualSerialWrite(const uint8_t *data, size_t length);

// The pin table. Set and read pins through Arduino's functions; these are what they call.
bool nivaloVirtualPinExists(int pin);
bool nivaloVirtualPinCanOutput(int pin);
// One serial line, once per pin: "[virtual board] <call>(<pin>): <why>; ignored".
void nivaloVirtualPinRefused(int pin, const char *call, const char *why);
// A pin holds what the chip holds: input and output enables, open drain, pulls, its output latch, and what drives it
// (the GPIO's latch, an LEDC channel, or the kit's RGB LED driver). Each call changes it in one step.
enum : unsigned
{
    NIVALO_VIRTUAL_PIN_CONFIG_INPUT = 1U,
    NIVALO_VIRTUAL_PIN_CONFIG_OUTPUT = 2U,
    NIVALO_VIRTUAL_PIN_CONFIG_OPEN_DRAIN = 4U,
    NIVALO_VIRTUAL_PIN_CONFIG_PULLUP = 8U,
    NIVALO_VIRTUAL_PIN_CONFIG_PULLDOWN = 16U,
    NIVALO_VIRTUAL_PIN_CONFIG_ANALOG = 32U
};
// gpio_config: enables, open drain and pulls as given; the GPIO drives the pin (no channel after).
void nivaloVirtualPinConfigure(int pin, unsigned flags);
// gpio_set_direction: enables and open drain change, pulls stay; the GPIO drives the pin.
void nivaloVirtualPinDirection(int pin, bool input, bool output, bool openDrain);
// A digital write: sets the output latch, which drives the pin only while it is an output routed to the GPIO.
void nivaloVirtualPinWrite(int pin, uint32_t value);
// LEDC: a channel attached to a pin (an output, input disabled), a channel's duty shown on every pin routed to it
// now, and a pin detached from its channel (the GPIO's latch drives it again).
void nivaloVirtualPwmAttach(int pin, int channel, uint32_t duty, uint8_t bits);
void nivaloVirtualPwmShow(int channel, uint32_t duty, uint8_t bits);
void nivaloVirtualPwmDetach(int pin);
// The kit's RGB LED, lit or not, on its data GPIO.
void nivaloVirtualLedWrite(int pin, bool on);
int nivaloVirtualPinRead(int pin);
uint16_t nivaloVirtualAnalogMillivolts(int pin);
// What drives a pin from outside the sketch (a checks file's start, set and release; a device run's inputs): a level,
// a voltage for analog reads (0 to 3300 mV), or nothing (released, both gone). The level shows on an input and wins
// over its pull; an output stays as the sketch drives it. With refuseOutput, nothing changes while the sketch has the
// pin as an output: false then.
enum NivaloVirtualOutside : uint8_t
{
    NIVALO_VIRTUAL_OUTSIDE_LOW = 0,
    NIVALO_VIRTUAL_OUTSIDE_HIGH = 1,
    NIVALO_VIRTUAL_OUTSIDE_MILLIVOLTS = 2,
    NIVALO_VIRTUAL_OUTSIDE_RELEASE = 3
};
bool nivaloVirtualPinOutside(int pin, NivaloVirtualOutside what, uint16_t millivolts, bool refuseOutput);
// The level, or the voltage, from outside: false when there is none.
bool nivaloVirtualPinDriven(int pin, bool *high);
bool nivaloVirtualPinMillivolts(int pin, uint16_t *millivolts);
// The run's memory beyond the serial budget: bytes every start of the program in this run shares (through
// nivalo-virtual-init, NIVALO_VIRTUAL_RUN_FD), all zero when the run begins; without init, this start's own. The
// inputs keep what a restart applies again there (virtual/check/CheckInputs.cpp).
uint8_t *nivaloVirtualRunMemory(size_t *length);

// The board restarts: the reason goes on the board channel, pending output is given a moment, and the
// process ends with NIVALO_VIRTUAL_EXIT_RESTART, which nivalo-virtual-init turns into a new start.
[[noreturn]] void nivaloVirtualRestart(const char *reason);
[[noreturn]] void nivaloVirtualExit(int code, const char *reason);

// True for the sketch's first start in this sandbox; false after a restart (nivalo-virtual-init says which).
bool nivaloVirtualFirstStart();
// True when the store (NVS) was readable and held no key in any namespace when the program started, before any of
// its code (the sketch's setup() included) could write: nothing a device could have written.
bool nivaloVirtualStoreEmptyAtStart();

// The one broker endpoint the program may connect to (the device credential's host and port), set by the
// virtual provisioning; WiFiClientSecure refuses every other.
void nivaloVirtualAllowBroker(const char *host, uint16_t port);

// The service task's idle wait (Nivalo.cpp): returns once something woke it, or after at most maxMs.
void nivaloServiceIdle(uint32_t maxMs = 50U);
// Anything the service should look at now (a function's result, a reading, a log line).
void nivaloServiceWake();
// A reading the starter API took (NivaloServiceWake.h): its value, or its raw text, and the time it was taken
// (Unix milliseconds). Only check mode looks at it.
void nivaloVirtualReading(const char *name, const double *value, const char *raw, int64_t utcMs);

#endif

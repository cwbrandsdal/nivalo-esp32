// The SDK's serial adapter (NivaloSerialPorts.cpp) and its console (NivaloConsole.cpp) as an ESP32-S2
// builds them, on stand-ins for the core's ports (fakes/serial): with the SDK's own USB (the esp32s2
// chip target, NIVALO_SDK_USB_CDC) or the core's (CDC on boot). One boot per run; the scenario is the
// argument.
//
// - The stock ports start once per boot: a second nivaloBeginStockSerial() touches no port and keeps
//   what the first found (a degraded USB's warning, a failed start never tried again).
// - With CDC on boot, the core's USB is served only with its task and a receive queue; without
//   either, UART0 alone is.
// - The console writes a line meant for Serial (the chip's USB) through the SDK's writer, also while
//   setup isn't served there, never through the core's CDC (which writes nothing with DTR low, and
//   waits on a host that doesn't read) and never to UART0; UART0 gets the default output only while
//   the SDK serves setup there.
// - The console drops a line of the SDK's that is the same as the last one, but queues every line of the
//   sketch's (Nivalo.log()), whose text still counts as the last line ("repeat", either build).

#include "NivaloConsole.h"
#include "NivaloOtaPolicy.h"
#include "NivaloSerialPorts.h"
#include "USB.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

FakeBoard board;
ESPUSB USB;
EspClass ESP;
#if NIVALO_SERIAL_CORE_TINYUSB
USBCDC Serial(0);
HardwareSerial Serial0;
#else
HardwareSerial Serial;
#endif

namespace
{
unsigned long now = 1000UL;

void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

bool says(const char *text, const char *part) { return text != NULL && std::strstr(text, part) != NULL; }
std::string shown(const char *text) { return text != NULL ? text : "(none)"; }

// What a start leaves: its result, the stock streams, and what info and the console are told.
struct Started
{
    bool ok = false;
    size_t count = 0U;
    Stream *streams[2] = {NULL, NULL};
    std::string problem, status;
};

Started begin()
{
    Started started;
    started.ok = nivaloBeginStockSerial();
    started.count = nivaloStockSerialStreams(started.streams);
    started.problem = shown(nivaloStockSerialProblem());
    started.status = shown(nivaloUsbSetupStatus());
    return started;
}

// A second start changes nothing, and starts nothing again.
void startsOnce(const Started &first)
{
    const unsigned usbBegins = board.usbBegins, cdcsMade = board.cdcsMade;
#if NIVALO_SERIAL_CORE_TINYUSB
    const unsigned sizings = Serial0.sizings, begins = Serial0.begins;
#else
    const unsigned sizings = Serial.sizings, begins = Serial.begins;
#endif
    const Started second = begin();
    require(second.ok == first.ok && second.problem == first.problem && second.status == first.status &&
                second.count == first.count && second.streams[0] == first.streams[0] &&
                second.streams[1] == first.streams[1],
            "a second start changed what the first found: " + first.problem + " / " + second.problem);
    require(board.usbBegins == usbBegins && board.cdcsMade == cdcsMade, "a second start started USB again");
#if NIVALO_SERIAL_CORE_TINYUSB
    require(Serial0.sizings == sizings && Serial0.begins == begins, "a second start touched UART0 again");
#else
    require(Serial.sizings == sizings && Serial.begins == begins, "a second start touched UART0 again");
#endif
}

// One console line, written out: through the console's queue, then what the SDK queued for USB.
void consoleLine(NivaloConsole &console, const char *text)
{
    console.line(NIVALO_LOG_INFO, "%s", text);
    console.service();
    nivaloServiceStockSerial();
}

#if NIVALO_SERIAL_SDK_USB
// The SDK's own USB: its queue holds a whole request, and both ports take changes. The console's default
// output is the USB port, and UART0 as well while setup is served there.
void sdkSized()
{
    // A line for UART0 (Serial here) queued before the ports start, and one after: they go out in order,
    // the first one not overtaken by the second when the console pumps before its next service.
    NivaloConsole toUart;
    NivaloLogConfig uartConfig;
    uartConfig.output = &Serial;
    toUart.configure(uartConfig);
    toUart.line(NIVALO_LOG_INFO, "%s", "uart line before start");
    const Started first = begin();
    toUart.line(NIVALO_LOG_INFO, "%s", "uart line after start");
    toUart.pump();
    toUart.service();
    const size_t before = Serial.wire.find("uart line before start"), after = Serial.wire.find("uart line after start");
    require(before != std::string::npos && after != std::string::npos && before < after,
            "UART0's lines went out of order across the start: " + Serial.wire);
    Serial.wire.clear();

    require(first.ok && first.problem == "(none)" && first.status == "(none)", "a whole start reported: " + first.problem);
    require(first.count == 2U && first.streams[1] == &Serial && nivaloStockStreamTakesChanges(first.streams[0]),
            "the SDK's USB isn't served beside UART0, or takes no changes");
    startsOnce(first);
    // Provisioning had no frame buffer for the USB port: said from then on, and a later start still
    // returns what the first did.
    nivaloStockSerialUsbLeftOut();
    require(nivaloBeginStockSerial() && says(nivaloStockSerialProblem(), "no frame buffer") &&
                shown(nivaloUsbSetupStatus()) == "unavailable",
            "a start after the USB port was left out changed its result, or the problem wasn't said");
    NivaloConsole console;
    console.configure(NivaloLogConfig());
    consoleLine(console, "usb only");
    nivaloConsoleSetupOnUart0(true);
    consoleLine(console, "both ports");
    require(board.usbWire.find("usb only") != std::string::npos && board.usbWire.find("both ports") != std::string::npos &&
                Serial.wire.find("usb only") == std::string::npos && Serial.wire.find("both ports") != std::string::npos,
            "the default output isn't the USB port, mirrored to UART0 only while setup is served there: " + Serial.wire);
}

// Memory for a whole request's queue ran short: the core's 256 bytes, answering reads only. A second
// start keeps saying so; it never reads as the sketch's USB.
void sdkSmallQueue()
{
    board.cdcQueueFails = true;
    const Started first = begin();
    require(!first.ok && says(first.problem.c_str(), "256-byte receive queue") && first.status == "read-only",
            "a small queue wasn't reported: " + first.problem);
    require(first.count == 2U && !nivaloStockStreamTakesChanges(first.streams[0]), "a small queue took changes");
    startsOnce(first);
    require(!says(nivaloStockSerialProblem(), "the sketch's") && !says(nivaloStockSerialProblem(), "default receive buffer"),
            "a second start reported a problem the ports don't have: " + shown(nivaloStockSerialProblem()));
}

// USB failed to start: UART0 alone, and no second attempt this boot (the core's descriptor builder
// keeps the length the failed one added), even when it would succeed now.
void sdkFailedStart()
{
    board.usbBeginFails = true;
    const Started first = begin();
    require(!first.ok && says(first.problem.c_str(), "could not start") && first.status == "unavailable",
            "a failed USB start wasn't reported: " + first.problem);
    require(first.count == 1U && first.streams[0] == &Serial, "UART0 isn't served alone after a failed USB start");
    board.usbBeginFails = false;
    startsOnce(first);
    // UART0 is the primary port: a default line goes there once, also while setup is served there.
    NivaloConsole console;
    console.configure(NivaloLogConfig());
    nivaloConsoleSetupOnUart0(true);
    consoleLine(console, "only port");
    const size_t at = Serial.wire.find("only port");
    require(at != std::string::npos && Serial.wire.find("only port", at + 1U) == std::string::npos && board.usbWire.empty(),
            "a default line on UART0 as the only port wasn't written once: " + Serial.wire);
    // Five outputs that take nothing of a line: the console keeps track of four, and on the fifth all of
    // its output stops until reboot, UART0's own queue included.
    struct Refusing : Print
    {
        using Print::write;
        size_t write(const uint8_t *, size_t) override { return 0U; }
        int availableForWrite() override { return 128; }
    };
    Refusing refusing[5];
    for (size_t index = 0U; index < 5U; ++index)
    {
        NivaloConsole toRefusing;
        NivaloLogConfig refusingConfig;
        refusingConfig.output = &refusing[index];
        toRefusing.configure(refusingConfig);
        const std::string text = "refused " + std::to_string(index);
        consoleLine(toRefusing, text.c_str());
    }
    consoleLine(console, "after the fifth");
    require(Serial.wire.find("after the fifth") == std::string::npos,
            "UART0 got a console line after a fifth port had to be silenced: " + Serial.wire);
}
#endif

#if NIVALO_SERIAL_CORE_TINYUSB
// The core's start before setup(): USB began (with or without its task) and Serial began with the
// queue it could get.
void coreStarted(bool task, bool queue)
{
    board.usbTask = task;
    board.cdcDefaultQueueFails = !queue;
    require(USB.begin(), "test setup");
    Serial.begin();
}

// The core's USB with its task and 256-byte queue: served read-only beside UART0, and a line the
// console is told to write to Serial goes there, through the SDK's writer, never to UART0.
void coreServed()
{
    coreStarted(true, true);
    const Started first = begin();
    require(!first.ok && says(first.problem.c_str(), "256-byte receive queue") && first.status == "read-only",
            "the core's USB wasn't served read-only: " + first.problem);
    require(first.count == 2U && first.streams[1] == &Serial0 && !nivaloStockStreamTakesChanges(first.streams[0]) &&
                nivaloStockStreamTakesChanges(&Serial0),
            "the core's USB and UART0 aren't served as they should be");
    startsOnce(first);
    NivaloConsole console;
    NivaloLogConfig config;
    config.output = &Serial;
    console.configure(config);
    consoleLine(console, "line for serial");
    require(board.usbWire.find("line for serial") != std::string::npos && Serial0.wire.empty(),
            "a line for Serial didn't reach the USB host, or reached UART0");
}

// The core's CDC got no receive queue (memory ran short, also when the SDK's begin() asked again):
// nothing is received there, so UART0 alone is served, and info says USB setup is unavailable. USB
// still enumerates: the console's lines for Serial reach a terminal opened after boot, through the
// SDK's writer, and nothing reaches UART0, which the SDK doesn't serve setup on here.
void coreNoQueue()
{
    coreStarted(true, false);
    const Started first = begin();
    require(Serial.available() < 0, "test setup: the core's CDC has a queue");
    require(!first.ok && says(first.problem.c_str(), "no receive queue") && says(first.problem.c_str(), "only on UART0") &&
                first.status == "unavailable",
            "a CDC without a receive queue wasn't reported: " + first.problem);
    require(first.count == 1U && first.streams[0] == &Serial0 && nivaloStockStreamTakesChanges(&Serial0),
            "UART0 isn't served alone beside a CDC without a queue");
    require(nivaloStockStreamFor(&Serial) == NULL, "Serial is served without a receive queue");
    startsOnce(first);
    board.hostAttached = false;
    NivaloConsole console;
    NivaloLogConfig config;
    config.output = &Serial;
    console.configure(config);
    consoleLine(console, "before the terminal");
    board.hostAttached = true;
    consoleLine(console, "after the terminal");
    NivaloConsole byDefault;
    byDefault.configure(NivaloLogConfig());
    consoleLine(byDefault, "default line");
    require(board.usbWire.find("after the terminal") != std::string::npos &&
                board.usbWire.find("default line") != std::string::npos &&
                board.usbWire.find("before the terminal") == std::string::npos,
            "the USB console lines didn't reach a terminal opened later: " + board.usbWire);
    require(Serial.writes == 0U && Serial0.wire.empty(), "a console line went through the core's CDC, or to UART0");
}

// No USB task: UART0 alone. A sketch that keeps UART0 (provisioning not serving setup there) gets no
// console line on it, whether it names Serial as the output or uses the default; once setup is served
// on UART0, the default output goes there as well. A sketch that names UART0 as the output gets its
// lines there, each written only once UART0 has room for all of it, never into a full FIFO.
void coreNoTask()
{
    coreStarted(false, true);
    const Started first = begin();
    require(!first.ok && says(first.problem.c_str(), "no task") && first.status == "unavailable",
            "a USB without its task wasn't reported: " + first.problem);
    require(first.count == 1U && first.streams[0] == &Serial0, "UART0 isn't served alone without the USB task");
    startsOnce(first);

    NivaloConsole toSerial;
    NivaloLogConfig serialConfig;
    serialConfig.output = &Serial;
    toSerial.configure(serialConfig);
    consoleLine(toSerial, "named serial");
    NivaloConsole byDefault;
    byDefault.configure(NivaloLogConfig());
    consoleLine(byDefault, "default before setup");
    require(Serial0.wire.empty(), "console lines reached UART0 that the SDK doesn't serve: " + Serial0.wire);
    require(Serial.writes == 0U && board.usbWire.empty(), "a console line went through the core's CDC, or out of an unenumerated USB");

    NivaloConsole toUart;
    NivaloLogConfig uartConfig;
    uartConfig.output = &Serial0;
    toUart.configure(uartConfig);
    Serial0.room = 0;
    const unsigned calls = Serial0.writeCalls;
    consoleLine(toUart, "named uart0");
    require(Serial0.writeCalls == calls && Serial0.wire.empty(), "a line for UART0 was written while it had no room");
    Serial0.room = 4096;
    toUart.service();
    require(Serial0.wire.find("named uart0") != std::string::npos && Serial0.writeCalls == calls + 1U,
            "a line for UART0 didn't go out whole, once, when it had room: " + Serial0.wire);
    Serial0.wire.clear();

    nivaloConsoleSetupOnUart0(true);
    consoleLine(byDefault, "default with setup");
    consoleLine(toSerial, "named serial again");
    require(Serial0.wire.find("default with setup") != std::string::npos &&
                Serial0.wire.find("named serial") == std::string::npos,
            "with setup on UART0 the default output isn't UART0, or a line for Serial went there: " + Serial0.wire);
}
#endif
std::vector<std::string> sunk;
void sinkLine(NivaloLogLevel, const char *line, void *) { sunk.push_back(line); }

size_t linesWith(const char *text)
{
    return (size_t)std::count_if(sunk.begin(), sunk.end(),
                                 [text](const std::string &line) { return line.find(text) != std::string::npos; });
}

// The same line twice: once from the SDK, twice from the sketch; the SDK's line right after the sketch's same text
// stays hidden.
void repeatedLines()
{
    NivaloConsole console;
    NivaloLogConfig config;
    config.sink = sinkLine;
    console.configure(config);
    console.line(NIVALO_LOG_INFO, "MQTT: connection lost (%s)", "timeout");
    console.line(NIVALO_LOG_INFO, "MQTT: connection lost (%s)", "timeout");
    console.sketchLine(NIVALO_LOG_INFO, "sketch: %s", "button pressed");
    console.sketchLine(NIVALO_LOG_INFO, "sketch: %s", "button pressed");
    console.line(NIVALO_LOG_INFO, "sketch: %s", "button pressed");
    console.service();
    require(linesWith("MQTT: connection lost") == 1U, "the SDK's repeated line wasn't dropped");
    require(linesWith("sketch: button pressed") == 2U,
            "the sketch's repeated line wasn't queued twice, or the SDK's same text after it wasn't dropped: " +
                std::to_string(linesWith("sketch: button pressed")));
}
} // namespace

unsigned long millis() { return now; }
void delay(unsigned long ms) { now += ms; }
const NivaloImageIdentity &nivaloRunningImageIdentity()
{
    static const NivaloImageIdentity none;
    return none;
}

int main(int argc, char **argv)
{
    const std::string scenario = argc == 2 ? argv[1] : "";
    if (scenario == "repeat")
        repeatedLines();
#if NIVALO_SERIAL_SDK_USB
    else if (scenario == "sized")
        sdkSized();
    else if (scenario == "small-queue")
        sdkSmallQueue();
    else if (scenario == "failed-start")
        sdkFailedStart();
#elif NIVALO_SERIAL_CORE_TINYUSB
    else if (scenario == "served")
        coreServed();
    else if (scenario == "no-queue")
        coreNoQueue();
    else if (scenario == "no-task")
        coreNoTask();
#endif
    else
    {
        std::cerr << "unknown scenario: " << scenario << '\n';
        return 2;
    }
    std::cout << "serial ports (" << scenario << "): started once per boot, served as found, the console where setup is\n";
    return 0;
}

#include "NivaloConsole.h"

#include <stdio.h>
#include <string.h>

#include "NivaloOtaPolicy.h"
#include "NivaloSerialPorts.h"

namespace
{
// The primary port as the queue writes it (nivaloConsolePrimary()): a whole line, only once it accepts
// all of it at once. On TinyUSB the SDK's writer, which also writes while the host holds DTR low.
struct SerialPort
{
    int availableForWrite() { return nivaloConsolePrimary()->availableForWrite(); }
    size_t write(const uint8_t *bytes, size_t length) { return nivaloConsolePrimary()->write(bytes, length); }
};

NivaloLineQueue<Print> queue;
SerialPort serialPortWriter;

#if NIVALO_SERIAL_TWO_PORTS
// Where UART0 is there beside the chip's USB (nivaloConsoleUart0()), every line for UART0 goes through
// a queue of its own, in order, all boot: while the SDK serves setup on it (nivaloConsoleSetupOnUart0())
// the lines meant for the primary port as well. A USB host that doesn't read never holds up UART0's
// lines, nor the other way round.
struct UartPort
{
    int availableForWrite() { return nivaloConsoleUart0()->availableForWrite(); }
    size_t write(const uint8_t *bytes, size_t length) { return nivaloConsoleUart0()->write(bytes, length); }
};

NivaloLineQueue<Print> uartQueue;
UartPort uartPortWriter;
bool setupOnUart0 = false;
// One list of silenced ports for both queues: the console keeps track of four, and when a fifth must be
// silenced all of its output stops, UART0's too (README, "What the serial console shows").
struct ShareSilencedPorts
{
    ShareSilencedPorts() { uartQueue.shareSilenced(queue); }
} shareSilencedPorts;
#endif

// FNV-1a of the last queued line: the same line of the SDK's straight after it is not queued again, so
// a step that is retried and fails the same way prints once. The sketch's lines are always queued.
uint32_t lastLineHash = 0U;
bool bannerPrinted = false;
char bannerLines[2][NivaloConsole::LineCapacity] = {{0}};

Print *serialPort() { return static_cast<Print *>(nivaloConsolePrimary()); }

// Serial named as an output, when the core's TinyUSB CDC is Serial: the SDK's writer for it, also while
// setup isn't served there (the USB, never UART0 in its place).
Print *stockPrintFor(Print *port)
{
#if NIVALO_SERIAL_CORE_TINYUSB
    if (port == static_cast<Print *>(&Serial)) return serialPort();
#endif
    return port;
}

uint32_t hashLine(const char *text)
{
    uint32_t hash = 2166136261UL;
    for (const unsigned char *cursor = reinterpret_cast<const unsigned char *>(text); *cursor != '\0'; ++cursor)
    {
        hash = (hash ^ *cursor) * 16777619UL;
    }
    return hash == 0U ? 1U : hash;
}

void formatInto(char *output, size_t capacity, const char *format, ...) __attribute__((format(printf, 3, 4)));
void formatInto(char *output, size_t capacity, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    nivaloFormatLine(output, capacity, format, arguments);
    va_end(arguments);
}

void drain(bool synchronous)
{
    queue.drain(synchronous, serialPortWriter, serialPort());
#if NIVALO_SERIAL_TWO_PORTS
    uartQueue.drain(synchronous, uartPortWriter, static_cast<Print *>(nivaloConsoleUart0()));
#endif
}

// Advances whenever either queue dropped lines: every console then queues its banner and phase again.
uint32_t queueGeneration()
{
#if NIVALO_SERIAL_TWO_PORTS
    return queue.generation() + uartQueue.generation();
#else
    return queue.generation();
#endif
}
} // namespace

void nivaloConsoleCliStarted(Print *port)
{
    // Every queue that can write to port: a console configured with that port as its output writes
    // it through the first one.
    port = stockPrintFor(port);
    queue.cliStarted(port);
#if NIVALO_SERIAL_TWO_PORTS
    uartQueue.cliStarted(port);
#endif
}

void nivaloConsoleSetupOnUart0(bool served)
{
#if NIVALO_SERIAL_TWO_PORTS
    setupOnUart0 = served;
#else
    (void)served;
#endif
}
void NivaloConsole::configure(const NivaloLogConfig &config)
{
    _config = config;
    _replayed = queueGeneration();
}

bool NivaloConsole::enabled(NivaloLogLevel level) const
{
    return level != NIVALO_LOG_OFF && _config.level != NIVALO_LOG_OFF && level <= _config.level;
}

void NivaloConsole::line(NivaloLogLevel level, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vline(level, format, arguments);
    va_end(arguments);
}

void NivaloConsole::vline(NivaloLogLevel level, const char *format, va_list arguments)
{
    queueLine(level, false, format, arguments);
}

void NivaloConsole::sketchLine(NivaloLogLevel level, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    queueLine(level, true, format, arguments);
    va_end(arguments);
}

void NivaloConsole::queueLine(NivaloLogLevel level, bool repeat, const char *format, va_list arguments)
{
    if (!enabled(level))
    {
        return;
    }
    char text[LineCapacity];
    nivaloFormatLine(text, sizeof(text), format, arguments);
    enqueue(level, text, repeat);
}

void NivaloConsole::state(NivaloLogLevel level, const char *format, ...)
{
    if (_config.level == NIVALO_LOG_OFF)
    {
        return;
    }
    char text[LineCapacity];
    va_list arguments;
    va_start(arguments, format);
    nivaloFormatLine(text, sizeof(text), format, arguments);
    va_end(arguments);
    // Kept even when this level is filtered out, so a later return to it still counts as a change.
    if (strcmp(text, _state) == 0)
    {
        return;
    }
    memcpy(_state, text, sizeof(_state));
    _stateLevel = level;
    if (enabled(level))
    {
        enqueue(level, text, false);
    }
}

void NivaloConsole::banner(const NivaloBannerInfo &info)
{
    if (bannerPrinted || !enabled(NIVALO_LOG_INFO))
    {
        return;
    }
    bannerPrinted = true;
    _ownsBanner = true;
    char environment[112];
    nivaloDescribeEnvironment(info.apiUrl, environment, sizeof(environment));
    formatInto(bannerLines[0], sizeof(bannerLines[0]), "library %s | firmware %s | %s | %s | %s",
               NIVALO_LIBRARY_VERSION, info.firmwareVersion != NULL ? info.firmwareVersion : "(version not set)",
               info.hardware != NULL ? info.hardware : "(hardware not named)", ESP.getChipModel(), environment);
    const NivaloImageIdentity &image = nivaloRunningImageIdentity();
    char product[96];
    if (image.productId[0] != '\0')
    {
        snprintf(product, sizeof(product), "product %s | security version %lu", image.productId,
                 (unsigned long)image.securityVersion);
    }
    else
    {
        snprintf(product, sizeof(product), "no product ID, so OTA updates are refused");
    }
    if (info.storage != NULL)
    {
        formatInto(bannerLines[1], sizeof(bannerLines[1]), "%s | credentials %s", product, info.storage);
    }
    else
    {
        formatInto(bannerLines[1], sizeof(bannerLines[1]), "%s", product);
    }
    enqueue(NIVALO_LOG_INFO, bannerLines[0], true);
    enqueue(NIVALO_LOG_INFO, bannerLines[1], true);
}

// The queue is shared: any console's loop drains it, also for a console that is off. With every
// console off nothing is ever queued, and these touch no port.
void NivaloConsole::service()
{
    if (_config.level != NIVALO_LOG_OFF && _replayed != queueGeneration())
    {
        _replayed = queueGeneration();
        replay();
    }
    drain(true);
}

void NivaloConsole::pump() { drain(false); }

bool nivaloConsoleWaiting()
{
#if NIVALO_SERIAL_TWO_PORTS
    return !queue.empty() || !uartQueue.empty();
#else
    return !queue.empty();
#endif
}

uint32_t nivaloConsoleWritten()
{
#if NIVALO_SERIAL_TWO_PORTS
    return queue.written() + uartQueue.written();
#else
    return queue.written();
#endif
}

void NivaloConsole::replay()
{
    if (_ownsBanner && enabled(NIVALO_LOG_INFO))
    {
        enqueue(NIVALO_LOG_INFO, bannerLines[0], true);
        enqueue(NIVALO_LOG_INFO, bannerLines[1], true);
    }
    if (_state[0] != '\0' && enabled(_stateLevel))
    {
        enqueue(_stateLevel, _state, true);
    }
}

void NivaloConsole::enqueue(NivaloLogLevel level, const char *text, bool repeat)
{
    const uint32_t hash = hashLine(text);
    if (!repeat && hash == lastLineHash)
    {
        return;
    }
    lastLineHash = hash;
    // The primary port by default, and Serial when it is that port (on the S2 the TinyUSB writer for
    // it), so its lines are written, drained and muted as the CLI's replies are.
    Print *output = _config.output == NULL ? serialPort() : stockPrintFor(_config.output);
#if NIVALO_SERIAL_TWO_PORTS
    Print *uart0 = nivaloConsoleUart0();
    // UART0 as the output (named, or the primary port while the chip's USB isn't served): through its
    // own queue, written only once it takes a whole line, as the primary port is (a UART's write()
    // waits for room in its FIFO), and in order whether or not the USB was served when it was queued.
    if (_config.sink == NULL && uart0 != NULL && output == uart0)
    {
        uartQueue.push(uart0, NULL, NULL, level, text);
        return;
    }
#endif
    queue.push(_config.sink != NULL ? NULL : output, _config.sink, _config.sinkContext, level, text);
#if NIVALO_SERIAL_TWO_PORTS
    // A line for the primary port (the chip's USB) goes to UART0 too, while the SDK serves setup there.
    if (setupOnUart0 && uart0 != NULL && _config.sink == NULL && _config.output == NULL)
        uartQueue.push(uart0, NULL, NULL, level, text);
#endif
}

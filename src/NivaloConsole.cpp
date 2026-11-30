#include "NivaloConsole.h"

#include <stdio.h>
#include <string.h>

#include "NivaloOtaPolicy.h"

namespace
{
// Serial as the queue writes it: never more than it accepts at once.
struct SerialPort
{
    int availableForWrite() { return Serial.availableForWrite(); }
    size_t write(const uint8_t *bytes, size_t length) { return Serial.write(bytes, length); }
};

NivaloLineQueue<Print> queue;
NivaloCliSession cliSession;
SerialPort serialPortWriter;

// FNV-1a of the last queued line: the same line straight after it is not queued again, so a step
// that is retried and fails the same way prints once.
uint32_t lastLineHash = 0U;
bool bannerPrinted = false;
char bannerLines[2][NivaloConsole::LineCapacity] = {{0}};

Print *serialPort() { return static_cast<Print *>(&Serial); }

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

void drain(bool synchronous) { queue.drain(synchronous, serialPortWriter, serialPort(), cliSession, millis()); }
} // namespace

void nivaloConsoleCliTraffic(Print *port)
{
    if (port != NULL) cliSession.touch(port, millis());
}

void nivaloConsoleCliOwesReply(Print *port, bool owed)
{
    if (port != NULL) cliSession.owe(port, owed, millis());
}

bool nivaloConsoleWriteReply(Print *port, char *frame, size_t length)
{
    return port != NULL && queue.writeReply(port, cliSession, millis(), frame, length);
}
void NivaloConsole::configure(const NivaloLogConfig &config)
{
    _config = config;
    _replayed = queue.generation();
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
    if (!enabled(level))
    {
        return;
    }
    char text[LineCapacity];
    nivaloFormatLine(text, sizeof(text), format, arguments);
    enqueue(level, text, false);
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
    if (_config.level != NIVALO_LOG_OFF && _replayed != queue.generation())
    {
        _replayed = queue.generation();
        replay();
    }
    drain(true);
}

void NivaloConsole::pump() { drain(false); }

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
    queue.push(_config.sink != NULL ? NULL : (_config.output != NULL ? _config.output : serialPort()), _config.sink,
               _config.sinkContext, level, text);
}

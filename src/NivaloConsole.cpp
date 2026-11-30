#include "NivaloConsole.h"

#include <stdio.h>
#include <string.h>

#include "NivaloOtaPolicy.h"

namespace
{
// One queued line: the text, its "\r\n" and a NUL; where it goes; how much of it Serial has taken.
struct QueuedLine
{
    Print *output;
    NivaloLogSink sink;
    void *sinkContext;
    NivaloLogLevel level;
    uint16_t textLength;
    uint16_t length;
    uint16_t written;
    char text[NivaloConsole::LineCapacity + 3U];
};

// Enough for a boot (banner, setup phases) or an OTA (accepted, three progress steps, verified,
// selected) between two drains; about 1.9 KB.
const size_t QueueCapacity = 8U;
QueuedLine queue[QueueCapacity];
size_t queueHead = 0U;
size_t queueCount = 0U;

// Whole lines dropped (a full queue, or the rest of a line cut short by a CLI frame) since the
// last notice, and where the last one was going.
uint32_t droppedLines = 0U;
Print *droppedOutput = NULL;
NivaloLogSink droppedSink = NULL;
void *droppedSinkContext = NULL;
// Advanced when a notice is queued; every console then queues its banner and phase again.
uint32_t replayGeneration = 0U;

// A reply cut short on a port: the next line there starts with a line end.
NivaloOpenLine openLine;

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

// "Nivalo " and the formatted text, cut to capacity. Control bytes (an SSID may hold any) become
// '?', so the text is always exactly one line.
void formatLine(char *output, size_t capacity, const char *format, va_list arguments)
{
    static const char Prefix[] = "Nivalo ";
    const size_t prefix = sizeof(Prefix) - 1U;
    memcpy(output, Prefix, prefix);
    output[prefix] = '\0';
    vsnprintf(output + prefix, capacity - prefix, format, arguments);
    for (char *cursor = output; *cursor != '\0'; ++cursor)
    {
        const unsigned char value = static_cast<unsigned char>(*cursor);
        if (value < 0x20U || value == 0x7FU)
        {
            *cursor = '?';
        }
    }
}

void formatInto(char *output, size_t capacity, const char *format, ...) __attribute__((format(printf, 3, 4)));
void formatInto(char *output, size_t capacity, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    formatLine(output, capacity, format, arguments);
    va_end(arguments);
}

void pushLine(Print *output, NivaloLogSink sink, void *sinkContext, NivaloLogLevel level, const char *text)
{
    if (queueCount == QueueCapacity)
    {
        droppedLines++;
        droppedOutput = output;
        droppedSink = sink;
        droppedSinkContext = sinkContext;
        return;
    }
    QueuedLine &line = queue[(queueHead + queueCount) % QueueCapacity];
    size_t length = strlen(text);
    if (length > NivaloConsole::LineCapacity - 1U)
    {
        length = NivaloConsole::LineCapacity - 1U;
    }
    memcpy(line.text, text, length);
    line.text[length] = '\r';
    line.text[length + 1U] = '\n';
    line.text[length + 2U] = '\0';
    line.output = output;
    line.sink = sink;
    line.sinkContext = sinkContext;
    line.level = level;
    line.textLength = (uint16_t)length;
    line.length = (uint16_t)(length + 2U);
    line.written = 0U;
    queueCount++;
}

void popLine()
{
    queueHead = (queueHead + 1U) % QueueCapacity;
    queueCount--;
}

// Serial takes only what it accepts now: a full port, an absent USB host or one that stopped
// reading leaves the rest queued. Lines for a sink or another output are delivered only when
// synchronous (from service()); until then they hold the lines behind them, keeping the order.
void drain(bool synchronous)
{
    while (queueCount > 0U)
    {
        QueuedLine &line = queue[queueHead];
        if (line.sink != NULL || line.output != serialPort())
        {
            if (!synchronous)
            {
                return;
            }
            // Taken off the queue first: the callee may queue lines or drain itself.
            char text[NivaloConsole::LineCapacity + 3U];
            memcpy(text, line.text, sizeof(text));
            const NivaloLogSink sink = line.sink;
            void *const sinkContext = line.sinkContext;
            Print *const output = line.output;
            const NivaloLogLevel level = line.level;
            const size_t textLength = line.textLength;
            const size_t length = line.length;
            popLine();
            if (sink != NULL)
            {
                text[textLength] = '\0';
                sink(level, text, sinkContext);
            }
            else
            {
                output->write(reinterpret_cast<const uint8_t *>(text), length);
            }
            continue;
        }
        const int room = Serial.availableForWrite();
        if (room <= 0)
        {
            return;
        }
        if (line.written == 0U && openLine.open(serialPort()))
        {
            // A reply was cut short here: end its line before this one starts.
            static const uint8_t LineEnd[1] = {'\n'};
            if (Serial.write(LineEnd, 1U) != 1U)
            {
                return;
            }
            openLine.take(serialPort());
            continue;
        }
        size_t count = (size_t)(line.length - line.written);
        if ((size_t)room < count)
        {
            count = (size_t)room;
        }
        line.written = (uint16_t)(line.written + Serial.write(reinterpret_cast<const uint8_t *>(line.text) + line.written, count));
        if (line.written < line.length)
        {
            return;
        }
        popLine();
    }
    if (droppedLines > 0U)
    {
        char notice[NivaloConsole::LineCapacity];
        formatInto(notice, sizeof(notice), "console: %lu line%s dropped while the port was busy; current status follows",
                   (unsigned long)droppedLines, droppedLines == 1U ? "" : "s");
        droppedLines = 0U;
        pushLine(droppedOutput, droppedSink, droppedSinkContext, NIVALO_LOG_WARNING, notice);
        replayGeneration++;
    }
}
} // namespace

NivaloOpenLine &nivaloConsoleOpenLine() { return openLine; }

bool nivaloConsoleBeforeFrame(Print *port)
{
    if (queueCount == 0U)
    {
        return false;
    }
    QueuedLine &line = queue[queueHead];
    if (line.sink != NULL || line.output != port || line.written == 0U)
    {
        return false;
    }
    // A complete line is popped as soon as its last byte is taken, so this one is cut short: the
    // caller ends it in the same write as its frame. Its rest is dropped and counted.
    droppedOutput = line.output;
    droppedSink = NULL;
    droppedSinkContext = NULL;
    popLine();
    droppedLines++;
    return true;
}

void NivaloConsole::configure(const NivaloLogConfig &config)
{
    _config = config;
    _replayed = replayGeneration;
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
    formatLine(text, sizeof(text), format, arguments);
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
    formatLine(text, sizeof(text), format, arguments);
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
    if (_config.level != NIVALO_LOG_OFF && _replayed != replayGeneration)
    {
        _replayed = replayGeneration;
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
    pushLine(_config.sink != NULL ? NULL : (_config.output != NULL ? _config.output : serialPort()), _config.sink,
             _config.sinkContext, level, text);
}

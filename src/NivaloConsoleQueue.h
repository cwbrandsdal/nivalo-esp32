#ifndef NIVALO_CONSOLE_QUEUE_H
#define NIVALO_CONSOLE_QUEUE_H

// The serial console's line queue, without Arduino so the host tests run it on a port shared with
// CLI replies (NivaloConsole.cpp is the device's use).
//
// - Reporting code only queues whole lines. drain() writes them: to Serial only what it accepts
//   at once (availableForWrite()), so nothing waits for the port or a USB host; to a sink or
//   another output whole lines, only when called synchronously (from loop()). A full queue drops
//   whole lines; once it drains, the number dropped is queued and every console queues its banner
//   and phase again.
// - Once a provisioning CLI request starts on a port (cliStarted()), the console hands that port
//   over to the CLI until reboot: the rest of a line already partly written there goes out at
//   once, so the CLI's first reply starts on a line of its own, and nothing more of the console's
//   is ever written there. The CLI writes its replies itself, as before.

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum NivaloLogLevel
{
    NIVALO_LOG_OFF = 0,
    // The board cannot go on by itself: a person has to act.
    NIVALO_LOG_ERROR = 1,
    // Something failed and is retried.
    NIVALO_LOG_WARNING = 2,
    // The banner, phase changes and OTA progress (the default).
    NIVALO_LOG_INFO = 3
};

// Receives each line without a line ending, from service() in loop().
typedef void (*NivaloLogSink)(NivaloLogLevel level, const char *line, void *context);

// "Nivalo " and the formatted text, cut to capacity. Control bytes (an SSID may hold any) become
// '?', so the text is always exactly one line, and it never starts with '{'.
inline void nivaloFormatLine(char *output, size_t capacity, const char *format, va_list arguments)
    __attribute__((format(printf, 3, 0)));
inline void nivaloFormatLine(char *output, size_t capacity, const char *format, va_list arguments)
{
    static const char Prefix[] = "Nivalo ";
    const size_t prefix = sizeof(Prefix) - 1U;
    memcpy(output, Prefix, prefix);
    output[prefix] = '\0';
    vsnprintf(output + prefix, capacity - prefix, format, arguments);
    for (char *cursor = output; *cursor != '\0'; ++cursor)
    {
        const unsigned char value = static_cast<unsigned char>(*cursor);
        if (value < 0x20U || value == 0x7FU) *cursor = '?';
    }
}

// Output: Print, or anything with size_t write(const uint8_t *, size_t).
template <typename Output>
class NivaloLineQueue
{
public:
    // Longest line, without its line ending; longer ones are cut.
    static const size_t LineCapacity = 224U;
    // Enough for a boot (banner, setup phases) or an OTA (accepted, three progress steps,
    // verified, selected) between two drains; about 1.9 KB.
    static const size_t Capacity = 8U;

    // One line for output (or for sink, when set), with "\r\n" added. Nothing is queued for the
    // CLI's port.
    void push(Output *output, NivaloLogSink sink, void *sinkContext, NivaloLogLevel level, const char *text)
    {
        if (sink == NULL && output != NULL && output == _cliPort) return;
        if (_count == Capacity)
        {
            _dropped++;
            _droppedOutput = output;
            _droppedSink = sink;
            _droppedSinkContext = sinkContext;
            return;
        }
        Line &line = _lines[(_head + _count) % Capacity];
        size_t length = strlen(text);
        if (length > LineCapacity - 1U) length = LineCapacity - 1U;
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
        _count++;
    }

    // Writes what can go out now. serial (identity serialOutput) is the port that is never waited
    // on: Port has int availableForWrite() and size_t write(const uint8_t *, size_t). Lines for a
    // sink or another output go out only when synchronous; until then they hold the lines behind
    // them, keeping the order.
    template <typename Port>
    void drain(bool synchronous, Port &serial, Output *serialOutput)
    {
        while (_count > 0U)
        {
            Line &line = _lines[_head];
            if (line.sink == NULL && line.output != NULL && line.output == _cliPort)
            {
                // Queued before the CLI took the port.
                pop();
                continue;
            }
            if (line.sink != NULL || line.output != serialOutput)
            {
                if (!synchronous) return;
                // Taken off the queue first: the callee may queue lines or drain itself.
                char text[LineCapacity + 3U];
                memcpy(text, line.text, sizeof(text));
                const NivaloLogSink sink = line.sink;
                void *const sinkContext = line.sinkContext;
                Output *const output = line.output;
                const NivaloLogLevel level = line.level;
                const size_t textLength = line.textLength;
                const size_t length = line.length;
                pop();
                if (sink != NULL)
                {
                    text[textLength] = '\0';
                    sink(level, text, sinkContext);
                }
                else if (output != NULL)
                {
                    output->write(reinterpret_cast<const uint8_t *>(text), length);
                }
                continue;
            }
            const int room = serial.availableForWrite();
            if (room <= 0) return;
            size_t count = (size_t)(line.length - line.written);
            if ((size_t)room < count) count = (size_t)room;
            const size_t taken = serial.write(reinterpret_cast<const uint8_t *>(line.text) + line.written, count);
            line.written = (uint16_t)(line.written + (taken < count ? taken : count));
            if (line.written < line.length) return;
            pop();
        }
        if (_dropped > 0U)
        {
            char notice[LineCapacity];
            formatNotice(notice, sizeof(notice), "console: %lu line%s dropped while the port was busy; current status follows",
                         (unsigned long)_dropped, _dropped == 1U ? "" : "s");
            _dropped = 0U;
            push(_droppedOutput, _droppedSink, _droppedSinkContext, NIVALO_LOG_WARNING, notice);
            _generation++;
        }
    }

    // A provisioning CLI request started on port: from now until reboot it is the CLI's. Only the
    // first call does anything. A line partly written there (on serial, identity serialOutput) is
    // finished first, in one write, so the CLI's first reply starts on a line of its own.
    template <typename Port>
    void cliStarted(Output *port, Port &serial, Output *serialOutput)
    {
        if (port == NULL || _cliPort != NULL) return;
        _cliPort = port;
        if (_count == 0U) return;
        Line &line = _lines[_head];
        if (line.sink != NULL || line.output != port || line.written == 0U) return;
        if (port == serialOutput)
            serial.write(reinterpret_cast<const uint8_t *>(line.text) + line.written, (size_t)(line.length - line.written));
        pop();
    }

    // Advanced whenever the dropped-lines notice is queued: every console then queues its banner
    // and phase again.
    uint32_t generation() const { return _generation; }

private:
    // The text, its "\r\n" and a NUL; where it goes; how much of it Serial has taken.
    struct Line
    {
        Output *output;
        NivaloLogSink sink;
        void *sinkContext;
        NivaloLogLevel level;
        uint16_t textLength;
        uint16_t length;
        uint16_t written;
        char text[LineCapacity + 3U];
    };

    __attribute__((format(printf, 3, 4))) static void formatNotice(char *output, size_t capacity, const char *pattern, ...)
    {
        va_list arguments;
        va_start(arguments, pattern);
        nivaloFormatLine(output, capacity, pattern, arguments);
        va_end(arguments);
    }

    void pop()
    {
        _head = (_head + 1U) % Capacity;
        _count--;
    }

    Line _lines[Capacity];
    size_t _head = 0U;
    size_t _count = 0U;
    // Lines dropped since the last notice, and where the last one was going.
    uint32_t _dropped = 0U;
    Output *_droppedOutput = NULL;
    NivaloLogSink _droppedSink = NULL;
    void *_droppedSinkContext = NULL;
    uint32_t _generation = 0U;
    // The port the provisioning CLI has, if any.
    Output *_cliPort = NULL;
};

#endif

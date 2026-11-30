#ifndef NIVALO_CONSOLE_QUEUE_H
#define NIVALO_CONSOLE_QUEUE_H

// The serial console's line queue and the CLI session that keeps it off the CLI's port, without
// Arduino so the host tests run them on one shared port (NivaloConsole.cpp is the device's use).
//
// - Reporting code only queues whole lines. drain() writes them: to Serial only what it accepts
//   at once (availableForWrite()), so nothing waits for the port or a USB host; to a sink or
//   another output whole lines, only when called synchronously (from loop()).
// - A provisioning CLI session on a port runs from the first CLI byte read there until QuietMs
//   pass with no CLI traffic and no reply owed. While it is active nothing of the console's is
//   written to that port: its lines are dropped and counted, and once the session is over the
//   number dropped is printed and every console queues its banner and phase again.
// - A CLI reply is one complete frame written in one call (writeReply()). It starts with a line
//   end when a console line or an earlier reply was left unfinished on that port; a reply the port
//   cuts short leaves the line open, so the next thing written there starts with a line end.
// - A full queue drops whole lines too.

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

// The provisioning CLI's session on one port. now is milliseconds (millis()).
class NivaloCliSession
{
public:
    static const uint32_t QuietMs = 3000U;

    // CLI traffic on port: a byte read, or a reply written.
    void touch(const void *port, uint32_t now)
    {
        _port = port;
        _last = now;
    }
    // Whether a reply is still to come on port (a CLI claim in progress): the session lasts at
    // least until it is written (and starts, if it was over).
    void owe(const void *port, bool owed, uint32_t now)
    {
        if (owed && !active(port, now)) touch(port, now);
        _owed = owed && _port == port;
    }
    bool active(const void *port, uint32_t now)
    {
        if (port == NULL || port != _port) return false;
        if (_owed || (uint32_t)(now - _last) < QuietMs) return true;
        _port = NULL;
        return false;
    }

private:
    const void *_port = NULL;
    uint32_t _last = 0U;
    bool _owed = false;
};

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

    // One line for output (or for sink, when set), with "\r\n" added.
    void push(Output *output, NivaloLogSink sink, void *sinkContext, NivaloLogLevel level, const char *text)
    {
        if (_count == Capacity)
        {
            dropped(output, sink, sinkContext);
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
    void drain(bool synchronous, Port &serial, Output *serialOutput, NivaloCliSession &session, uint32_t now)
    {
        while (_count > 0U)
        {
            Line &line = _lines[_head];
            if (line.sink == NULL && session.active(line.output, now))
            {
                // The CLI has this port: nothing of the console's goes there. A line already partly
                // written is ended by whatever is written there next.
                if (line.written > 0U) _openLine = line.output;
                dropped(line.output, NULL, NULL);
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
                    writeWhole(output, text, length);
                }
                continue;
            }
            const int room = serial.availableForWrite();
            if (room <= 0) return;
            if (line.written == 0U && _openLine == serialOutput)
            {
                // A reply (or a dropped line) was left unfinished here: end it first.
                static const uint8_t LineEnd[1] = {'\n'};
                if (serial.write(LineEnd, 1U) != 1U) return;
                _openLine = NULL;
                continue;
            }
            size_t count = (size_t)(line.length - line.written);
            if ((size_t)room < count) count = (size_t)room;
            const size_t taken = serial.write(reinterpret_cast<const uint8_t *>(line.text) + line.written, count);
            line.written = (uint16_t)(line.written + (taken < count ? taken : count));
            if (line.written < line.length) return;
            pop();
        }
        if (_dropped > 0U && (_droppedSink != NULL || !session.active(_droppedOutput, now)))
        {
            char notice[LineCapacity];
            formatNotice(notice, sizeof(notice), "console: %lu line%s dropped while the port was busy; current status follows",
                   (unsigned long)_dropped, _dropped == 1U ? "" : "s");
            _dropped = 0U;
            push(_droppedOutput, _droppedSink, _droppedSinkContext, NIVALO_LOG_WARNING, notice);
            _generation++;
        }
    }

    // One CLI reply on port, in one write call: frame[0] is spare for a line end, frame[1] to
    // frame[length - 1] the JSON and its '\n'. The session is touched first, so nothing of the
    // console's is written there until it is over. true when the port took all of it.
    bool writeReply(Output *port, NivaloCliSession &session, uint32_t now, char *frame, size_t length)
    {
        session.touch(port, now);
        bool lineEnd = false;
        if (_count > 0U)
        {
            Line &line = _lines[_head];
            if (line.sink == NULL && line.output == port && line.written > 0U)
            {
                // Cut short by the reply: the rest is dropped and counted.
                dropped(line.output, NULL, NULL);
                pop();
                lineEnd = true;
            }
        }
        if (_openLine == port)
        {
            _openLine = NULL;
            lineEnd = true;
        }
        frame[0] = '\n';
        const size_t skip = lineEnd ? 0U : 1U;
        const size_t total = length - skip;
        const size_t written = port->write(reinterpret_cast<const uint8_t *>(frame) + skip, total);
        if (written >= total) return true;
        // Cut short: nothing may continue it. Nothing written at all leaves an owed line end owed.
        if (written > 0U || lineEnd) _openLine = port;
        return false;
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

    // A whole line to another output, after the line end owed there. A line cut short leaves
    // the line open.
    void writeWhole(Output *output, const char *text, size_t length)
    {
        if (_openLine == output)
        {
            static const uint8_t LineEnd[1] = {'\n'};
            if (output->write(LineEnd, 1U) != 1U)
            {
                dropped(output, NULL, NULL);
                return;
            }
            _openLine = NULL;
        }
        const size_t written = output->write(reinterpret_cast<const uint8_t *>(text), length);
        if (written < length)
        {
            if (written > 0U) _openLine = output;
            dropped(output, NULL, NULL);
        }
    }

    void dropped(Output *output, NivaloLogSink sink, void *sinkContext)
    {
        _dropped++;
        _droppedOutput = output;
        _droppedSink = sink;
        _droppedSinkContext = sinkContext;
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
    // The port where a line was left unfinished, if any.
    Output *_openLine = NULL;
};

#endif

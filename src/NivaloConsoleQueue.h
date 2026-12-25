#ifndef NIVALO_CONSOLE_QUEUE_H
#define NIVALO_CONSOLE_QUEUE_H

// The serial console's line queue, without Arduino so the host tests run it on a port shared with
// CLI replies (NivaloConsole.cpp is the device's use).
//
// - Reporting code only queues lines. Each line is whole: at most MaxLineBytes with its "\r\n"
//   (a longer message becomes several lines), starting with "Nivalo ".
// - drain() writes a line to Serial in one write, and only once availableForWrite() can take all
//   of it; until then the line waits and drain() returns at once, so nothing waits for the port
//   or a USB host and no line is ever half written. Lines for a sink or another output go out
//   whole, only when drain() is called synchronously (from loop()).
// - A full queue drops its oldest line and counts it; once the queue drains, the number dropped
//   is queued and every console queues its banner and phase again.
// - Once a provisioning CLI request starts on a port (cliStarted()), nothing more of the
//   console's is written there until reboot. The CLI writes its replies itself, as before.
// - A port that takes less of a line than it said it would (or than the line, for another
//   output) breaks that contract: the console stops writing to it until reboot, with the rest
//   counted as dropped. Its cut line can then reach at most one CLI reply.
// - Fail closed: when a port must be silenced and the list of silenced ports is full, all
//   console output stops until reboot (every port, and sinks, which may write to one). Queues that
//   share one list (shareSilenced()) stop together.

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
    // Longest message, without its line ending; longer ones are cut.
    static const size_t LineCapacity = 224U;
    // The most a line takes on the port, "\r\n" included: what a UART's TX FIFO takes at once
    // (128 bytes; Serial on boards without native USB has no TX buffer by default). USB
    // Serial/JTAG takes 256.
    static const size_t MaxLineBytes = 128U;
    // Enough for a boot (banner, setup phases) or an OTA (accepted, three progress steps,
    // verified, selected) between two drains; about 1.8 KB.
    static const size_t Capacity = 12U;

    // A message for output (or for sink, when set): whole lines of at most MaxLineBytes with
    // "\r\n" added, the rest of a longer one after "Nivalo   ". Nothing is queued for the CLI's
    // port.
    void push(Output *output, NivaloLogSink sink, void *sinkContext, NivaloLogLevel level, const char *text)
    {
        if (ports().all || (sink == NULL && silenced(output))) return;
        static const char Continued[] = "Nivalo   ";
        const size_t room = MaxLineBytes - 2U;
        size_t length = strlen(text);
        if (length > LineCapacity - 1U) length = LineCapacity - 1U;
        size_t position = 0U;
        bool first = true;
        while (position < length)
        {
            const size_t prefix = first ? 0U : sizeof(Continued) - 1U;
            size_t take = length - position;
            if (take > room - prefix)
            {
                // At the last space that fits, when there is one past the first quarter.
                take = room - prefix;
                for (size_t space = take; space > take / 4U; --space)
                {
                    if (text[position + space] == ' ')
                    {
                        take = space;
                        break;
                    }
                }
            }
            Line &line = append(output, sink, sinkContext, level);
            memcpy(line.text, Continued, prefix);
            memcpy(line.text + prefix, text + position, take);
            line.textLength = (uint16_t)(prefix + take);
            line.text[line.textLength] = '\r';
            line.text[line.textLength + 1U] = '\n';
            line.text[line.textLength + 2U] = '\0';
            line.length = (uint16_t)(line.textLength + 2U);
            position += take;
            while (position < length && text[position] == ' ') ++position;
            first = false;
        }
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
            if (ports().all)
            {
                // Everything queued goes, and nothing is counted: there is nowhere to say so.
                _count = 0U;
                _dropped = 0U;
                return;
            }
            Line &line = _lines[_head];
            if (line.sink == NULL && silenced(line.output))
            {
                // Queued before the port was silenced.
                pop();
                continue;
            }
            if (line.sink != NULL || line.output != serialOutput)
            {
                if (!synchronous) return;
                // Taken off the queue first: the callee may queue lines or drain itself.
                char text[MaxLineBytes + 1U];
                memcpy(text, line.text, sizeof(text));
                const NivaloLogSink sink = line.sink;
                void *const sinkContext = line.sinkContext;
                Output *const output = line.output;
                const NivaloLogLevel level = line.level;
                const size_t textLength = line.textLength;
                const size_t length = line.length;
                pop();
                _written++;
                if (sink != NULL)
                {
                    text[textLength] = '\0';
                    sink(level, text, sinkContext);
                }
                else if (output != NULL && output->write(reinterpret_cast<const uint8_t *>(text), length) < length)
                {
                    cutShort(output);
                }
                continue;
            }
            // Whole or not at all: the line waits until the port can take all of it at once.
            const int room = serial.availableForWrite();
            if (room < 0 || (size_t)room < line.length) return;
            const size_t length = line.length;
            const size_t taken = serial.write(reinterpret_cast<const uint8_t *>(line.text), length);
            pop();
            _written++;
            if (taken < length) cutShort(serialOutput);
        }
        if (_dropped > 0U && !ports().all)
        {
            char notice[LineCapacity];
            formatNotice(notice, sizeof(notice), "console: %lu line%s dropped while the port was busy; current status follows",
                         (unsigned long)_dropped, _dropped == 1U ? "" : "s");
            _dropped = 0U;
            push(_droppedOutput, _droppedSink, _droppedSinkContext, NIVALO_LOG_WARNING, notice);
            _generation++;
        }
    }

    // A provisioning CLI request started on port: from now until reboot nothing of the console's is
    // written there.
    void cliStarted(Output *port) { silence(port); }

    // From now on this queue uses owner's list of silenced ports (owner keeps its own): a port either
    // silences is silenced in both, they count against one capacity, and when that is full both stop.
    // Before anything is queued.
    void shareSilenced(NivaloLineQueue &owner) { _sharedPorts = &owner.ports(); }

    // Advanced whenever the dropped-lines notice is queued: every console then queues its banner
    // and phase again.
    uint32_t generation() const { return _generation; }

    // Lines waiting, and lines written so far (to the port, another output or a sink).
    bool empty() const { return _count == 0U; }
    uint32_t written() const { return _written; }

private:
    // The text, its "\r\n" and a NUL, and where it goes.
    struct Line
    {
        Output *output;
        NivaloLogSink sink;
        void *sinkContext;
        NivaloLogLevel level;
        uint16_t textLength;
        uint16_t length;
        char text[MaxLineBytes + 1U];
    };

    __attribute__((format(printf, 3, 4))) static void formatNotice(char *output, size_t capacity, const char *pattern, ...)
    {
        va_list arguments;
        va_start(arguments, pattern);
        nivaloFormatLine(output, capacity, pattern, arguments);
        va_end(arguments);
    }

    // A new last line; a full queue drops (and counts) its oldest first.
    Line &append(Output *output, NivaloLogSink sink, void *sinkContext, NivaloLogLevel level)
    {
        if (_count == Capacity)
        {
            const Line &oldest = _lines[_head];
            _dropped++;
            _droppedOutput = oldest.output;
            _droppedSink = oldest.sink;
            _droppedSinkContext = oldest.sinkContext;
            pop();
        }
        Line &line = _lines[(_head + _count) % Capacity];
        line.output = output;
        line.sink = sink;
        line.sinkContext = sinkContext;
        line.level = level;
        _count++;
        return line;
    }

    void pop()
    {
        _head = (_head + 1U) % Capacity;
        _count--;
    }

    bool silenced(const Output *output) const
    {
        const SilencedPorts &list = ports();
        if (list.all) return true;
        for (size_t index = 0U; index < list.count; ++index)
            if (list.ports[index] == output) return true;
        return false;
    }
    void silence(Output *output)
    {
        if (output == NULL || silenced(output)) return;
        SilencedPorts &list = ports();
        if (list.count < SilencedCapacity)
            list.ports[list.count++] = output;
        else
            list.all = true;
    }
    // output took less of a line than it had room for: silenced until reboot, the line counted.
    void cutShort(Output *output)
    {
        silence(output);
        _dropped++;
        _droppedOutput = output;
        _droppedSink = NULL;
        _droppedSinkContext = NULL;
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
    uint32_t _written = 0U;
    // Ports the console no longer writes to: the provisioning CLI's, and any that cut a line short.
    // Serial, the CLI's port and another output are all there can be.
    static const size_t SilencedCapacity = 4U;
    struct SilencedPorts
    {
        Output *ports[SilencedCapacity] = {NULL, NULL, NULL, NULL};
        size_t count = 0U;
        // A port had to be silenced with the list full: no console output at all until reboot.
        bool all = false;
    };
    SilencedPorts &ports() { return _sharedPorts != NULL ? *_sharedPorts : _ownPorts; }
    const SilencedPorts &ports() const { return _sharedPorts != NULL ? *_sharedPorts : _ownPorts; }
    SilencedPorts _ownPorts;
    // Another queue's list (shareSilenced()), else NULL.
    SilencedPorts *_sharedPorts = NULL;
};

#endif

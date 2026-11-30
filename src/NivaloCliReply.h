#ifndef NIVALO_CLI_REPLY_H
#define NIVALO_CLI_REPLY_H

// One CLI reply (an NDJSON frame) on a port the serial console writes to as well. Arduino-free, so
// it is tested on the host.
//
// - A reply starts with a line end when one is owed: a console line was partly written on that
//   port, or an earlier reply there was cut short.
// - It is written within a short budget. The deadline is checked after every write call, whatever
//   that call accepted.
// - A reply that cannot be finished leaves its line open: the next thing written on that port (the
//   next reply, or a console line) starts with the line end, so nothing ever continues it.

#include <stddef.h>
#include <stdint.h>

// The port with an unfinished line, if any.
class NivaloOpenLine
{
public:
    void leave(const void *port) { _port = port; }
    bool open(const void *port) const { return port != NULL && _port == port; }
    // true once for port when a line was left open there; the caller then writes the line end.
    bool take(const void *port)
    {
        if (!open(port)) return false;
        _port = NULL;
        return true;
    }

private:
    const void *_port = NULL;
};

namespace NivaloCliReply
{
// frame[0] is a spare byte for the line end, frame[1..length-1] the JSON and its '\n'. identity
// names the port for openLine. Port::write(const uint8_t *, size_t) returns what it took;
// Clock::now() is milliseconds and Clock::wait() waits about one. true when the reply went out
// whole.
template <typename Port, typename Clock>
bool write(Port &port, const void *identity, NivaloOpenLine &openLine, bool lineEnd, char *frame, size_t length,
           Clock &clock, uint32_t budgetMs)
{
    if (openLine.take(identity)) lineEnd = true;
    frame[0] = '\n';
    const size_t skip = lineEnd ? 0U : 1U;
    const uint8_t *bytes = reinterpret_cast<const uint8_t *>(frame) + skip;
    const size_t total = length - skip;
    const uint32_t started = clock.now();
    size_t sent = 0U;
    while (sent < total)
    {
        const size_t written = port.write(bytes + sent, total - sent);
        sent += written < total - sent ? written : total - sent;
        if (sent >= total || (uint32_t)(clock.now() - started) >= budgetMs) break;
        if (written == 0U) clock.wait();
    }
    if (sent < total)
    {
        // Also when nothing went out: a line end owed before this reply is still owed.
        openLine.leave(identity);
        return false;
    }
    return true;
}
} // namespace NivaloCliReply

#endif

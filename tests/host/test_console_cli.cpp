// The serial console and CLI replies on one shared, backpressured port (NivaloConsoleQueue.h), as
// on a board whose console and provisioning CLI both use Serial: the console only ever writes
// whole lines of at most 128 bytes, one write each, so no console byte can precede a reply on the
// same line; once a CLI request starts, nothing more of the console's reaches the port, and the
// replies (written as main writes them) are whole frames on lines of their own.

#include "NivaloConsoleQueue.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace
{
void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

// availableForWrite() is room: what the port takes now. A console write takes at most that much
// (more is lost, as on a full buffer), and at most accepts: a port that takes less than it
// advertises. Room comes back as the host reads. A reply, written as main writes it, takes
// everything: the CLI is reading.
class SharedPort
{
public:
    std::string bytes;
    size_t room = 128U;
    size_t accepts = SIZE_MAX;
    bool replying = false;
    std::vector<std::string> consoleWrites;
    bool shortConsoleWrite = false;

    int availableForWrite() const { return (int)room; }
    size_t write(const uint8_t *data, size_t length)
    {
        const size_t taken = replying ? length : std::min(std::min(length, room), accepts);
        if (!replying)
        {
            room -= taken;
            consoleWrites.push_back(std::string(reinterpret_cast<const char *>(data), length));
            if (taken < length) shortConsoleWrite = true;
        }
        bytes.append(reinterpret_cast<const char *>(data), taken);
        return taken;
    }
};

typedef NivaloLineQueue<SharedPort> Queue;

// A reply as main writes it: serializeJson() to the port (a write per piece), then '\n'.
std::string reply(SharedPort &port, unsigned number)
{
    const std::string json = "{\"schema\":\"nivalo.cli.identify.v1\",\"requestId\":\"r" + std::to_string(number) +
                             "\",\"ok\":true}";
    port.replying = true;
    for (size_t index = 0U; index < json.size(); index += 5U)
        port.write(reinterpret_cast<const uint8_t *>(json.data()) + index, std::min<size_t>(5U, json.size() - index));
    const uint8_t lineEnd = '\n';
    port.write(&lineEnd, 1U);
    port.replying = false;
    return json;
}

// Every console write was one whole line, taken whole.
void checkConsoleWrites(const SharedPort &port, const std::string &context)
{
    require(!port.shortConsoleWrite, context + ": a console line was written into less room than it needs");
    for (size_t index = 0U; index < port.consoleWrites.size(); ++index)
    {
        const std::string &line = port.consoleWrites[index];
        require(line.size() <= Queue::MaxLineBytes && line.compare(0U, 7U, "Nivalo ") == 0 &&
                    line.compare(line.size() - 2U, 2U, "\r\n") == 0 &&
                    line.find('\n') == line.size() - 1U,
                context + ": a console write that is not one whole line: " + line);
    }
}

// The port holds whole console lines, then (from the first reply on) only whole frames, each on a
// line of its own: no console byte precedes a reply on its line.
void checkStream(const std::string &bytes, const std::vector<std::string> &frames, const std::string &context)
{
    const size_t first = frames.empty() ? std::string::npos : bytes.find(frames[0]);
    const std::string console = bytes.substr(0U, first);
    size_t start = 0U;
    while (start < console.size())
    {
        const size_t end = console.find('\n', start);
        require(end != std::string::npos, context + ": console bytes precede a reply on its line");
        const std::string text = console.substr(start, end - start);
        require(text.compare(0U, 7U, "Nivalo ") == 0 && text[text.size() - 1U] == '\r',
                context + ": not a whole console line: " + text);
        start = end + 1U;
    }
    std::string expected;
    for (size_t index = 0U; index < frames.size(); ++index) expected += frames[index] + "\n";
    require(first == std::string::npos ? frames.empty() : bytes.substr(first) == expected,
            context + ": the replies are not whole frames on lines of their own");
}

void wholeLinesOnly()
{
    Queue queue;
    SharedPort port;
    // A slow port: the line waits until all of it fits, then goes out in one write.
    port.room = 10U;
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo first line");
    queue.drain(true, port, &port);
    queue.drain(false, port, &port);
    require(port.bytes.empty(), "a line was written into less room than it needs");
    port.room = 128U;
    queue.drain(false, port, &port);
    require(port.bytes == "Nivalo first line\r\n", "the line did not go out once it fitted");
    // A long message becomes whole lines that each fit a 128-byte UART FIFO.
    const std::string words = "Nivalo " + std::string(60U, 'x') + " " + std::string(60U, 'y') + " " + std::string(60U, 'z');
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, words.c_str());
    for (int pass = 0; pass < 10; ++pass)
    {
        port.room = 128U;
        queue.drain(false, port, &port);
    }
    // The first line, then the message at its spaces: three lines.
    require(port.consoleWrites.size() == 4U, "a long message was not split into whole lines");
    checkConsoleWrites(port, "long message");
}

void cliKeepsThePort()
{
    Queue queue;
    SharedPort port;
    std::vector<std::string> frames;
    // Lines waiting for a full port when the CLI's request starts.
    port.room = 5U;
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo a line that does not fit yet");
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo queued behind it");
    queue.drain(true, port, &port);
    queue.cliStarted(&port);
    port.room = 256U;
    frames.push_back(reply(port, 1U));
    for (int pass = 0; pass < 50; ++pass)
    {
        queue.push(&port, NULL, NULL, pass % 2 == 0 ? NIVALO_LOG_INFO : NIVALO_LOG_ERROR, "Nivalo later");
        queue.drain(pass % 3 == 0, port, &port);
        if (pass % 10 == 0) frames.push_back(reply(port, 2U + (unsigned)pass));
    }
    // A full queue's notice does not reach it either.
    for (int pass = 0; pass < 30; ++pass) queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo more");
    for (int pass = 0; pass < 5; ++pass) queue.drain(true, port, &port);
    require(port.consoleWrites.empty(), "the console wrote to the CLI's port");
    checkStream(port.bytes, frames, "CLI");
}

void otherOutputAndOtherPorts()
{
    // The CLI's port as the console's other output (whole lines from loop()).
    Queue queue;
    SharedPort cli, serial;
    std::vector<std::string> frames;
    int sinkLines = 0;
    struct Sink
    {
        static void deliver(NivaloLogLevel, const char *, void *context) { ++*static_cast<int *>(context); }
    };
    queue.push(&cli, NULL, NULL, NIVALO_LOG_INFO, "Nivalo before the request");
    queue.drain(true, serial, &serial);
    queue.push(&cli, NULL, NULL, NIVALO_LOG_INFO, "Nivalo queued");
    queue.cliStarted(&cli);
    const size_t writes = cli.consoleWrites.size();
    frames.push_back(reply(cli, 1U));
    queue.push(&cli, NULL, NULL, NIVALO_LOG_INFO, "Nivalo after");
    queue.push(&serial, NULL, NULL, NIVALO_LOG_INFO, "Nivalo on Serial");
    queue.push(NULL, Sink::deliver, &sinkLines, NIVALO_LOG_INFO, "Nivalo to the sink");
    for (int pass = 0; pass < 10; ++pass) queue.drain(true, serial, &serial);
    require(cli.consoleWrites.size() == writes, "the console wrote to the CLI's port");
    checkStream(cli.bytes, frames, "other output");
    require(serial.bytes == "Nivalo on Serial\r\n" && sinkLines == 1, "another port or the sink was held up");
}

// A port that takes less of a line than it advertised: the console writes nothing more there, so
// its cut line reaches at most the next reply, and every reply after that is a whole frame on a
// line of its own. On Serial and as another output.
void shortWriteSilencesThePort()
{
    for (int asSerial = 0; asSerial < 2; ++asSerial)
    {
        Queue queue;
        SharedPort port, other;
        SharedPort &serial = asSerial != 0 ? port : other;
        const std::string context = asSerial != 0 ? "short write on Serial" : "short write on another output";
        port.accepts = 11U;
        queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo boot");
        queue.drain(true, serial, &serial);
        require(port.bytes == "Nivalo boot" && port.consoleWrites.size() == 1U, context + ": test setup");
        port.accepts = SIZE_MAX;
        for (int pass = 0; pass < 40; ++pass)
        {
            queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo after the short write");
            queue.drain(pass % 2 == 0, serial, &serial);
        }
        require(port.consoleWrites.size() == 1U, context + ": the console wrote again after a short write");
        const std::string first = reply(port, 1U);
        const std::string second = reply(port, 2U);
        const std::string third = reply(port, 3U);
        require(port.bytes == "Nivalo boot" + first + "\n" + second + "\n" + third + "\n",
                context + ": more than the next reply was affected");
    }
}

// The list of silenced ports full, then a fifth port that must be silenced (a CLI request on it,
// or a short write as another output): no console output at all from then on, to any port or
// sink.
void fullSilencedListFailsClosed()
{
    struct Sink
    {
        static void deliver(NivaloLogLevel, const char *, void *context) { ++*static_cast<int *>(context); }
    };
    for (int viaCli = 0; viaCli < 2; ++viaCli)
    {
        const std::string context = viaCli != 0 ? "fifth CLI port" : "fifth port cut short";
        Queue queue;
        SharedPort taken[4], fifth, serial, other;
        int sinkLines = 0;
        for (int index = 0; index < 4; ++index) queue.cliStarted(&taken[index]);
        // The list is full, and the console still writes elsewhere.
        queue.push(&serial, NULL, NULL, NIVALO_LOG_INFO, "Nivalo on Serial");
        queue.push(&other, NULL, NULL, NIVALO_LOG_INFO, "Nivalo on another output");
        queue.push(NULL, Sink::deliver, &sinkLines, NIVALO_LOG_INFO, "Nivalo to the sink");
        queue.drain(true, serial, &serial);
        require(serial.consoleWrites.size() == 1U && other.consoleWrites.size() == 1U && sinkLines == 1,
                context + ": test setup");
        // Lines still queued when it happens never go out either.
        if (viaCli != 0)
        {
            queue.push(NULL, Sink::deliver, &sinkLines, NIVALO_LOG_INFO, "Nivalo queued for the sink");
            queue.cliStarted(&fifth);
        }
        else
        {
            fifth.accepts = 3U;
            queue.push(&fifth, NULL, NULL, NIVALO_LOG_INFO, "Nivalo cut");
            queue.push(NULL, Sink::deliver, &sinkLines, NIVALO_LOG_INFO, "Nivalo queued for the sink");
            queue.drain(true, serial, &serial);
            require(fifth.consoleWrites.size() == 1U && fifth.shortConsoleWrite, context + ": test setup");
            fifth.accepts = SIZE_MAX;
        }
        const size_t writes[3] = {serial.consoleWrites.size(), other.consoleWrites.size(), fifth.consoleWrites.size()};
        for (int pass = 0; pass < 20; ++pass)
        {
            queue.push(&serial, NULL, NULL, NIVALO_LOG_INFO, "Nivalo later on Serial");
            queue.push(&other, NULL, NULL, NIVALO_LOG_INFO, "Nivalo later on another output");
            queue.push(&fifth, NULL, NULL, NIVALO_LOG_INFO, "Nivalo later on the fifth port");
            queue.push(NULL, Sink::deliver, &sinkLines, NIVALO_LOG_INFO, "Nivalo later to the sink");
            queue.push(&taken[0], NULL, NULL, NIVALO_LOG_INFO, "Nivalo later on a silenced port");
            queue.drain(pass % 2 == 0, serial, &serial);
        }
        require(serial.consoleWrites.size() == writes[0] && other.consoleWrites.size() == writes[1] &&
                    fifth.consoleWrites.size() == writes[2] && sinkLines == 1 && taken[0].consoleWrites.empty(),
                context + ": console output went on with the silenced-port list full");
    }
}

// A port that drains slowly (a UART FIFO, or a USB host reading in bursts), random console
// traffic of any length, a CLI request at a random point, then more of both.
void randomInterleavings()
{
    unsigned shortRuns = 0U;
    for (uint32_t run = 0U; run < 1000U; ++run)
    {
        uint32_t seed = run * 2654435761U + 1U;
        struct
        {
            uint32_t *seed;
            uint32_t operator()(uint32_t bound)
            {
                *seed = *seed * 1103515245U + 12345U;
                return (*seed >> 8) % bound;
            }
        } random = {&seed};
        Queue queue;
        SharedPort port;
        std::vector<std::string> frames;
        const size_t capacity = run % 2U == 0U ? 128U : 256U;
        // Every third run, from a random step on, a port that takes less than it advertises.
        const uint32_t liesAt = run % 3U == 2U ? random(400U) : 400U;
        size_t shortAt = std::string::npos, writesAtShort = 0U;
        const std::string filler = "abcdefghijklmnopqrstuvwxyz0123456789  -_.:|";
        const uint32_t startAt = random(300U);
        size_t writes = 0U;
        port.room = random((uint32_t)capacity + 1U);
        for (uint32_t step = 0U; step < 400U; ++step)
        {
            if (step == startAt)
            {
                queue.cliStarted(&port);
                writes = port.consoleWrites.size();
            }
            if (step > startAt && random(10U) == 0U) frames.push_back(reply(port, step));
            if (random(3U) == 0U)
            {
                std::string text = "Nivalo ";
                const uint32_t length = random(240U);
                for (uint32_t index = 0U; index < length; ++index) text += filler[random((uint32_t)filler.size())];
                queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, text.c_str());
            }
            port.room = std::min(capacity, port.room + random(40U));
            port.accepts = step >= liesAt ? random(130U) : SIZE_MAX;
            queue.drain(random(2U) == 0U, port, &port);
            require(step < startAt || port.consoleWrites.size() == writes, "the console wrote to the CLI's port");
            if (shortAt == std::string::npos && port.shortConsoleWrite)
            {
                shortAt = port.bytes.size();
                writesAtShort = port.consoleWrites.size();
            }
            require(shortAt == std::string::npos || port.consoleWrites.size() == writesAtShort,
                    "the console wrote again after a short write");
        }
        const std::string context = "random run " + std::to_string(run);
        if (shortAt == std::string::npos)
        {
            checkConsoleWrites(port, context);
            checkStream(port.bytes, frames, context);
        }
        else
        {
            ++shortRuns;
            // Up to the cut line, whole console lines; from the line end after it, whole frames.
            const size_t end = port.bytes.find('\n', shortAt);
            const std::string after = end == std::string::npos ? std::string() : port.bytes.substr(end + 1U);
            std::string expected;
            for (size_t index = 0U; index < frames.size(); ++index)
                if (port.bytes.find(frames[index]) > end || end == std::string::npos) expected += frames[index] + "\n";
            require(end == std::string::npos ? frames.empty() || port.bytes.find(frames[0]) < shortAt : after == expected,
                    context + ": more than the next reply was affected by a short write");
        }
    }
    require(shortRuns >= 100U, "test setup: too few runs with a short write");
}
} // namespace

int main()
{
    wholeLinesOnly();
    cliKeepsThePort();
    otherOutputAndOtherPorts();
    shortWriteSilencesThePort();
    fullSilencedListFailsClosed();
    randomInterleavings();
    std::cout << "console and CLI on one port: whole lines, frames whole and alone\n";
    return 0;
}

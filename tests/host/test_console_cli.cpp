// The serial console and CLI replies on one shared port (NivaloConsoleQueue.h), as on a board
// whose console and provisioning CLI both use Serial: before a CLI request the console writes as
// before; once one starts, a line already partly written is finished, nothing more of the
// console's is ever written to that port, and the replies (written as main writes them) are
// whole frames on lines of their own.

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

// availableForWrite() is room (what the port takes without waiting); a write takes everything,
// as a write that may wait does when the host is reading. Console writes are told apart from
// reply writes by replying.
class SharedPort
{
public:
    std::string bytes;
    size_t room = 64U;
    bool replying = false;
    size_t consoleWrites = 0U;

    int availableForWrite() const { return (int)room; }
    size_t write(const uint8_t *data, size_t length)
    {
        if (!replying) consoleWrites++;
        bytes.append(reinterpret_cast<const char *>(data), length);
        return length;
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

std::string line(const char *text) { return std::string(text) + "\r\n"; }

// The port holds complete console lines, then (from the first reply on) only whole frames, each
// on a line of its own.
void checkStream(const std::string &bytes, const std::vector<std::string> &frames, const std::string &context)
{
    const size_t first = frames.empty() ? std::string::npos : bytes.find(frames[0]);
    const std::string console = bytes.substr(0U, first);
    size_t start = 0U;
    while (start < console.size())
    {
        const size_t end = console.find('\n', start);
        require(end != std::string::npos, context + ": a console line is left unfinished before a reply");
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

void beforeCliAsBefore()
{
    Queue queue;
    SharedPort port;
    port.room = 7U;
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo first");
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo second line");
    for (int pass = 0; pass < 20; ++pass) queue.drain(false, port, &port);
    require(port.bytes == line("Nivalo first") + line("Nivalo second line"), "lines changed before any CLI request");
}

void cliKeepsThePort()
{
    Queue queue;
    SharedPort port;
    std::vector<std::string> frames;
    // A line partly written (the host is not reading) when the CLI's request starts.
    port.room = 10U;
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo a long line that does not fit at once");
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo queued behind it");
    queue.drain(true, port, &port);
    require(port.bytes.size() == 10U, "test setup: partial line");
    queue.cliStarted(&port, port, &port);
    require(port.bytes == line("Nivalo a long line that does not fit at once"), "the started line was not finished");
    const size_t writes = port.consoleWrites;
    port.room = 64U;
    frames.push_back(reply(port, 1U));
    // Nothing more of the console's, whatever is queued or drained, synchronously or not.
    for (int pass = 0; pass < 50; ++pass)
    {
        queue.push(&port, NULL, NULL, pass % 2 == 0 ? NIVALO_LOG_INFO : NIVALO_LOG_ERROR, "Nivalo later");
        queue.drain(pass % 3 == 0, port, &port);
        if (pass % 10 == 0) frames.push_back(reply(port, 2U + (unsigned)pass));
    }
    // A full queue's notice does not reach it either.
    for (int pass = 0; pass < 20; ++pass) queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo more");
    for (int pass = 0; pass < 5; ++pass) queue.drain(true, port, &port);
    queue.cliStarted(&port, port, &port);
    require(port.consoleWrites == writes, "the console wrote to the CLI's port");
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
    queue.cliStarted(&cli, serial, &serial);
    const size_t writes = cli.consoleWrites;
    frames.push_back(reply(cli, 1U));
    queue.push(&cli, NULL, NULL, NIVALO_LOG_INFO, "Nivalo after");
    queue.push(&serial, NULL, NULL, NIVALO_LOG_INFO, "Nivalo on Serial");
    queue.push(NULL, Sink::deliver, &sinkLines, NIVALO_LOG_INFO, "Nivalo to the sink");
    for (int pass = 0; pass < 10; ++pass) queue.drain(true, serial, &serial);
    require(cli.consoleWrites == writes, "the console wrote to the CLI's port");
    checkStream(cli.bytes, frames, "other output");
    require(serial.bytes == line("Nivalo on Serial") && sinkLines == 1, "another port or the sink was held up");
}

// Random console traffic with a port that takes a random amount at once, then a CLI request at
// a random point, then more of both.
void randomInterleavings()
{
    for (uint32_t run = 0U; run < 500U; ++run)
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
        const std::string filler = "abcdefghijklmnopqrstuvwxyz0123456789 -_.:|";
        const uint32_t startAt = random(200U);
        size_t writes = 0U;
        for (uint32_t step = 0U; step < 400U; ++step)
        {
            if (step == startAt)
            {
                queue.cliStarted(&port, port, &port);
                writes = port.consoleWrites;
            }
            if (step > startAt && random(10U) == 0U) frames.push_back(reply(port, step));
            if (random(3U) == 0U)
            {
                std::string text = "Nivalo ";
                const uint32_t length = random(230U);
                for (uint32_t index = 0U; index < length; ++index) text += filler[random((uint32_t)filler.size())];
                queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, text.c_str());
            }
            port.room = random(80U);
            queue.drain(random(2U) == 0U, port, &port);
            require(step < startAt || port.consoleWrites == writes, "the console wrote to the CLI's port");
        }
        checkStream(port.bytes, frames, "random run " + std::to_string(run));
    }
}
} // namespace

int main()
{
    beforeCliAsBefore();
    cliKeepsThePort();
    otherOutputAndOtherPorts();
    randomInterleavings();
    std::cout << "console and CLI on one port: frames whole and alone\n";
    return 0;
}

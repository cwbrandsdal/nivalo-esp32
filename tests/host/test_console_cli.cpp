// The serial console and CLI replies on one shared port (NivaloConsoleQueue.h), as on a board
// whose console and provisioning CLI both use Serial: while a CLI session is active on the port the
// console writes nothing to it, every reply is one complete frame on a line of its own, nothing
// ever continues a frame or a line cut short, and outside a session lines go out as before.

#include "NivaloConsoleQueue.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <set>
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

// The port: availableForWrite() is room; a write takes at most what is left of take (a host that
// stops reading). Console writes are told apart from reply writes by replying.
class SharedPort
{
public:
    std::string bytes;
    size_t room = 64U;
    size_t take = SIZE_MAX;
    bool replying = false;
    size_t consoleWrites = 0U;

    int availableForWrite() const { return (int)std::min(room, take); }
    size_t write(const uint8_t *data, size_t length)
    {
        if (!replying) consoleWrites++;
        const size_t taken = std::min(length, take);
        if (take != SIZE_MAX) take -= taken;
        bytes.append(reinterpret_cast<const char *>(data), taken);
        return taken;
    }
};

typedef NivaloLineQueue<SharedPort> Queue;
const uint32_t Quiet = NivaloCliSession::QuietMs;

struct Replies
{
    // The JSON of each reply written whole, and the part written of each reply cut short.
    std::set<std::string> whole;
    std::set<std::string> cut;
    unsigned next = 0U;
};

// One reply as provisioning writes it: frame[0] spare, the JSON, '\n'. Returns whether it went
// out whole, and records what reached the port.
bool reply(Queue &queue, NivaloCliSession &session, SharedPort &port, uint32_t now, Replies &replies)
{
    const std::string json = "{\"schema\":\"nivalo.cli.identify.v1\",\"requestId\":\"r" + std::to_string(replies.next++) +
                             "\",\"ok\":true}";
    std::vector<char> frame(json.size() + 2U);
    std::copy(json.begin(), json.end(), frame.begin() + 1);
    frame[json.size() + 1U] = '\n';
    const size_t before = port.bytes.size();
    port.replying = true;
    const bool whole = queue.writeReply(&port, session, now, frame.data(), frame.size());
    port.replying = false;
    std::string sent = port.bytes.substr(before);
    if (!sent.empty() && sent[0] == '\n') sent.erase(0U, 1U);
    if (whole)
    {
        require(sent == json + "\n", "a reply reported whole did not go out whole");
        replies.whole.insert(json);
    }
    else if (!sent.empty())
        replies.cut.insert(sent);
    return whole;
}

std::string line(const char *text) { return std::string(text) + "\r\n"; }

// Every line on the port is a console line (or the start of one cut short), a reply written whole
// and ended by its '\n', or the part of a reply that was cut short; nothing else shares a frame's
// line, and nothing continues it.
void checkStream(const std::string &bytes, const Replies &replies, const std::string &context)
{
    static const std::string Prefix = "Nivalo ";
    size_t start = 0U;
    for (;;)
    {
        const size_t end = bytes.find('\n', start);
        std::string text = bytes.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!text.empty() && text[text.size() - 1U] == '\r') text.erase(text.size() - 1U);
        // Console lines here never hold a brace; any part of a frame does.
        if (text.find('{') != std::string::npos)
        {
            require(text[0] == '{', context + ": console text shares a frame's line: " + text);
            const bool whole = replies.whole.count(text) > 0U;
            require(whole || replies.cut.count(text) > 0U, context + ": a frame was broken or continued: " + text);
            require(!whole || end != std::string::npos, context + ": a whole frame without its line end");
        }
        else if (!text.empty())
        {
            const bool console = text.compare(0U, Prefix.size(), Prefix) == 0 ||
                                 Prefix.compare(0U, text.size(), text) == 0;
            require(console, context + ": a line that is neither a console line nor a frame: " + text);
        }
        if (end == std::string::npos) break;
        start = end + 1U;
    }
}

void outsideSessionAsBefore()
{
    Queue queue;
    NivaloCliSession session;
    SharedPort port;
    port.room = 7U;
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo first");
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo second line");
    for (int pass = 0; pass < 20; ++pass) queue.drain(false, port, &port, session, 0U);
    require(port.bytes == line("Nivalo first") + line("Nivalo second line"), "lines changed outside a session");
}

void sessionKeepsConsoleOff()
{
    Queue queue;
    NivaloCliSession session;
    SharedPort port;
    Replies replies;
    // A line partly written when the CLI's first frame arrives.
    port.room = 10U;
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo a long line that does not fit at once");
    queue.drain(true, port, &port, session, 0U);
    require(port.bytes.size() == 10U, "test setup: partial line");
    session.touch(&port, 100U);
    port.room = 64U;
    const size_t writes = port.consoleWrites;
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo during the session");
    queue.drain(true, port, &port, session, 150U);
    queue.drain(false, port, &port, session, 160U);
    require(port.consoleWrites == writes, "the console wrote to the port during the CLI session");
    require(reply(queue, session, port, 200U, replies), "reply not written");
    require(port.bytes.substr(10U, 1U) == "\n", "the cut line was not ended before the reply");
    queue.push(&port, NULL, NULL, NIVALO_LOG_WARNING, "Nivalo between replies");
    queue.drain(true, port, &port, session, 300U);
    require(reply(queue, session, port, 400U, replies), "second reply not written");
    queue.drain(true, port, &port, session, 400U + Quiet - 1U);
    require(port.consoleWrites == writes, "the console wrote to the port during the CLI session");
    const uint32_t generation = queue.generation();
    for (int pass = 0; pass < 20; ++pass) queue.drain(true, port, &port, session, 400U + Quiet);
    require(port.consoleWrites > writes, "nothing printed after the session");
    require(queue.generation() == generation + 1U, "the status is not printed again after the session");
    require(port.bytes.size() >= 2U && port.bytes.compare(port.bytes.size() - 2U, 2U, "\r\n") == 0,
            "the line after the session is not complete");
    checkStream(port.bytes, replies, "session");
}

void cutReplyIsNeverContinued()
{
    Queue queue;
    NivaloCliSession session;
    SharedPort port;
    Replies replies;
    // The host stops reading 7 bytes into a reply.
    port.take = 7U;
    require(!reply(queue, session, port, 0U, replies), "a cut reply reported whole");
    port.take = SIZE_MAX;
    // The next reply starts on a line of its own.
    require(reply(queue, session, port, 10U, replies), "reply after a cut one");
    // A reply cut short, then the session ends: the console's next line starts on a new line.
    port.take = 5U;
    require(!reply(queue, session, port, 20U, replies), "a cut reply reported whole");
    port.take = SIZE_MAX;
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo after the session");
    for (int pass = 0; pass < 20; ++pass) queue.drain(true, port, &port, session, 20U + Quiet);
    require(port.bytes.find("\nNivalo after the session\r\n") != std::string::npos, "a cut reply was continued");
    checkStream(port.bytes, replies, "cut reply");
}

void owedReplyKeepsSession()
{
    Queue queue;
    NivaloCliSession session;
    SharedPort port;
    Replies replies;
    session.touch(&port, 0U);
    // A CLI claim: its reply comes long after the request.
    session.owe(&port, true, 0U);
    queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, "Nivalo claiming");
    queue.drain(true, port, &port, session, 5U * Quiet);
    require(port.consoleWrites == 0U, "the console wrote while a CLI reply was owed");
    require(reply(queue, session, port, 5U * Quiet, replies), "claim reply");
    session.owe(&port, false, 5U * Quiet);
    queue.drain(true, port, &port, session, 6U * Quiet - 1U);
    require(port.consoleWrites == 0U, "the console wrote right after the owed reply");
    for (int pass = 0; pass < 20; ++pass) queue.drain(true, port, &port, session, 6U * Quiet);
    require(port.consoleWrites > 0U, "nothing printed after the session");
    checkStream(port.bytes, replies, "owed reply");
}

void otherPortsUnaffected()
{
    Queue queue;
    NivaloCliSession session;
    SharedPort cli, serial;
    session.touch(&cli, 0U);
    queue.push(&serial, NULL, NULL, NIVALO_LOG_INFO, "Nivalo on another port");
    for (int pass = 0; pass < 5; ++pass) queue.drain(false, serial, &serial, session, 1U);
    require(serial.bytes == line("Nivalo on another port"), "a session on one port held up another");
    require(cli.bytes.empty(), "wrote to the CLI port");
}

// Random interleavings: console lines, drains (from loop() and from an OTA loop), CLI bytes,
// replies the host stops reading part way, owed replies and quiet gaps. The console writes go to
// the port as Serial (never waited on) or as another output (whole lines from loop()).
void randomInterleavings(bool asSerial)
{
    Queue queue;
    NivaloCliSession session;
    SharedPort port, unused;
    SharedPort &serial = asSerial ? port : unused;
    Replies replies;
    uint32_t seed = asSerial ? 12345U : 54321U;
    struct
    {
        uint32_t *seed;
        uint32_t operator()(uint32_t bound)
        {
            *seed = *seed * 1103515245U + 12345U;
            return (*seed >> 8) % bound;
        }
    } random = {&seed};
    uint32_t now = 0U, lastTraffic = 0U;
    bool started = false, owed = false;
    const std::string filler = "abcdefghijklmnopqrstuvwxyz0123456789 -_.:|";
    for (int step = 0; step < 40000; ++step)
    {
        now += random(600U);
        const bool modelActive = started && (owed || (uint32_t)(now - lastTraffic) < Quiet);
        switch (random(11U))
        {
        case 0:
        case 1:
        case 2:
        case 3:
        {
            std::string text = "Nivalo ";
            const uint32_t length = random(230U);
            for (uint32_t index = 0U; index < length; ++index) text += filler[random((uint32_t)filler.size())];
            queue.push(&port, NULL, NULL, NIVALO_LOG_INFO, text.c_str());
            break;
        }
        case 4:
        case 5:
        {
            serial.room = random(80U);
            const size_t writes = port.consoleWrites;
            queue.drain(random(2U) == 0U, serial, &serial, session, now);
            require(!modelActive || port.consoleWrites == writes, "the console wrote during a CLI session");
            break;
        }
        case 6:
            session.touch(&port, now);
            started = true;
            lastTraffic = now;
            break;
        case 7:
            port.take = random(4U) == 0U ? random(40U) : SIZE_MAX;
            reply(queue, session, port, now, replies);
            port.take = SIZE_MAX;
            started = true;
            lastTraffic = now;
            break;
        case 8:
        {
            const bool next = random(3U) == 0U;
            if (next && !modelActive)
            {
                started = true;
                lastTraffic = now;
            }
            owed = next;
            session.owe(&port, next, now);
            break;
        }
        case 9:
            // The host stops reading the console for a while.
            port.take = random(2U) == 0U ? 0U : random(30U);
            serial.room = 64U;
            {
                const size_t writes = port.consoleWrites;
                queue.drain(true, serial, &serial, session, now);
                require(!modelActive || port.consoleWrites == writes, "the console wrote during a CLI session");
            }
            port.take = SIZE_MAX;
            break;
        default:
            now += Quiet + random(1000U);
            break;
        }
    }
    // Whatever is left goes out once the session is over, as complete lines.
    owed = false;
    session.owe(&port, false, now);
    now += Quiet;
    serial.room = 64U;
    for (int pass = 0; pass < 200; ++pass) queue.drain(true, serial, &serial, session, now);
    require(port.bytes.size() >= 2U && port.bytes.compare(port.bytes.size() - 2U, 2U, "\r\n") == 0,
            "the console did not finish on a complete line");
    require(!replies.whole.empty() && !replies.cut.empty(), "test setup: replies whole and cut");
    checkStream(port.bytes, replies, asSerial ? "random, Serial" : "random, other output");
}
} // namespace

int main()
{
    outsideSessionAsBefore();
    sessionKeepsConsoleOff();
    cutReplyIsNeverContinued();
    owedReplyKeepsSession();
    otherPortsUnaffected();
    randomInterleavings(true);
    randomInterleavings(false);
    std::cout << "console and CLI on one port: frames whole and alone\n";
    return 0;
}

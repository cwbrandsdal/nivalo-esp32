// CLI replies on a port that cuts writes short (NivaloCliReply.h), as USB Serial/JTAG does while the
// host is not reading: a cut reply costs only itself. The next reply is a line of its own that the
// CLI parses, every line the CLI parses is a reply exactly as sent, and nothing of the console's
// (NivaloConsoleQueue.h) gets onto a reply's line.

#include "NivaloCliReply.h"
#include "NivaloConsoleQueue.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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

size_t addRoom(size_t room, size_t more) { return room > SIZE_MAX - more ? SIZE_MAX : room + more; }

// The board's side of a USB Serial/JTAG port. A write takes what fits in the TX buffer (room) and
// loses the rest, as HWCDC::write() does once it has waited 100 ms; the host reading makes room.
// While the board goes on writing, the host may read a burst after every few write calls
// (readBurst after each readEvery-th), so a reply written a piece per call can lose a piece from
// its middle.
class UsbPort
{
public:
    std::string wire;
    size_t room = SIZE_MAX;
    size_t readEvery = 0U, readBurst = 0U;
    size_t lost = 0U;
    bool replying = false;
    size_t consoleWrites = 0U;

    int availableForWrite() const { return room > 4096U ? 4096 : (int)room; }
    size_t write(const uint8_t *data, size_t length)
    {
        const size_t taken = std::min(length, room);
        wire.append(reinterpret_cast<const char *>(data), taken);
        room -= taken;
        lost += length - taken;
        if (!replying) ++consoleWrites;
        if (readEvery != 0U && ++_calls % readEvery == 0U) room = addRoom(room, readBurst);
        return taken;
    }
    size_t write(uint8_t value) { return write(&value, 1U); }

private:
    size_t _calls = 0U;
};

typedef NivaloLineQueue<UsbPort> Queue;

std::string hex(uint32_t seed, size_t length)
{
    static const char Digits[] = "0123456789abcdef";
    std::string text;
    for (size_t index = 0U; index < length; ++index)
    {
        seed = seed * 1103515245U + 12345U;
        text += Digits[(seed >> 8) & 15U];
    }
    return text;
}

// A reply as NivaloProvisioning builds it, and the JSON it is.
struct Reply
{
    std::string requestId, hardwareId, deviceId;
    StaticJsonDocument<384> document;
    std::string json;

    Reply(int kind, uint32_t seed) : requestId(hex(seed, 32U)), hardwareId("esp32-" + hex(seed + 1U, 12U))
    {
        const std::string uuid = hex(seed + 2U, 32U);
        deviceId = uuid.substr(0U, 8U) + "-" + uuid.substr(8U, 4U) + "-4" + uuid.substr(13U, 3U) + "-8" +
                   uuid.substr(17U, 3U) + "-" + uuid.substr(20U, 12U);
        static const char *const Schemas[] = {"nivalo.cli.identify.v1", "nivalo.cli.claim.v1", "nivalo.cli.setup-code.v1",
                                              "nivalo.cli.provision.v1"};
        document["schema"] = Schemas[kind];
        document["requestId"] = requestId.c_str();
        document["ok"] = kind < 2 || seed % 2U == 0U;
        if (kind == 0)
        {
            document["macAddress"] = "24:6F:28:AB:CD:EF";
            document["hardwareId"] = hardwareId.c_str();
        }
        else if (kind == 1)
        {
            document["hardwareId"] = hardwareId.c_str();
            document["deviceId"] = deviceId.c_str();
        }
        char text[512];
        json.assign(text, serializeJson(document, text, sizeof(text)));
    }
};

// The lines the CLI's reader gets (BoundedUtf8LineReader, nivalo-platform tools/nivalo-cli): each up
// to its "\n", without a "\r" before it. Bytes after the last "\n" are not a line yet.
std::vector<std::string> cliLines(const std::string &wire)
{
    std::vector<std::string> lines;
    size_t start = 0U;
    for (size_t end = wire.find('\n'); end != std::string::npos; end = wire.find('\n', start))
    {
        std::string line = wire.substr(start, end - start);
        if (!line.empty() && line[line.size() - 1U] == '\r') line.erase(line.size() - 1U);
        lines.push_back(line);
        start = end + 1U;
    }
    return lines;
}

// A model of what the CLI parses: one compact JSON object and nothing after it.
bool parses(const std::string &line)
{
    StaticJsonDocument<512> document;
    if (deserializeJson(document, line.data(), line.size()) != DeserializationError::Ok || !document.is<JsonObject>())
        return false;
    char again[512];
    const size_t length = serializeJson(document, again, sizeof(again));
    return length == line.size() && memcmp(again, line.data(), length) == 0;
}

bool received(const std::vector<std::string> &lines, const std::string &json)
{
    return std::find(lines.begin(), lines.end(), json) != lines.end() && parses(json);
}

// Every line the CLI parses is a reply exactly as it was sent: none has lost a piece of its middle.
void onlySentRepliesParse(const std::vector<std::string> &lines, const std::vector<std::string> &sent,
                          const std::string &context)
{
    for (size_t index = 0U; index < lines.size(); ++index)
        require(!parses(lines[index]) || std::find(sent.begin(), sent.end(), lines[index]) != sent.end(),
                context + ": the CLI parses a line that is no reply as sent: " + lines[index]);
}

// The host stops reading after any number of a reply's bytes (the issue's reproduction: identify,
// then a second request), then reads again. Only the cut reply is lost; with nothing cut, the bytes
// are the replies and their line ends alone.
void cutReplyCostsOnlyItself()
{
    for (int kind = 0; kind < 4; ++kind)
    {
        Reply first(kind, 11U), second(1, 22U), third(0, 33U);
        require(first.json.size() + 2U <= NivaloCliReplyWriter::Capacity &&
                    second.json.size() + 2U <= NivaloCliReplyWriter::Capacity,
                "test setup: the longest reply does not fit with its line ends");
        for (size_t cut = 0U; cut <= first.json.size() + 1U; ++cut)
        {
            const std::string context = "reply " + std::to_string(kind) + " cut after " + std::to_string(cut) + " bytes";
            UsbPort port;
            NivaloCliReplyWriter writer;
            port.room = cut;
            const bool whole = writer.write(port, first.document);
            require(whole == (cut == first.json.size() + 1U), context + ": a cut reply was not reported");
            port.room = SIZE_MAX;
            require(writer.write(port, second.document) && writer.write(port, third.document),
                    context + ": a reply the port took whole was reported cut");
            const std::vector<std::string> lines = cliLines(port.wire);
            require(received(lines, second.json) && received(lines, third.json),
                    context + ": the next reply is not a line of its own that parses");
            onlySentRepliesParse(lines, std::vector<std::string>{first.json, second.json, third.json}, context);
            const std::string rest = second.json + "\n" + third.json + "\n";
            if (cut == 0U)
                require(port.wire == rest, context + ": bytes other than the replies");
            else if (whole)
                require(port.wire == first.json + "\n" + rest, context + ": bytes other than the replies");
            else
                require(port.wire == first.json.substr(0U, cut) + "\n" + rest, context + ": more than one line end added");
        }
    }
}

// The host goes on not reading: replies are lost whole, or after the line end that starts them,
// and the first one after it reads again is still a line of its own.
void hostStillNotReading()
{
    Reply first(0, 1U), lost(1, 2U), started(2, 3U), next(0, 4U);
    for (size_t cut = 1U; cut <= first.json.size(); ++cut)
    {
        UsbPort port;
        NivaloCliReplyWriter writer;
        port.room = cut;
        require(!writer.write(port, first.document), "test setup");
        port.room = 0U;
        require(!writer.write(port, lost.document), "a reply that the port took none of was reported whole");
        port.room = 1U;
        require(!writer.write(port, started.document), "a reply that the port took a line end of was reported whole");
        port.room = SIZE_MAX;
        require(writer.write(port, next.document), "test setup");
        const std::vector<std::string> lines = cliLines(port.wire);
        require(received(lines, next.json), "the first reply once the host reads again is not a line of its own");
        onlySentRepliesParse(lines, std::vector<std::string>{first.json, lost.json, started.json, next.json},
                             "host not reading");
    }
}

// The console and replies on one USB port, as on a board whose console and CLI both use Serial:
// whole console lines until a CLI request starts, then only replies, some cut short while the host
// is not reading, and some with the host reading during the board's writes. Every reply the port
// took whole is a line of its own that parses, every line that parses is a reply as sent, and the
// console writes nothing once the request has started.
void randomCutsWithTheConsole()
{
    unsigned recovered = 0U;
    for (uint32_t run = 0U; run < 1000U; ++run)
    {
        uint32_t seed = run * 2654435761U + 7U;
        struct
        {
            uint32_t *seed;
            uint32_t operator()(uint32_t bound)
            {
                *seed = *seed * 1103515245U + 12345U;
                return (*seed >> 8) % bound;
            }
        } random = {&seed};
        const std::string context = "random run " + std::to_string(run);
        const size_t capacity = 256U;
        Queue queue;
        UsbPort port;
        NivaloCliReplyWriter writer;
        std::vector<std::string> sent, whole;
        port.room = random((uint32_t)capacity + 1U);
        const uint32_t startAt = random(40U);
        size_t consoleWrites = 0U;
        bool cut = false;
        for (uint32_t step = 0U; step < 160U; ++step)
        {
            if (step == startAt)
            {
                // The request's first '{' (NivaloProvisioning::handleCliSerial()).
                queue.cliStarted(&port);
                consoleWrites = port.consoleWrites;
            }
            if (random(3U) == 0U)
                queue.push(&port, NULL, NULL, NIVALO_LOG_INFO,
                           ("Nivalo step " + std::to_string(step) + " " + hex(seed, random(150U))).c_str());
            if (step > startAt && random(4U) == 0U)
            {
                Reply reply((int)random(4U), seed);
                if (random(3U) == 0U)
                {
                    port.readEvery = 1U + random(12U);
                    port.readBurst = random(48U);
                }
                const size_t lost = port.lost;
                port.replying = true;
                const bool taken = writer.write(port, reply.document);
                port.replying = false;
                port.readEvery = 0U;
                require(taken == (port.lost == lost), context + ": a reply's result does not match what the port took");
                if (taken)
                {
                    whole.push_back(reply.json);
                    if (cut) ++recovered;
                    cut = false;
                }
                else
                {
                    cut = true;
                }
                sent.push_back(reply.json);
            }
            // The host reads in bursts, or not at all for a while.
            if (random(3U) != 0U) port.room = std::min(capacity, port.room + random(120U));
            queue.drain(random(2U) == 0U, port, &port);
            require(step < startAt || port.consoleWrites == consoleWrites,
                    context + ": the console wrote to the CLI's port");
        }
        const std::vector<std::string> lines = cliLines(port.wire);
        for (size_t index = 0U; index < whole.size(); ++index)
            require(received(lines, whole[index]), context + ": a reply the port took whole is not a line of its own");
        onlySentRepliesParse(lines, sent, context);
    }
    require(recovered >= 200U, "test setup: too few whole replies after a cut one");
}
} // namespace

int main()
{
    cutReplyCostsOnlyItself();
    hostStillNotReading();
    randomCutsWithTheConsole();
    std::cout << "CLI replies: a cut reply costs only itself\n";
    return 0;
}

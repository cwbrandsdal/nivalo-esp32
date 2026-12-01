// CLI replies (NivaloCliReply.h) on a USB Serial/JTAG port that loses bytes while the host is not
// reading, as Arduino-ESP32 2.0.17's HWCDC does: replies cut short, a queued tail dropped after the
// write reported it written, the oldest queued bytes overwritten. Every reply that reaches the host
// whole is a line of its own that the CLI parses, whatever was lost before it, and nothing of the
// console's (NivaloConsoleQueue.h) reaches the port once a CLI request has started.

#include "NivaloCliReply.h"
#include "NivaloConsoleQueue.h"

#include <ArduinoJson.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace
{
void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

// The board's side of USB Serial/JTAG as HWCDC drives it: a TX buffer of capacity bytes that the
// host empties as it reads. wire is what the host ends up with. Bytes before read are on their way
// (the host or the 64-byte USB FIFO has them); the rest are queued, and the driver can still lose
// them:
// - Cut: a write that finds no room in time keeps what fits, loses the rest and says so.
// - Overwrite: a write while the driver thinks the host is gone keeps all of it, drops the oldest
//   queued bytes to make room, and reports all of it written. OverwriteReportingCut: the same after
//   a timeout, reporting only what fitted.
// - flushTimesOut(): a flush() that gets no progress drops everything queued.
// Each byte remembers the write call it came from, and each call whether it lost any.
class UsbPort
{
public:
    enum Mode
    {
        Cut,
        Overwrite,
        OverwriteReportingCut
    };
    Mode mode = Cut;
    std::string wire;
    size_t read = 0U;
    size_t capacity = 256U;
    // The host reads readBurst bytes after every readEvery-th write call, while the board writes.
    size_t readEvery = 0U, readBurst = 0U;
    bool replying = false;
    size_t consoleWrites = 0U;

    size_t queued() const { return wire.size() - read; }
    size_t room() const { return capacity > queued() ? capacity - queued() : 0U; }
    int availableForWrite() const { return (int)room(); }
    size_t calls() const { return _damaged.size(); }
    bool damaged(size_t call) const { return _damaged[call]; }

    size_t write(const uint8_t *data, size_t length)
    {
        const size_t call = _damaged.size();
        _damaged.push_back(false);
        if (!replying) ++consoleWrites;
        const size_t fits = std::min(length, room());
        const size_t kept = mode == Cut ? fits : length;
        if (kept < length) _damaged[call] = true;
        wire.append(reinterpret_cast<const char *>(data), kept);
        _origin.insert(_origin.end(), kept, call);
        if (queued() > capacity) drop(queued() - capacity);
        if (readEvery != 0U && (call + 1U) % readEvery == 0U) hostReads(readBurst);
        return mode == Overwrite ? length : fits;
    }
    size_t write(uint8_t value) { return write(&value, 1U); }

    void hostReads(size_t count) { read = count >= queued() ? wire.size() : read + count; }
    void flushTimesOut() { drop(queued()); }

private:
    // The oldest count queued bytes are gone.
    void drop(size_t count)
    {
        for (size_t index = read; index < read + count; ++index) _damaged[_origin[index]] = true;
        wire.erase(read, count);
        _origin.erase(_origin.begin() + (std::ptrdiff_t)read, _origin.begin() + (std::ptrdiff_t)(read + count));
    }

    std::vector<size_t> _origin;
    std::vector<bool> _damaged;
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

// A reply as NivaloProvisioning builds it (kind: identify, claim, setup code, provision), and its JSON.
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

// A reply written as the device writes it, and the write calls that took.
struct Sent
{
    std::string json;
    size_t first, end;
};

Sent send(UsbPort &port, NivaloCliReplyWriter &writer, const Reply &reply, bool *reportedWhole = NULL)
{
    Sent sent = {reply.json, port.calls(), 0U};
    port.replying = true;
    const bool whole = writer.write(port, reply.document);
    port.replying = false;
    sent.end = port.calls();
    if (reportedWhole != NULL) *reportedWhole = whole;
    return sent;
}

// Some of the reply's bytes never reach the host.
bool lostBytes(const UsbPort &port, const Sent &sent)
{
    for (size_t call = sent.first; call < sent.end; ++call)
        if (port.damaged(call)) return true;
    return false;
}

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

// A model of what the CLI parses: one compact JSON object and nothing after it (an empty line is
// skipped).
bool parses(const std::string &line)
{
    StaticJsonDocument<512> document;
    if (deserializeJson(document, line.data(), line.size()) != DeserializationError::Ok || !document.is<JsonObject>())
        return false;
    char again[512];
    const size_t length = serializeJson(document, again, sizeof(again));
    return length == line.size() && memcmp(again, line.data(), length) == 0;
}

// Every reply that reached the host whole (none of its bytes lost, then or later) is a line of its
// own that the CLI parses. Returns how many did right after one that lost bytes.
unsigned wholeRepliesAreLines(const UsbPort &port, const std::vector<Sent> &sent, const std::string &context)
{
    const std::vector<std::string> lines = cliLines(port.wire);
    unsigned recovered = 0U;
    bool previousDamaged = false;
    for (size_t index = 0U; index < sent.size(); ++index)
    {
        const bool damaged = lostBytes(port, sent[index]);
        if (!damaged)
        {
            require(std::find(lines.begin(), lines.end(), sent[index].json) != lines.end() && parses(sent[index].json),
                    context + ": reply " + std::to_string(index) + " reached the host whole but is not a line of its own");
            if (previousDamaged) ++recovered;
        }
        previousDamaged = damaged;
    }
    return recovered;
}

// With bytes lost only from the end of what was queued, every line the CLI parses is a reply
// exactly as sent: none has lost a piece of its middle.
void onlySentRepliesParse(const UsbPort &port, const std::vector<Sent> &sent, const std::string &context)
{
    const std::vector<std::string> lines = cliLines(port.wire);
    for (size_t index = 0U; index < lines.size(); ++index)
    {
        bool known = false;
        for (size_t reply = 0U; reply < sent.size(); ++reply) known = known || lines[index] == sent[reply].json;
        require(known || !parses(lines[index]), context + ": the CLI parses a line that is no reply as sent: " + lines[index]);
    }
}

// The write reported the whole reply taken, the host (or the USB FIFO) got its first bytes, and
// the rest, line end included, was lost: flush() dropped it (as after a claim reply with the host
// gone), or later writes overwrote it. The next reply is a line of its own all the same.
void acceptedTailLost()
{
    unsigned tailsLost = 0U;
    for (int kind = 0; kind < 2; ++kind)
    {
        const Reply first(kind, 11U), second(0, 22U), third(1, 33U);
        for (size_t delivered = 0U; delivered <= first.json.size() + 2U; ++delivered)
        {
            for (int overwrite = 0; overwrite < 2; ++overwrite)
            {
                const std::string context = std::string(overwrite != 0 ? "overwritten" : "flushed") + " after " +
                                            std::to_string(delivered) + " bytes of reply " + std::to_string(kind);
                UsbPort port;
                NivaloCliReplyWriter writer;
                std::vector<Sent> sent;
                bool whole = false;
                sent.push_back(send(port, writer, first, &whole));
                require(whole, context + ": test setup");
                port.hostReads(delivered);
                if (overwrite != 0)
                {
                    // The host is gone: each reply overwrites the oldest queued bytes.
                    port.mode = UsbPort::Overwrite;
                    sent.push_back(send(port, writer, second));
                    sent.push_back(send(port, writer, third));
                }
                else
                {
                    port.flushTimesOut();
                    sent.push_back(send(port, writer, second));
                    sent.push_back(send(port, writer, third));
                }
                port.hostReads(SIZE_MAX);
                wholeRepliesAreLines(port, sent, context);
                require(overwrite != 0 || !lostBytes(port, sent[1]), context + ": test setup");
                if (lostBytes(port, sent[0])) ++tailsLost;
            }
        }
    }
    require(tailsLost >= 600U, "test setup: too few replies that lost their tail");
}

// The host stops reading after any number of a reply's bytes, then reads again (the issue's
// reproduction: identify, then a second request). Only the cut reply is lost, and the bytes are
// each reply's "\n", JSON and "\n", nothing else.
void cutAtEveryByte()
{
    for (int kind = 0; kind < 4; ++kind)
    {
        const Reply first(kind, 11U), second(1, 22U), third(0, 33U);
        require(first.json.size() + 2U <= NivaloCliReplyWriter::Capacity &&
                    second.json.size() + 2U <= NivaloCliReplyWriter::Capacity,
                "test setup: the longest reply does not fit with its line ends");
        const std::string frame = "\n" + first.json + "\n";
        for (size_t cut = 0U; cut <= frame.size(); ++cut)
        {
            const std::string context = "reply " + std::to_string(kind) + " cut after " + std::to_string(cut) + " bytes";
            UsbPort port;
            NivaloCliReplyWriter writer;
            std::vector<Sent> sent;
            port.capacity = cut;
            bool whole = false;
            sent.push_back(send(port, writer, first, &whole));
            require(whole == (cut == frame.size()), context + ": a cut reply was not reported");
            port.hostReads(SIZE_MAX);
            port.capacity = 256U;
            sent.push_back(send(port, writer, second, &whole));
            require(whole, context + ": a reply the port took whole was reported cut");
            port.hostReads(SIZE_MAX);
            sent.push_back(send(port, writer, third));
            port.hostReads(SIZE_MAX);
            wholeRepliesAreLines(port, sent, context);
            onlySentRepliesParse(port, sent, context);
            require(port.wire == frame.substr(0U, cut) + "\n" + second.json + "\n\n" + third.json + "\n",
                    context + ": bytes other than the replies and their line ends");
        }
    }
}

// The host goes on not reading: a reply is lost whole, or all but its leading "\n". The first one
// after the host reads again is still a line of its own.
void hostStillNotReading()
{
    const Reply first(0, 1U), lost(1, 2U), started(2, 3U), next(0, 4U);
    for (size_t cut = 1U; cut <= first.json.size() + 1U; ++cut)
    {
        UsbPort port;
        NivaloCliReplyWriter writer;
        std::vector<Sent> sent;
        port.capacity = cut;
        sent.push_back(send(port, writer, first));
        sent.push_back(send(port, writer, lost));
        port.capacity = cut + 1U;
        sent.push_back(send(port, writer, started));
        port.hostReads(SIZE_MAX);
        port.capacity = 256U;
        sent.push_back(send(port, writer, next));
        port.hostReads(SIZE_MAX);
        wholeRepliesAreLines(port, sent, "host not reading, cut after " + std::to_string(cut));
        onlySentRepliesParse(port, sent, "host not reading");
    }
}

// A console line cut short before the request started (NivaloConsoleQueue.h then goes silent on the
// port) costs no reply: the first one is a line of its own.
void cutConsoleLine()
{
    const Reply reply(0, 5U);
    UsbPort port;
    NivaloCliReplyWriter writer;
    const std::string cut = "Nivalo Wi-Fi: connecting to ";
    port.write(reinterpret_cast<const uint8_t *>(cut.data()), cut.size());
    std::vector<Sent> sent(1U, send(port, writer, reply));
    port.hostReads(SIZE_MAX);
    wholeRepliesAreLines(port, sent, "after a cut console line");
}

// The console and replies on one USB port, as on a board whose console and CLI both use Serial:
// whole console lines until a CLI request starts, then only replies, with the host reading in
// bursts or not at all, and every way the driver loses bytes. Every reply that reaches the host
// whole is a line of its own that parses; with bytes lost only from the end of the queue, every
// line that parses is a reply as sent; the console writes nothing once the request has started.
void randomLossesWithTheConsole()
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
        // Every other run without overwrites, so lost bytes leave only cut lines.
        const bool overwrites = run % 2U == 1U;
        Queue queue;
        UsbPort port;
        NivaloCliReplyWriter writer;
        std::vector<Sent> sent;
        const uint32_t startAt = random(40U);
        size_t consoleWrites = 0U;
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
                const int kind = (int)random(4U);
                const Reply reply(kind, seed);
                if (random(3U) == 0U)
                {
                    port.readEvery = 1U + random(12U);
                    port.readBurst = random(48U);
                }
                const uint32_t mode = overwrites ? random(4U) : 0U;
                port.mode = mode == 2U ? UsbPort::Overwrite : mode == 3U ? UsbPort::OverwriteReportingCut : UsbPort::Cut;
                sent.push_back(send(port, writer, reply));
                port.mode = UsbPort::Cut;
                port.readEvery = 0U;
                // The device flushes after a claim reply; with the host gone, that drops the queue.
                if (kind == 1 && random(2U) == 0U) port.flushTimesOut();
            }
            // The host reads in bursts, or not at all for a while.
            if (random(3U) != 0U) port.hostReads(random(120U));
            queue.drain(random(2U) == 0U, port, &port);
            require(step < startAt || port.consoleWrites == consoleWrites, context + ": the console wrote to the CLI's port");
        }
        port.hostReads(SIZE_MAX);
        recovered += wholeRepliesAreLines(port, sent, context);
        if (!overwrites) onlySentRepliesParse(port, sent, context);
    }
    require(recovered >= 200U, "test setup: too few whole replies right after one that lost bytes");
}
} // namespace

// #48: the identify reply reports the first 8 hex digits of the device ID a USB provision would be admitted
// for, whatever the session, unless the claim guard holds the board; idle replies are as before; every
// reply, at its longest, is one write within the 256-byte buffer, so it reaches the CLI whole.
void identifyReplies()
{
    const char *deviceId = "7c9e6679-7425-40de-944b-e07fc1f90ae7";
    const auto reply = [](const NivaloCliIdentity &identity) {
        StaticJsonDocument<384> document;
        document["schema"] = "nivalo.cli.identify.v1";
        document["requestId"] = "0123456789abcdef0123456789abcdef";
        document["ok"] = true;
        nivaloCliIdentityMembers(document.as<JsonObject>(), identity);
        UsbPort port;
        port.replying = true;
        const bool written = NivaloCliReplyWriter::write(port, document);
        return std::make_pair(written, port.wire);
    };

    // Idle: exactly as before #48.
    const std::pair<bool, std::string> idle = reply({"24:6F:28:AB:CD:EF", "esp32-efcdab286f24", "staging", "none", NULL, NULL});
    require(idle.first &&
                idle.second == "\n{\"schema\":\"nivalo.cli.identify.v1\",\"requestId\":\"0123456789abcdef0123456789abcdef\","
                               "\"ok\":true,\"macAddress\":\"24:6F:28:AB:CD:EF\",\"hardwareId\":\"esp32-efcdab286f24\","
                               "\"environment\":\"staging\",\"session\":\"none\"}\n",
            "an idle identify reply changed");

    // A session in use: its device ID's first 8 hex digits, copied (the caller's string may go before the
    // reply is written), and the reply one whole write.
    std::string session(deviceId);
    StaticJsonDocument<384> document;
    document["ok"] = true;
    nivaloCliIdentityMembers(document.as<JsonObject>(), {"24:6F:28:AB:CD:EF", "esp32-efcdab286f24", "production", "ok", NULL, session.c_str()});
    session.assign(session.size(), 'x');
    std::string copied;
    serializeJson(document, copied);
    require(copied.find("\"device\":\"7c9e6679\"}") != std::string::npos, "the device prefix wasn't copied: " + copied);
    const std::pair<bool, std::string> inUse =
        reply({"24:6F:28:AB:CD:EF", "esp32-efcdab286f24", "production", "ok", NULL, deviceId});
    require(inUse.first && inUse.second.size() <= NivaloCliReplyWriter::Capacity &&
                inUse.second.find("\"session\":\"ok\",\"device\":\"7c9e6679\"}\n") != std::string::npos &&
                inUse.second.find(deviceId) == std::string::npos,
            "a session's device prefix is missing, or its reply doesn't fit: " + inUse.second);

    // An ID that isn't a whole canonical UUID: no device member, even when it starts like one.
    for (const char *malformed : {"7C9E6679-7425-40de-944b-e07fc1f90ae7", "7c9e667", "7c9e66797425", "", "7c9e6679-invalid",
                                  "7c9e6679-7425-40DE-944b-e07fc1f90ae7", "7c9e6679-7425-40de-944b-e07fc1f90ae", "7c9e6679-7425-40de-944b-e07fc1f90ae7x",
                                  "7c9e6679-742540de-944b-e07fc1f90ae7-", "7c9e6679-7425-40de-944b-e07fc1f90ag7",
                                  "7c9e6679-7425-40de-944b-e07fc1f9-ae7"})
    {
        const std::pair<bool, std::string> odd = reply({"24:6F:28:AB:CD:EF", "esp32-efcdab286f24", "production", "ok", NULL, malformed});
        require(odd.first && odd.second.find("\"device\"") == std::string::npos,
                std::string("a malformed device ID gave a device member: ") + malformed);
    }

    // The guard holding the board: its cause instead, and never the device (no provision is taken then).
    const std::pair<bool, std::string> guarded =
        reply({"24:6F:28:AB:CD:EF", "esp32-efcdab286f24", "production", "ok", "unreadable:pendingV2", deviceId});
    require(guarded.first && guarded.second.find("\"device\"") == std::string::npos &&
                guarded.second.find("\"guard\":\"unreadable:pendingV2\"") != std::string::npos,
            "a guarded board reported its device: " + guarded.second);
    const std::pair<bool, std::string> guardedLongest =
        reply({"24:6F:28:AB:CD:EF", "esp32-efcdab286f24", "production", "unknown-environment", "unreadable:pendingV2", NULL});
    require(guardedLongest.first && guardedLongest.second.size() <= NivaloCliReplyWriter::Capacity,
            "the longest guarded reply doesn't fit");

    // A session set aside (a reflash for another environment) or none (a credential reset): the journal's
    // ID is still the one provision compares against, so it is reported; none when provision takes none.
    size_t longestWithDevice = 0U;
    for (const char *session : {"ok", "none", "other-environment", "unknown-environment"})
    {
        const std::pair<bool, std::string> reported = reply({"24:6F:28:AB:CD:EF", "esp32-efcdab286f24", "production", session, NULL, deviceId});
        require(reported.first && reported.second.size() <= NivaloCliReplyWriter::Capacity &&
                    reported.second.find("\"device\":\"7c9e6679\"}") != std::string::npos,
                std::string("a session ") + session + " didn't report the device: " + reported.second);
        longestWithDevice = std::max(longestWithDevice, reported.second.size());
        const std::pair<bool, std::string> none = reply({"24:6F:28:AB:CD:EF", "esp32-efcdab286f24", "production", session, NULL, NULL});
        require(none.first && none.second.find("\"device\"") == std::string::npos,
                std::string("a session ") + session + " reported a device provision takes none for");
    }
    std::cout << "identify reply bytes: idle " << idle.second.size() << ", device " << longestWithDevice
              << ", longest guarded " << guardedLongest.second.size() << "\n";
}

int main()
{
    acceptedTailLost();
    cutAtEveryByte();
    hostStillNotReading();
    cutConsoleLine();
    randomLossesWithTheConsole();
    identifyReplies();
    std::cout << "CLI replies: every reply that reaches the host whole is a line of its own\n";
    return 0;
}

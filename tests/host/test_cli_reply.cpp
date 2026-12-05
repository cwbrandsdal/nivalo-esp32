// CLI replies (NivaloCliReply.h) on a USB Serial/JTAG port that loses bytes while the host is not
// reading, as Arduino-ESP32 2.0.17's HWCDC does: replies cut short, a queued tail dropped after the
// write reported it written, the oldest queued bytes overwritten. Every reply that reaches the host
// whole is a line of its own that the CLI verifies, whatever was lost before it; every line it
// verifies is a reply as sent, whatever was lost (#49); every reply at its longest fits one frame;
// and nothing of the console's (NivaloConsoleQueue.h) reaches the port once a CLI request has started.

#include "NivaloClaimGuard.h"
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

// The line the CLI reads for a reply: its JSON, "*" and the JSON's CRC-16/CCITT-FALSE as 4
// lower-case hex digits (#49).
std::string checked(const std::string &json)
{
    static const char Digits[] = "0123456789abcdef";
    const uint16_t check = nivaloCliCrc16(json.data(), json.size());
    std::string line = json + "*";
    for (int shift = 12; shift >= 0; shift -= 4) line += Digits[(check >> shift) & 15];
    return line;
}

// A reply as NivaloProvisioning builds it (kind: identify, claim, setup code, provision), its JSON
// and its line.
struct Reply
{
    std::string requestId, hardwareId, deviceId;
    StaticJsonDocument<384> document;
    std::string json, line;

    Reply(int kind, uint32_t seed) : requestId(hex(seed, 32U)), hardwareId("esp32-" + hex(seed + 1U, 12U))
    {
        const std::string uuid = hex(seed + 2U, 32U);
        deviceId = uuid.substr(0U, 8U) + "-" + uuid.substr(8U, 4U) + "-4" + uuid.substr(13U, 3U) + "-8" +
                   uuid.substr(17U, 3U) + "-" + uuid.substr(20U, 12U);
        static const char *const Schemas[] = {NivaloCliIdentifySchema, NivaloCliClaimSchema, NivaloCliSetupCodeSchema,
                                              NivaloCliProvisionSchema};
        const JsonObject reply = document.to<JsonObject>();
        nivaloCliReplyHead(reply, Schemas[kind], requestId.c_str(), kind < 2 || seed % 2U == 0U);
        if (kind == 0)
            nivaloCliIdentityMembers(reply, {"24:6F:28:AB:CD:EF", hardwareId.c_str(), "production", "ok", NULL, deviceId.c_str()});
        else if (kind == 1)
            nivaloCliClaimMembers(reply, hardwareId.c_str(), deviceId.c_str());
        char text[512];
        json.assign(text, serializeJson(document, text, sizeof(text)));
        line = checked(json);
    }
};

// A reply written as the device writes it (its line), and the write calls that took.
struct Sent
{
    std::string line;
    size_t first, end;
};

Sent send(UsbPort &port, NivaloCliReplyWriter &writer, const Reply &reply, bool *reportedWhole = NULL)
{
    Sent sent = {reply.line, port.calls(), 0U};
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

// A model of the CLI's check (#49): JSON that parses, "*", and the JSON's check as 4 lower-case hex
// digits, nothing else.
bool verifies(const std::string &line)
{
    if (line.size() < NivaloCliReplyWriter::CheckLength) return false;
    const std::string json = line.substr(0U, line.size() - NivaloCliReplyWriter::CheckLength);
    return checked(json) == line && parses(json);
}

// The JSON a line carries without its check: all before its last "*", or all of it without one.
std::string withoutCheck(const std::string &line)
{
    const size_t star = line.rfind('*');
    return star == std::string::npos ? line : line.substr(0U, star);
}

// Every reply that reached the host whole (none of its bytes lost, then or later) is a line of its
// own that the CLI verifies. Returns how many did right after one that lost bytes.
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
            require(std::find(lines.begin(), lines.end(), sent[index].line) != lines.end() && verifies(sent[index].line),
                    context + ": reply " + std::to_string(index) + " reached the host whole but is not a line of its own");
            if (previousDamaged) ++recovered;
        }
        previousDamaged = damaged;
    }
    return recovered;
}

// The CLI's field checks at their weakest: the sent reply's members in its order, each a string
// where it had one, and its request ID.
bool sameShape(const std::string &json, const std::string &sentJson)
{
    StaticJsonDocument<512> document, sentDocument;
    if (deserializeJson(document, json.data(), json.size()) != DeserializationError::Ok || !document.is<JsonObject>() ||
        deserializeJson(sentDocument, sentJson.data(), sentJson.size()) != DeserializationError::Ok)
        return false;
    const JsonObjectConst damaged = document.as<JsonObjectConst>(), sent = sentDocument.as<JsonObjectConst>();
    if (damaged.size() != sent.size() || strcmp(damaged["requestId"] | "", sent["requestId"] | "") != 0) return false;
    JsonObjectConst::iterator member = sent.begin();
    for (JsonObjectConst::iterator other = damaged.begin(); other != damaged.end(); ++other, ++member)
        if (strcmp(other->key().c_str(), member->key().c_str()) != 0 ||
            other->value().is<const char *>() != member->value().is<const char *>())
            return false;
    return true;
}

// Every line the CLI verifies is a reply exactly as sent, whatever the port lost (#49). Counts the
// lines that are no reply as sent but whose JSON, without the check, parses: before #49 the CLI
// took those, and only its field checks stood between them and a wrong value (refused); and those
// of them without a check at all (unchecked), as firmware from before #49 sends every line. Those
// must fail the field checks: a CLI that takes unchecked lines from older firmware takes only one
// with a sent reply's request ID and members.
void onlySentRepliesVerify(const UsbPort &port, const std::vector<Sent> &sent, const std::string &context, unsigned &refused,
                           unsigned &unchecked)
{
    const std::vector<std::string> lines = cliLines(port.wire);
    for (size_t index = 0U; index < lines.size(); ++index)
    {
        bool known = false;
        for (size_t reply = 0U; reply < sent.size(); ++reply) known = known || lines[index] == sent[reply].line;
        require(known || !verifies(lines[index]), context + ": the CLI verifies a line that is no reply as sent: " + lines[index]);
        if (known || !parses(withoutCheck(lines[index]))) continue;
        ++refused;
        bool whole = false;
        for (size_t reply = 0U; reply < sent.size(); ++reply)
            whole = whole || lines[index] == sent[reply].line.substr(0U, sent[reply].line.size() - NivaloCliReplyWriter::CheckLength);
        if (lines[index].find('*') != std::string::npos || whole) continue;
        ++unchecked;
        for (size_t reply = 0U; reply < sent.size(); ++reply)
            require(!sameShape(lines[index], withoutCheck(sent[reply].line)),
                    context + ": a line without a check has a sent reply's request ID and members: " + lines[index]);
    }
}

// The write reported the whole reply taken, the host (or the USB FIFO) got its first bytes, and
// the rest, line end included, was lost: a flush() dropped it (as before the restart after a
// provision, with the host gone), or later writes overwrote it. The next reply is a line of its own
// all the same.
void acceptedTailLost()
{
    unsigned tailsLost = 0U;
    for (int kind = 0; kind < 2; ++kind)
    {
        const Reply first(kind, 11U), second(0, 22U), third(1, 33U);
        for (size_t delivered = 0U; delivered <= first.line.size() + 2U; ++delivered)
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
// each reply's "\n", line and "\n", nothing else.
void cutAtEveryByte()
{
    for (int kind = 0; kind < 4; ++kind)
    {
        const Reply first(kind, 11U), second(1, 22U), third(0, 33U);
        require(first.line.size() + 2U <= NivaloCliReplyWriter::Capacity &&
                    second.line.size() + 2U <= NivaloCliReplyWriter::Capacity,
                "test setup: the longest reply does not fit with its line ends");
        const std::string frame = "\n" + first.line + "\n";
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
            unsigned refused = 0U, unchecked = 0U;
            onlySentRepliesVerify(port, sent, context, refused, unchecked);
            require(port.wire == frame.substr(0U, cut) + "\n" + second.line + "\n\n" + third.line + "\n",
                    context + ": bytes other than the replies and their line ends");
        }
    }
}

// The host goes on not reading: a reply is lost whole, or all but its leading "\n". The first one
// after the host reads again is still a line of its own.
void hostStillNotReading()
{
    const Reply first(0, 1U), lost(1, 2U), started(2, 3U), next(0, 4U);
    for (size_t cut = 1U; cut <= first.line.size() + 1U; ++cut)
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
        unsigned refused = 0U, unchecked = 0U;
        onlySentRepliesVerify(port, sent, "host not reading", refused, unchecked);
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
// whole is a line of its own that verifies; every line that verifies is a reply as sent, the
// driver's overwrites included (#49); the console writes nothing once the request has started.
void randomLossesWithTheConsole()
{
    unsigned recovered = 0U, refused = 0U, unchecked = 0U;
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
        // Every other run without overwrites, so lost bytes leave only cut lines; the others lose
        // pieces from the middle of lines too.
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
                // A flush() with the host gone (before the restart after a provision) drops the queue.
                if (kind == 3 && random(2U) == 0U) port.flushTimesOut();
            }
            // The host reads in bursts, or not at all for a while.
            if (random(3U) != 0U) port.hostReads(random(120U));
            queue.drain(random(2U) == 0U, port, &port);
            require(step < startAt || port.consoleWrites == consoleWrites, context + ": the console wrote to the CLI's port");
        }
        port.hostReads(SIZE_MAX);
        recovered += wholeRepliesAreLines(port, sent, context);
        onlySentRepliesVerify(port, sent, context, refused, unchecked);
    }
    require(recovered >= 200U, "test setup: too few whole replies right after one that lost bytes");
    std::cout << "random losses: " << refused << " damaged lines that parse refused by their check, " << unchecked
              << " of them without one, and none of those with a reply's request ID and members\n";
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
                idle.second == "\n" + checked("{\"schema\":\"nivalo.cli.identify.v1\",\"requestId\":\"0123456789abcdef0123456789abcdef\","
                                               "\"ok\":true,\"macAddress\":\"24:6F:28:AB:CD:EF\",\"hardwareId\":\"esp32-efcdab286f24\","
                                               "\"environment\":\"staging\",\"session\":\"none\"}") + "\n",
            "an idle identify reply changed: " + idle.second);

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
                inUse.second.find("\"session\":\"ok\",\"device\":\"7c9e6679\"}*") != std::string::npos &&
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

// #49: the check is CRC-16/CCITT-FALSE (its check value), as 4 lower-case hex digits after "*".
void checkValue()
{
    require(nivaloCliCrc16("123456789", 9U) == 0x29B1U && nivaloCliCrc16("", 0U) == 0xFFFFU,
            "the check isn't CRC-16/CCITT-FALSE");
    StaticJsonDocument<64> document;
    document["ok"] = true;
    UsbPort port;
    port.replying = true;
    require(NivaloCliReplyWriter::write(port, document) && port.wire == "\n{\"ok\":true}*9d13\n",
            "a frame isn't \"\\n\", JSON, \"*\", its check and \"\\n\": " + port.wire);
}

// length hex digits and nothing more, upper or lower case.
bool hexDigits(const std::string &text, size_t length, bool upper)
{
    if (text.size() != length) return false;
    for (char digit : text)
        if (!((digit >= '0' && digit <= '9') || (digit >= (upper ? 'A' : 'a') && digit <= (upper ? 'F' : 'f')))) return false;
    return true;
}

// "24:6F:28:AB:CD:EF".
bool macAddress(const std::string &text)
{
    if (text.size() != 17U) return false;
    for (size_t group = 0U; group < 6U; ++group)
        if (!hexDigits(text.substr(group * 3U, 2U), 2U, true) || (group < 5U && text[group * 3U + 2U] != ':')) return false;
    return true;
}

bool oneOf(const std::string &text, std::initializer_list<const char *> values)
{
    for (const char *value : values)
        if (text == value) return true;
    return false;
}

// A model of the CLI's field checks on a reply to the request sent (sentJson): the schema and
// request ID it waits for, a boolean ok, the members it knows, each in its format, and no other. A
// successful identify reply has its MAC, and may have the hardware ID, environment, session, guard
// and device (older firmware sends fewer); a successful claim has its hardware ID and device ID;
// any other reply has nothing more.
bool fieldsAccept(const std::string &json, const std::string &sentJson)
{
    StaticJsonDocument<512> document, sentDocument;
    if (deserializeJson(document, json.data(), json.size()) != DeserializationError::Ok || !document.is<JsonObject>() ||
        deserializeJson(sentDocument, sentJson.data(), sentJson.size()) != DeserializationError::Ok)
        return false;
    const JsonObjectConst reply = document.as<JsonObjectConst>(), sent = sentDocument.as<JsonObjectConst>();
    const std::string schema = sent["schema"] | "";
    if (!reply["schema"].is<const char *>() || schema != (reply["schema"] | "") || !reply["requestId"].is<const char *>() ||
        strcmp(reply["requestId"] | "", sent["requestId"] | "") != 0 || !reply["ok"].is<bool>())
        return false;
    std::vector<std::string> required, optional;
    if (reply["ok"].as<bool>() && schema == NivaloCliIdentifySchema)
    {
        required = {"macAddress"};
        optional = {"hardwareId", "environment", "session", "guard", "device"};
    }
    else if (reply["ok"].as<bool>() && schema == NivaloCliClaimSchema)
        required = {"hardwareId", "deviceId"};
    for (const std::string &name : required)
        if (!reply.containsKey(name)) return false;
    for (JsonObjectConst::iterator member = reply.begin(); member != reply.end(); ++member)
    {
        const std::string name = member->key().c_str();
        if (name == "schema" || name == "requestId" || name == "ok") continue;
        if (std::find(required.begin(), required.end(), name) == required.end() &&
            std::find(optional.begin(), optional.end(), name) == optional.end())
            return false;
        if (!member->value().is<const char *>()) return false;
        const std::string value = member->value().as<const char *>();
        char prefix[9];
        if ((name == "macAddress" && !macAddress(value)) ||
            (name == "hardwareId" && !(value.compare(0U, 6U, "esp32-") == 0 && hexDigits(value.substr(6U), 12U, false))) ||
            (name == "environment" && !oneOf(value, {"staging", "production", "developer"})) ||
            (name == "session" && !oneOf(value, {"ok", "none", "other-environment", "unknown-environment"})) ||
            (name == "guard" && value.empty()) || (name == "device" && !hexDigits(value, 8U, false)) ||
            (name == "deviceId" && !nivaloCliDevicePrefix(value.c_str(), prefix)))
            return false;
    }
    return true;
}

// #49: a reply that loses a piece of its middle can still be JSON with the right request ID and the
// right members, one of them with a wrong value: a MAC without some of its digits, say. Before #49
// only the CLI's field checks stood in the way. Now, whatever piece of a line is lost, the check
// refuses every such line of these replies. Any damaged line gets past a CRC-16 with a chance of
// about 2^-16: the CLI's field checks refuse each one that does here.
void middleLossFailsTheCheck()
{
    unsigned stillJson = 0U, wrongValues = 0U, passedTheCheck = 0U;
    for (int kind = 0; kind < 4; ++kind)
    {
        const Reply reply(kind, 9U);
        for (size_t start = 0U; start < reply.line.size(); ++start)
            for (size_t end = start + 1U; end <= reply.line.size(); ++end)
            {
                const std::string damaged = reply.line.substr(0U, start) + reply.line.substr(end);
                const std::string json = withoutCheck(damaged);
                // A piece of the check alone: the JSON is as sent.
                if (json == reply.json || !parses(json)) continue;
                ++stillJson;
                const bool verified = verifies(damaged);
                if (verified)
                {
                    ++passedTheCheck;
                    require(!fieldsAccept(json, reply.json), "reply " + std::to_string(kind) + " without bytes " +
                                                                 std::to_string(start) + " to " + std::to_string(end) +
                                                                 " passes the check and the field checks: " + damaged);
                }
                if (!sameShape(json, reply.json)) continue;
                ++wrongValues;
                require(!verified, "reply " + std::to_string(kind) + " without bytes " + std::to_string(start) + " to " +
                                       std::to_string(end) + " verifies with a wrong value: " + damaged);
            }
    }
    require(wrongValues >= 100U, "test setup: too few damaged replies with a wrong value");
    require(fieldsAccept(Reply(0, 9U).json, Reply(0, 9U).json) && fieldsAccept(Reply(1, 9U).json, Reply(1, 9U).json),
            "test setup: the field checks refuse a reply as sent");
    std::cout << "middle losses: " << stillJson << " damaged replies still JSON, " << wrongValues
              << " of them with the right members and a wrong value, every one refused by its check; " << passedTheCheck
              << " of another shape passed the check, and the field checks refused it\n";
}

// One reply written as the board writes it: the frame's length, which must be one whole write
// within Capacity.
size_t frameLength(const JsonDocument &document, const std::string &context)
{
    UsbPort port;
    port.replying = true;
    require(NivaloCliReplyWriter::write(port, document), context + ": doesn't fit one frame");
    require(port.wire.size() <= NivaloCliReplyWriter::Capacity && port.wire.size() == measureJson(document) + 7U,
            context + ": not one frame within Capacity");
    return port.wire.size();
}

// #49: every reply, at its longest, is one frame of at most 256 bytes, both newlines and its check
// included. Each is built by the members the board sends (NivaloCliReply.h), so a member added there
// that doesn't fit fails here. The values are each member's longest: a request ID of 32 hex digits
// (isRequestId()), the MAC's 17 characters, "esp32-" and 12 hex digits, a canonical device ID, every
// environment and session, and every guard describe() gives, as well as the most its buffer holds.
void worstCaseFrames()
{
    const std::string requestId(32U, 'f'), hardwareId = "esp32-" + std::string(12U, 'f');
    const char *const mac = "FF:FF:FF:FF:FF:FF";
    const char *const deviceId = "ffffffff-ffff-4fff-bfff-ffffffffffff";

    // Every guard: each cause, for each claim record (NivaloProvisioningStoreCore::unreadableClaimRecord()),
    // none cut by the buffer the identify reply describes it into; and the most that buffer holds.
    std::vector<std::string> guards;
    const NivaloClaimGuard::Cause causes[] = {NivaloClaimGuard::COMMIT_UNCONFIRMED, NivaloClaimGuard::RECORD_UNREADABLE,
                                              NivaloClaimGuard::ERASE_UNVERIFIED, NivaloClaimGuard::STAGE_UNDISCARDED};
    const char *const records[] = {"active", "slotA", "slotB", "pendingV2", "pending", "cliStage", NULL};
    for (NivaloClaimGuard::Cause cause : causes)
        for (const char *record : records)
        {
            NivaloClaimGuard guard;
            guard.engage(cause, record);
            char text[64] = {0};
            const char *described = guard.describe(text, sizeof(text));
            require(described != NULL && strlen(text) < NivaloClaimGuard::DescribeCapacity,
                    std::string("a guard doesn't fit DescribeCapacity: ") + text);
            guards.push_back(text);
        }
    guards.push_back(std::string(NivaloClaimGuard::DescribeCapacity - 1U, 'x'));

    // Every reason a claim refusal gives (NivaloCliReply.h, #113).
    const char *const claimReasons[] = {NivaloCliReasonReadOnlyPort, NivaloCliReasonBusy,
                                        NivaloClaimFailureWifiNotFound, NivaloClaimFailureWifiRefused,
                                        NivaloClaimFailureWifiFailed, NivaloClaimFailureWifiLost,
                                        NivaloClaimFailureTime, NivaloClaimFailureUnreachable,
                                        NivaloClaimFailureTls, NivaloClaimFailureTooSlow,
                                        NivaloClaimFailureRefused, NivaloClaimFailureBroker,
                                        NivaloClaimFailureStorage, NivaloClaimFailureInvalid,
                                        NivaloClaimFailureInterrupted, NivaloClaimFailureFailed,
                                        NivaloClaimRefusedClaimed};
    const char *longestReason = claimReasons[0];
    for (const char *reason : claimReasons)
        if (strlen(reason) > strlen(longestReason)) longestReason = reason;

    size_t identify = 0U, identifyWithDevice = 0U, claim = 0U, provision = 0U, setupCode = 0U;
    for (int ok = 0; ok < 2; ++ok)
    {
        StaticJsonDocument<384> document;
        nivaloCliReplyHead(document.to<JsonObject>(), NivaloCliIdentifySchema, requestId.c_str(), ok != 0);
        identify = std::max(identify, frameLength(document, "an identify reply without members"));
        // A refusal on a port that takes no changes names its reason (NivaloCliSession.h).
        nivaloCliReplyHead(document.to<JsonObject>(), NivaloCliClaimSchema, requestId.c_str(), ok != 0);
        if (ok != 0) nivaloCliClaimMembers(document.as<JsonObject>(), hardwareId.c_str(), deviceId);
        else document["reason"] = longestReason;
        claim = std::max(claim, frameLength(document, "a claim reply"));
        nivaloCliReplyHead(document.to<JsonObject>(), NivaloCliProvisionSchema, requestId.c_str(), ok != 0);
        if (ok == 0) document["reason"] = NivaloCliReasonReadOnlyPort;
        provision = std::max(provision, frameLength(document, "a provision reply"));
        nivaloCliReplyHead(document.to<JsonObject>(), NivaloCliSetupCodeSchema, requestId.c_str(), ok != 0);
        if (ok == 0) document["reason"] = NivaloCliReasonReadOnlyPort;
        setupCode = std::max(setupCode, frameLength(document, "a setup-code reply"));
    }
    for (const char *environment : {"staging", "production", "developer"})
        for (const char *session : {"ok", "none", "other-environment", "unknown-environment"})
            for (size_t guard = 0U; guard <= guards.size(); ++guard)
                for (const char *device : {static_cast<const char *>(NULL), deviceId})
                {
                    StaticJsonDocument<384> document;
                    nivaloCliReplyHead(document.to<JsonObject>(), NivaloCliIdentifySchema, requestId.c_str(), true);
                    nivaloCliIdentityMembers(document.as<JsonObject>(),
                                             {mac, hardwareId.c_str(), environment, session,
                                              guard == guards.size() ? NULL : guards[guard].c_str(), device});
                    const size_t length = frameLength(document, std::string("an identify reply: ") + environment + ", " + session);
                    identify = std::max(identify, length);
                    if (document.containsKey("device")) identifyWithDevice = std::max(identifyWithDevice, length);
                }
    require(identifyWithDevice != 0U, "test setup: no identify reply with a device");

    // nivalo.cli.info.v1, every part at its longest: a product ID and the largest security version, a
    // 32-byte layout (the protocol's limit), the longest chip target and environment, and an API
    // origin at the most an origin part carries. A longer origin is left out, never cut.
    size_t info = 0U;
    const std::string longestOrigin = "https://" + std::string(NivaloCliMaxInfoOriginLength - 8U, 'x');
    const std::string tooLongOrigin = longestOrigin + "x";
    const std::string layout(32U, 'x');
    for (const char *part : {"image", "hardware", "origin", "state", "claim", "other"})
        for (int ok = 0; ok < 2; ++ok)
        {
            const char *selected = nivaloCliInfoPart(part);
            require((selected == NULL) == (strcmp(part, "other") == 0), std::string("info part not selected: ") + part);
            StaticJsonDocument<384> document;
            nivaloCliReplyHead(document.to<JsonObject>(), NivaloCliInfoSchema, requestId.c_str(), ok != 0 && selected != NULL);
            if (ok != 0 && selected != NULL)
            {
                NivaloCliInfo values;
                values.hardwareId = hardwareId.c_str();
                values.productId = deviceId;
                values.securityVersion = 2147483647U;
                values.chipTarget = "esp32s3";
                values.layoutId = layout.c_str();
                values.environment = "production";
                values.apiOrigin = longestOrigin.c_str();
                values.setupCode = true;
                values.claim = "claiming";
                values.port = NivaloCliPortReadOnly;
                values.usb = "unavailable";
                values.claimFailure = longestReason;
                nivaloCliInfoMembers(document.as<JsonObject>(), selected, values);
                require(document["part"] == selected && document["hardwareId"] == hardwareId.c_str(),
                        std::string("an info part without its part or hardware ID: ") + part);
                if (strcmp(part, "state") == 0)
                {
                    require(document["usb"] == "unavailable" && !document.containsKey("failure"),
                            "the state part doesn't say the USB setup is unavailable, or names a claim failure");
                    // The port the request came on: read-only when it takes no changes, nothing when it does.
                    require(document["port"] == NivaloCliPortReadOnly, "the state part doesn't say the port is read-only");
                    StaticJsonDocument<384> writable;
                    nivaloCliReplyHead(writable.to<JsonObject>(), NivaloCliInfoSchema, requestId.c_str(), true);
                    NivaloCliInfo onWritablePort = values;
                    onWritablePort.port = NULL;
                    nivaloCliInfoMembers(writable.as<JsonObject>(), selected, onWritablePort);
                    require(!writable.containsKey("port") && writable["usb"] == "unavailable",
                            "the state part names a port on one that takes changes");
                }
                else
                {
                    require(!document.containsKey("port"), std::string("a part other than state names the port: ") + part);
                }
                if (strcmp(part, "claim") == 0)
                    require(document["failure"] == longestReason && !document.containsKey("claim"),
                            "the claim part doesn't say why the claim failed, or says more");
                if (strcmp(part, "origin") == 0)
                {
                    require(document["apiOrigin"] == longestOrigin.c_str(), "the longest API origin was left out");
                    StaticJsonDocument<384> longer;
                    nivaloCliReplyHead(longer.to<JsonObject>(), NivaloCliInfoSchema, requestId.c_str(), true);
                    values.apiOrigin = tooLongOrigin.c_str();
                    nivaloCliInfoMembers(longer.as<JsonObject>(), selected, values);
                    require(!longer.containsKey("apiOrigin") && longer["environment"] == "production",
                            "an API origin over the limit wasn't left out whole");
                }
            }
            info = std::max(info, frameLength(document, std::string("an info reply: ") + part));
        }
    // nivalo.cli.wifi-scan.v1 (#115): the count, a refusal with its reason, and a network at its longest,
    // an SSID of 32 quotes (each escaped to 2 bytes: NivaloWifiScan.h keeps printable UTF-8 only, whose
    // longest JSON form is that) at the lowest RSSI and the last index.
    size_t scan = 0U;
    {
        StaticJsonDocument<384> document;
        nivaloCliReplyHead(document.to<JsonObject>(), NivaloCliWifiScanSchema, requestId.c_str(), true);
        nivaloCliWifiScanCountMembers(document.as<JsonObject>(), 16U);
        scan = std::max(scan, frameLength(document, "a wifi-scan count"));
        nivaloCliReplyHead(document.to<JsonObject>(), NivaloCliWifiScanSchema, requestId.c_str(), false);
        document["reason"] = longestReason;
        scan = std::max(scan, frameLength(document, "a wifi-scan refusal"));
        const std::string quotes(32U, '"');
        nivaloCliReplyHead(document.to<JsonObject>(), NivaloCliWifiScanSchema, requestId.c_str(), true);
        nivaloCliWifiScanNetworkMembers(document.as<JsonObject>(), 15U, quotes.c_str(), -128, true);
        scan = std::max(scan, frameLength(document, "a wifi-scan network"));
    }
    std::cout << "longest frames: identify " << identify << " (with a device " << identifyWithDevice << "), claim " << claim
              << ", provision " << provision << ", setup code " << setupCode << ", info " << info << ", wifi-scan " << scan
              << ", of " << NivaloCliReplyWriter::Capacity << "\n";
}

int main()
{
    checkValue();
    worstCaseFrames();
    middleLossFailsTheCheck();
    acceptedTailLost();
    cutAtEveryByte();
    hostStillNotReading();
    cutConsoleLine();
    randomLossesWithTheConsole();
    identifyReplies();
    std::cout << "CLI replies: every reply that reaches the host whole is a line of its own, and every line the CLI verifies a reply as sent\n";
    return 0;
}

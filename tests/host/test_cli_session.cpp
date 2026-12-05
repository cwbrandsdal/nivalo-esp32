// The setup protocol on two streams at once (NivaloCliSession.h), as on an ESP32-S3 or C3 whose USB
// and UART0 are both served: partial frames on one never feed the other, every reply goes to the
// stream and request ID that started it, one change at a time across both streams and the setup page
// (another is refused before its handler runs, so nothing reaches NVS), a stalled or vanished stream
// never holds up the other one, and a whole request sent in one burst fits the receive buffer the SDK
// gives its streams.

#include "NivaloCliSession.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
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

// A serial stream. input waits until read; receiveCapacity bounds what it buffers (bytes the host
// sends beyond it are lost, as USB Serial/JTAG's interrupt handler drops them). wire is what the
// host has received; room is what the stream takes now, refilled by the host reading (hostReads()).
// Unplugged, it reads nothing, takes nothing and has no room.
struct FakePort
{
    std::string input;
    size_t readAt = 0U;
    size_t receiveCapacity = SIZE_MAX;
    size_t lost = 0U;
    std::string wire;
    size_t room = 256U;
    size_t capacity = 256U;
    bool plugged = true;
    unsigned writes = 0U;

    // The host sends bytes in one burst.
    void send(const std::string &bytes)
    {
        const size_t buffered = input.size() - readAt;
        const size_t fits = receiveCapacity - buffered < bytes.size() ? receiveCapacity - buffered : bytes.size();
        input += bytes.substr(0U, fits);
        lost += bytes.size() - fits;
    }
    int available() const { return plugged ? (int)(input.size() - readAt) : 0; }
    int read()
    {
        if (!plugged || readAt >= input.size()) return -1;
        return (unsigned char)input[readAt++];
    }
    int availableForWrite() const { return plugged ? (int)room : 0; }
    size_t write(const uint8_t *data, size_t length)
    {
        ++writes;
        if (!plugged) return 0U;
        const size_t taken = length < room ? length : room;
        wire.append(reinterpret_cast<const char *>(data), taken);
        room -= taken;
        return taken;
    }
    void hostReads() { room = capacity; }
    // What the stream held is gone with it.
    void unplug()
    {
        plugged = false;
        input.clear();
        readAt = 0U;
    }
};

// Time moves only when the test says so, or when drain() waits.
struct FakeClock
{
    uint32_t now = 1000U;
    uint32_t waits = 0U;
    uint32_t nowMs() const { return now; }
    void wait()
    {
        ++now;
        ++waits;
    }
};

typedef NivaloCliSession<FakePort, FakeClock> Session;
const size_t MaximumLength = NivaloCliProvisioningPolicy::MaximumLineLength;

enum Held
{
    HELD_CLAIM = 1,
    HELD_PROVISION = 2,
    HELD_WIFI = 3
};

// Does what NivaloProvisioning does with each request: reads answered at once, a claim or provision
// held (answered later), a setup code answered at once.
struct Handler
{
    Session &session;
    std::vector<size_t> started;
    std::vector<std::string> reads, mutations;
    explicit Handler(Session &owner) : session(owner) {}

    void cliRequestStarted(size_t stream) { started.push_back(stream); }
    void cliRead(size_t stream, const char *schema, const char *requestId, JsonObject)
    {
        reads.push_back(std::to_string(stream) + ":" + requestId);
        (void)session.replyHead(stream, schema, requestId, true);
    }
    void cliMutate(size_t stream, const char *schema, const char *requestId, JsonObject)
    {
        mutations.push_back(std::to_string(stream) + ":" + requestId);
        if (strcmp(schema, NivaloCliClaimSchema) == 0)
            require(session.hold(stream, requestId, HELD_CLAIM), "a claim couldn't be held");
        else if (strcmp(schema, NivaloCliProvisionSchema) == 0)
            require(session.hold(stream, requestId, HELD_PROVISION), "a provision couldn't be held");
        else
            (void)session.replyHead(stream, schema, requestId, true);
    }
};

std::string requestId(char digit) { return std::string(32U, digit); }

std::string request(const char *schema, char digit)
{
    return std::string("{\"schema\":\"") + schema + "\",\"requestId\":\"" + requestId(digit) + "\"}\n";
}

// A reply as the host verifies it: its JSON and check, and the members every reply starts with.
struct Reply
{
    std::string schema, requestId;
    bool ok = false;
};

std::vector<Reply> replies(const std::string &wire, const std::string &context)
{
    std::vector<Reply> found;
    size_t start = 0U;
    while (start < wire.size())
    {
        size_t end = wire.find('\n', start);
        require(end != std::string::npos, context + ": a reply without its line end: " + wire.substr(start));
        const std::string line = wire.substr(start, end - start);
        start = end + 1U;
        if (line.empty()) continue;
        const size_t star = line.rfind('*');
        require(star != std::string::npos && star + 5U == line.size(), context + ": a line without a check: " + line);
        char check[5];
        snprintf(check, sizeof(check), "%04x", (unsigned)nivaloCliCrc16(line.data(), star));
        require(line.compare(star + 1U, 4U, check) == 0, context + ": a reply whose check fails: " + line);
        StaticJsonDocument<512> document;
        require(deserializeJson(document, line.substr(0U, star)) == DeserializationError::Ok, context + ": not JSON: " + line);
        Reply reply;
        reply.schema = document["schema"].as<std::string>();
        reply.requestId = document["requestId"].as<std::string>();
        reply.ok = document["ok"].as<bool>();
        found.push_back(reply);
    }
    return found;
}

bool exactly(const std::vector<Reply> &got, const std::vector<Reply> &expected)
{
    if (got.size() != expected.size()) return false;
    for (size_t index = 0U; index < got.size(); ++index)
        if (got[index].schema != expected[index].schema || got[index].requestId != expected[index].requestId ||
            got[index].ok != expected[index].ok)
            return false;
    return true;
}

Reply expect(const char *schema, char digit, bool ok)
{
    Reply reply;
    reply.schema = schema;
    reply.requestId = requestId(digit);
    reply.ok = ok;
    return reply;
}

struct Bench
{
    FakePort usb, uart;
    std::vector<char> usbBuffer = std::vector<char>(MaximumLength + 1U);
    std::vector<char> uartBuffer = std::vector<char>(MaximumLength + 1U);
    Session session;
    Handler handler{session};
    Bench()
    {
        require(session.add(&usb, usbBuffer.data(), true) && session.add(&uart, uartBuffer.data(), true), "test setup");
        require(!session.add(&usb, usbBuffer.data(), true), "a stream was added twice");
    }
    void poll(unsigned times = 1U)
    {
        for (unsigned index = 0U; index < times; ++index) session.poll(handler);
    }
};

// Halves of different requests arrive on the two streams in turn, across polls: each stream's request
// is answered whole on that stream; a stream that got only the tail of a frame answers nothing; a
// partial frame is wiped once its deadline passes; a stream flooded with bytes leaves the other one
// answered on the same poll.
void interleavedPartialFrames()
{
    Bench bench;
    const std::string usbRequest = request(NivaloCliIdentifySchema, 'a');
    const std::string uartRequest = request(NivaloCliInfoSchema, 'b');
    for (size_t at = 0U; at < usbRequest.size() || at < uartRequest.size(); at += 7U)
    {
        if (at < usbRequest.size()) bench.usb.send(usbRequest.substr(at, 7U));
        bench.poll();
        if (at < uartRequest.size()) bench.uart.send(uartRequest.substr(at, 7U));
        bench.poll();
    }
    require(exactly(replies(bench.usb.wire, "usb"), {expect(NivaloCliIdentifySchema, 'a', true)}),
            "interleaved: the USB stream's reply is not its own: " + bench.usb.wire);
    require(exactly(replies(bench.uart.wire, "uart"), {expect(NivaloCliInfoSchema, 'b', true)}),
            "interleaved: the UART stream's reply is not its own: " + bench.uart.wire);
    require(bench.handler.reads.size() == 2U && bench.handler.started.size() == 2U, "interleaved: test setup");

    // The head of a request on one stream and its tail on the other make no request.
    bench.usb.wire.clear();
    bench.uart.wire.clear();
    const std::string split = request(NivaloCliIdentifySchema, 'c');
    bench.usb.send(split.substr(0U, 40U));
    bench.uart.send(split.substr(40U));
    bench.poll(3U);
    require(bench.usb.wire.empty() && bench.uart.wire.empty() && bench.handler.reads.size() == 2U,
            "a request split across the two streams was answered");
    // The USB stream's partial frame is wiped at its deadline and never completes another one.
    require(memcmp(bench.usbBuffer.data(), split.data(), 40U) == 0, "test setup: the partial frame isn't buffered");
    bench.session.clock().now += NivaloCliProvisioningPolicy::FrameTimeoutMs;
    bench.poll();
    for (size_t index = 0U; index < 40U; ++index)
        require(bench.usbBuffer[index] == '\0', "an expired partial frame was left in its buffer");
    bench.usb.send(request(NivaloCliIdentifySchema, 'd'));
    bench.poll();
    require(exactly(replies(bench.usb.wire, "usb after expiry"), {expect(NivaloCliIdentifySchema, 'd', true)}),
            "after an expired partial frame the next request isn't answered alone: " + bench.usb.wire);

    // A stream flooded with bytes doesn't starve the other: 256 bytes of it per poll, then the other.
    Bench flooded;
    flooded.usb.send(std::string(100000U, 'x'));
    flooded.uart.send(request(NivaloCliIdentifySchema, 'e'));
    flooded.poll();
    require(exactly(replies(flooded.uart.wire, "uart beside a flood"), {expect(NivaloCliIdentifySchema, 'e', true)}),
            "a flooded stream held up the other one's request");
    require(flooded.usb.readAt == Session::BytesPerPass, "a stream was read past its budget in one poll");
}

// A claim held on USB: reads on either stream are answered; mutations on either stream are refused on
// their own stream with their own request ID and never reach the handler; the claim's reply goes to
// USB with the claim's request ID; then UART's claim gets through.
void crossStreamRoutingAndRefusals()
{
    Bench bench;
    bench.usb.send(request(NivaloCliClaimSchema, '1'));
    bench.poll();
    require(bench.session.held() && bench.session.holder() == 0U && bench.session.heldKind() == HELD_CLAIM &&
                bench.usb.wire.empty(),
            "the claim isn't held, or was answered before it was done");
    bench.uart.send(request(NivaloCliIdentifySchema, '2') + request(NivaloCliClaimSchema, '3') +
                    request(NivaloCliProvisionSchema, '4'));
    bench.usb.send(request(NivaloCliSetupCodeSchema, '6') + request(NivaloCliInfoSchema, '7'));
    bench.poll(2U);
    bench.uart.hostReads();
    bench.uart.send(request(NivaloCliSetupCodeSchema, '5'));
    bench.poll();
    require(bench.handler.mutations.size() == 1U, "a competing mutation reached its handler");
    require(exactly(replies(bench.uart.wire, "uart"),
                    {expect(NivaloCliIdentifySchema, '2', true), expect(NivaloCliClaimSchema, '3', false),
                     expect(NivaloCliProvisionSchema, '4', false), expect(NivaloCliSetupCodeSchema, '5', false)}),
            "UART's replies while USB holds a claim: " + bench.uart.wire);
    require(exactly(replies(bench.usb.wire, "usb"),
                    {expect(NivaloCliSetupCodeSchema, '6', false), expect(NivaloCliInfoSchema, '7', true)}),
            "USB's replies while it holds a claim: " + bench.usb.wire);

    // The claim is done: its reply goes to USB, with its request ID, and the session is free.
    bench.usb.wire.clear();
    bench.uart.wire.clear();
    bench.usb.hostReads();
    StaticJsonDocument<192> done;
    nivaloCliReplyHead(done.to<JsonObject>(), NivaloCliClaimSchema, bench.session.heldRequestId(), true);
    require(bench.session.replyToHolder(done), "the held claim's reply wasn't queued");
    bench.session.release();
    require(exactly(replies(bench.usb.wire, "usb"), {expect(NivaloCliClaimSchema, '1', true)}) && bench.uart.wire.empty(),
            "the claim's reply didn't go to the stream and request ID that started it");
    require(!bench.session.busy() && bench.session.heldRequestId() == NULL, "the released claim still holds the session");
    bench.uart.send(request(NivaloCliClaimSchema, '8'));
    bench.poll();
    require(bench.handler.mutations.size() == 2U && bench.handler.mutations[1] == "1:" + requestId('8') &&
                bench.session.holder() == 1U,
            "a claim after the first one was done didn't get through");

    // A restart about to happen: every mutation refused, reads still answered.
    Bench closing;
    closing.session.closeMutations();
    closing.usb.send(request(NivaloCliClaimSchema, '9') + request(NivaloCliIdentifySchema, 'a'));
    closing.poll();
    require(closing.handler.mutations.empty() &&
                exactly(replies(closing.usb.wire, "closing"),
                        {expect(NivaloCliClaimSchema, '9', false), expect(NivaloCliIdentifySchema, 'a', true)}),
            "a mutation was let through while the board is about to restart");
}

// A port that takes no changes (the S2's USB with a receive queue too small for a whole request):
// identify and info answered, every change refused there with its reason before its handler runs,
// while the other stream takes changes as before.
void readOnlyStreamRefusesChanges()
{
    Bench bench;
    require(bench.session.refuseChanges(0U, NivaloCliReasonReadOnlyPort) &&
                bench.session.changesRefused(0U) == NivaloCliReasonReadOnlyPort && bench.session.changesRefused(1U) == NULL,
            "test setup");
    // One at a time, the host reading every reply.
    const char *schemas[] = {NivaloCliIdentifySchema, NivaloCliClaimSchema, NivaloCliProvisionSchema,
                             NivaloCliSetupCodeSchema, NivaloCliInfoSchema};
    for (size_t index = 0U; index < 5U; ++index)
    {
        bench.usb.send(request(schemas[index], (char)('1' + index)));
        bench.poll(2U);
        bench.usb.hostReads();
    }
    require(bench.handler.mutations.empty() && bench.handler.reads.size() == 2U && !bench.session.busy(),
            "a change on a read-only port reached its handler, or a read didn't");
    require(exactly(replies(bench.usb.wire, "read-only"),
                    {expect(NivaloCliIdentifySchema, '1', true), expect(NivaloCliClaimSchema, '2', false),
                     expect(NivaloCliProvisionSchema, '3', false), expect(NivaloCliSetupCodeSchema, '4', false),
                     expect(NivaloCliInfoSchema, '5', true)}),
            "the read-only port's replies: " + bench.usb.wire);
    // Each refusal names the reason; the reads carry none.
    size_t reasons = 0U;
    for (size_t at = bench.usb.wire.find("\"reason\":\"read-only-port\""); at != std::string::npos;
         at = bench.usb.wire.find("\"reason\":\"read-only-port\"", at + 1U))
        ++reasons;
    require(reasons == 3U, "the refusals don't all give the read-only port as their reason: " + bench.usb.wire);
    bench.uart.send(request(NivaloCliClaimSchema, '6'));
    bench.poll();
    require(bench.handler.mutations.size() == 1U && bench.session.holder() == 1U, "UART's claim didn't get through");
    // reset() forgets it with the streams.
    bench.session.reset();
    require(bench.session.add(&bench.usb, bench.usbBuffer.data(), true) && bench.session.changesRefused(0U) == NULL,
            "a reset session kept a stream's refusal");
}

// The stock streams' frame buffers, as NivaloProvisioning::begin() gets them: UART0's first, so when
// memory runs out after it the USB port is left out and UART0 is served alone, changes included;
// without UART0's there is no setup stream at all.
void uart0NeverWaitsOnUsbsBuffer()
{
    for (int allowed = 0; allowed <= 2; ++allowed)
    {
        FakePort usb, uart;
        std::vector<std::unique_ptr<char[]>> pool;
        int left = allowed;
        const auto allocate = [&]() -> char * {
            if (left-- <= 0) return NULL;
            pool.emplace_back(new char[MaximumLength + 1U]);
            return pool.back().get();
        };
        FakePort *streams[2] = {&usb, &uart};
        char *buffers[2] = {NULL, NULL};
        const size_t count = nivaloCliStockBuffers(streams, buffers, 2U, allocate);
        require(count == (size_t)allowed, "stock streams with " + std::to_string(allowed) + " buffers: " + std::to_string(count));
        if (allowed == 0) continue;
        require(streams[allowed - 1] == &uart && buffers[allowed - 1] != NULL, "UART0 didn't keep its buffer");
        if (allowed == 1) require(streams[0] == &uart && streams[1] == NULL && buffers[1] == NULL, "USB wasn't left out");
        // Registered as provisioning does: UART0 answers and takes a claim.
        Session session;
        for (size_t index = 0U; index < count; ++index)
            require(session.add(streams[index], buffers[index], true), "test setup");
        Handler handler(session);
        uart.send(request(NivaloCliIdentifySchema, '1'));
        session.poll(handler);
        uart.hostReads();
        uart.send(request(NivaloCliClaimSchema, '2'));
        session.poll(handler);
        require(handler.reads.size() == 1U && handler.mutations.size() == 1U && session.holder() == count - 1U,
                "UART0 isn't served after the USB port's buffer ran out");
    }
    // One stream: it needs its buffer.
    FakePort only;
    FakePort *streams[2] = {&only, NULL};
    char *buffers[2] = {NULL, NULL};
    require(nivaloCliStockBuffers(streams, buffers, 1U, []() -> char * { return NULL; }) == 0U,
            "a stream without its buffer was counted");
}

// The setup page's claim or Wi-Fi change holds the same gate as a USB one, in both orders: a page
// change in progress refuses USB changes (before their handler, so before any NVS read), and a USB
// change in progress makes the page's attempt find the session busy.
void setupPageAndUsbShareTheGate()
{
    for (int kind : {(int)HELD_CLAIM, (int)HELD_WIFI})
    {
        Bench bench;
        require(bench.session.hold(Session::NoStream, NULL, kind) && bench.session.busy() &&
                    bench.session.holder() == Session::NoStream && bench.session.heldRequestId() == NULL,
                "the setup page's change couldn't hold the gate");
        bench.usb.send(request(NivaloCliClaimSchema, '1') + request(NivaloCliIdentifySchema, '2'));
        bench.uart.send(request(NivaloCliProvisionSchema, '3') + request(NivaloCliSetupCodeSchema, '4'));
        bench.poll(2U);
        require(bench.handler.mutations.empty(), "a USB change reached its handler during the setup page's change");
        require(exactly(replies(bench.usb.wire, "usb"),
                        {expect(NivaloCliClaimSchema, '1', false), expect(NivaloCliIdentifySchema, '2', true)}) &&
                    exactly(replies(bench.uart.wire, "uart"),
                            {expect(NivaloCliProvisionSchema, '3', false), expect(NivaloCliSetupCodeSchema, '4', false)}),
                "USB during the setup page's change: " + bench.usb.wire + " / " + bench.uart.wire);
        StaticJsonDocument<64> nothing;
        require(!bench.session.replyToHolder(nothing), "a change no stream started was answered on a stream");
        bench.session.release();
        require(!bench.session.busy(), "the setup page's change still holds the gate");
    }
    // USB first: the page's change can't take the gate.
    Bench bench;
    bench.usb.send(request(NivaloCliClaimSchema, '5'));
    bench.poll();
    require(bench.session.busy() && !bench.session.hold(Session::NoStream, NULL, HELD_WIFI),
            "the setup page took the gate while a USB claim held it");
    require(bench.session.holder() == 0U && bench.session.heldKind() == HELD_CLAIM, "the USB claim lost the gate");
}

// A provision held on USB (waiting for the identity gate): both streams go on being read, reads are
// answered there, and a mutation on its own stream is refused at once, not queued behind it. USB is
// then unplugged: the reply, when the gate opens, is dropped at its deadline without anything waiting
// for it, and nothing else is affected.
void heldProvisionAndUnplug()
{
    Bench bench;
    bench.usb.send(request(NivaloCliProvisionSchema, '1'));
    bench.poll();
    require(bench.session.held() && bench.session.heldKind() == HELD_PROVISION && bench.usb.wire.empty(),
            "the provision isn't held");
    bench.usb.send(request(NivaloCliIdentifySchema, '2') + request(NivaloCliSetupCodeSchema, '3'));
    bench.uart.send(request(NivaloCliIdentifySchema, '4') + request(NivaloCliProvisionSchema, '5'));
    bench.poll(2U);
    require(exactly(replies(bench.usb.wire, "usb"),
                    {expect(NivaloCliIdentifySchema, '2', true), expect(NivaloCliSetupCodeSchema, '3', false)}),
            "USB while it holds a provision: " + bench.usb.wire);
    require(exactly(replies(bench.uart.wire, "uart"),
                    {expect(NivaloCliIdentifySchema, '4', true), expect(NivaloCliProvisionSchema, '5', false)}),
            "UART while USB holds a provision: " + bench.uart.wire);
    require(bench.handler.mutations.size() == 1U, "a mutation reached its handler during the held provision");

    bench.usb.unplug();
    StaticJsonDocument<192> answer;
    nivaloCliReplyHead(answer.to<JsonObject>(), NivaloCliProvisionSchema, bench.session.heldRequestId(), true);
    const uint32_t waits = bench.session.clock().waits;
    require(bench.session.replyToHolder(answer), "the reply wasn't queued");
    bench.session.release();
    require(bench.session.clock().waits == waits, "a reply to an unplugged stream waited");
    require(!bench.session.busy() && bench.session.heldRequestId() == NULL, "the provision still holds the session");
    // Its deadline passes while UART carries on; then it is dropped and counted.
    bench.uart.wire.clear();
    bench.uart.hostReads();
    bench.session.clock().now += Session::WriteDeadlineMs;
    bench.uart.send(request(NivaloCliProvisionSchema, '6'));
    bench.poll();
    require(bench.session.idle() && bench.session.takeCutReplies() == 1U, "the unplugged stream's reply wasn't dropped");
    require(bench.handler.mutations.size() == 2U && bench.handler.mutations[1] == "1:" + requestId('6'),
            "UART's provision didn't get through after USB's was given up");
    bench.session.release();
    // USB plugged in again: a new request there is answered there.
    bench.usb.plugged = true;
    bench.usb.wire.clear();
    bench.usb.hostReads();
    bench.usb.send(request(NivaloCliIdentifySchema, '7'));
    bench.poll();
    require(exactly(replies(bench.usb.wire, "usb again"), {expect(NivaloCliIdentifySchema, '7', true)}),
            "USB plugged in again isn't answered: " + bench.usb.wire);
}

// A USB host that stops reading never holds up UART0: its reply waits in its own queue while a UART
// request is answered on the same poll, and nothing waits. When the host reads again the reply goes
// out whole; a 64-byte FIFO (TinyUSB) gets it in pieces. A sketch's own stream gets one write.
void stalledStreamNeverHoldsUpTheOther()
{
    Bench bench;
    bench.usb.room = 0U;
    bench.usb.send(request(NivaloCliIdentifySchema, '1'));
    bench.uart.send(request(NivaloCliIdentifySchema, '2'));
    bench.poll();
    require(exactly(replies(bench.uart.wire, "uart"), {expect(NivaloCliIdentifySchema, '2', true)}),
            "UART wasn't answered while USB is stalled");
    require(bench.usb.wire.empty() && !bench.session.idle() && bench.session.clock().waits == 0U,
            "the stalled stream's reply was written, lost or waited for");
    bench.usb.capacity = 64U;
    for (int pass = 0; pass < 4; ++pass)
    {
        bench.usb.hostReads();
        bench.poll();
    }
    require(exactly(replies(bench.usb.wire, "usb"), {expect(NivaloCliIdentifySchema, '1', true)}) && bench.session.idle(),
            "the stalled stream's reply didn't go out whole once the host read: " + bench.usb.wire);
    require(bench.session.takeCutReplies() == 0U, "a reply that went out was counted as cut");

    FakePort sketch;
    std::vector<char> buffer(MaximumLength + 1U);
    Session own;
    require(own.add(&sketch, buffer.data(), false), "test setup");
    Handler ownHandler(own);
    sketch.send(request(NivaloCliIdentifySchema, '3'));
    own.poll(ownHandler);
    require(sketch.writes == 1U && exactly(replies(sketch.wire, "sketch"), {expect(NivaloCliIdentifySchema, '3', true)}),
            "a sketch's stream wasn't written in one write");

    // drain() before a restart waits for the host, but never past its deadline.
    Bench restart;
    restart.usb.room = 0U;
    restart.usb.send(request(NivaloCliIdentifySchema, '4'));
    restart.poll();
    const uint32_t until = restart.session.clock().now + 30U;
    restart.session.drain(until);
    require(restart.session.clock().now == until && !restart.session.idle(), "drain() didn't stop at its deadline");
}

// A provision as the platform CLI writes it (System.Text.Json: "<", ">", "&", "'" and non-ASCII as
// six-byte \uXXXX escapes), every field at the SDK's limit. escapeAll: every character of every field
// is one the CLI escapes; otherwise only the user's Wi-Fi fields are, and the MQTT values are what
// the backend issues (plain ASCII identifiers and a base64url password).
std::string cliProvision(bool escapeAll)
{
    const auto escaped = [](size_t bytes) {
        std::string text;
        for (size_t index = 0U; index < bytes; ++index) text += "\\u003C";
        return text;
    };
    const auto field = [&](size_t bytes, bool escape) { return escape ? escaped(bytes) : std::string(bytes, 'a'); };
    std::string host;
    while (host.size() + 64U <= 253U) host += std::string(63U, 'h') + ".";
    host += std::string(253U - host.size(), 'h');
    return std::string("{\"schema\":\"") + NivaloCliProvisionSchema + "\",\"requestId\":\"" + requestId('f') +
           "\",\"wifi\":{\"ssid\":\"" + escaped(32U) + "\",\"password\":\"" + escaped(63U) +
           "\"},\"mqtt\":{\"deviceId\":\"ffffffff-ffff-4fff-bfff-ffffffffffff\",\"host\":\"" + host +
           "\",\"port\":8884,\"useTls\":true,\"clientId\":\"" + field(128U, escapeAll) + "\",\"username\":\"" +
           field(128U, escapeAll) + "\",\"password\":\"" + field(512U, escapeAll) + "\"}}\n";
}

// The frame limit holds every request built from backend-issued credentials, whatever the user's Wi-Fi
// name and password: it arrives whole in one burst into a stream that buffers ReceiveBufferBytes (as
// the SDK sizes its ports; USB Serial/JTAG drops what doesn't fit, TinyUSB CDC after ten ticks without
// room), and is lost into a 256-byte one. A request over the limit (every MQTT value escaped too) is
// refused with ok:false and counted, never handed to a handler.
void requestsAndTheFrameLimit()
{
    const std::string fits = cliProvision(false);
    const std::string over = cliProvision(true);
    require(fits.size() - 1U <= NivaloCliProvisioningPolicy::MaximumLineLength && over.size() - 1U > NivaloCliProvisioningPolicy::MaximumLineLength,
            "test setup: request sizes " + std::to_string(fits.size()) + " and " + std::to_string(over.size()));
    std::cout << "provision with backend-issued credentials: " << fits.size() - 1U << " bytes; everything escaped: "
              << over.size() - 1U << " bytes; limit " << NivaloCliProvisioningPolicy::MaximumLineLength << "\n";
    for (size_t capacity : {NivaloCliProvisioningPolicy::ReceiveBufferBytes, (size_t)256U})
    {
        Bench bench;
        bench.usb.receiveCapacity = capacity;
        bench.usb.send(fits);
        for (int pass = 0; pass < 20; ++pass) bench.poll();
        const bool whole = bench.handler.mutations.size() == 1U && bench.usb.lost == 0U;
        require(whole == (capacity == NivaloCliProvisioningPolicy::ReceiveBufferBytes),
                "a whole request in one burst into a " + std::to_string(capacity) + "-byte receive buffer: " +
                    (whole ? "arrived" : "was lost"));
    }
    Bench bench;
    bench.usb.receiveCapacity = SIZE_MAX;
    bench.usb.send(over);
    for (int pass = 0; pass < 40; ++pass) bench.poll();
    require(bench.handler.mutations.empty() && bench.session.takeOversizedRequests() == 1U,
            "a request over the frame limit reached its handler or wasn't counted");
    require(exactly(replies(bench.usb.wire, "oversized"), {expect(NivaloCliProvisionSchema, 'f', false)}),
            "a request over the frame limit wasn't refused on its stream: " + bench.usb.wire);
}

// Each queued reply keeps its own deadline: a reply the stalled host never took isn't written after its
// deadline, and a later reply neither extends it nor waits for it. A stream that queues what it is given
// is told each frame's deadline before the frame's bytes.
std::vector<uint32_t> hintedDeadlines;
void recordDeadline(FakePort *, uint32_t deadline) { hintedDeadlines.push_back(deadline); }

void eachReplyKeepsItsDeadline()
{
    FakePort usb;
    usb.room = 0U;
    std::vector<char> buffer(MaximumLength + 1U);
    Session session;
    require(session.add(&usb, buffer.data(), true, recordDeadline), "test setup");
    Handler handler(session);
    const uint32_t first = session.clock().now;
    usb.send(request(NivaloCliIdentifySchema, '1'));
    session.poll(handler);
    session.clock().now += 200U;
    usb.send(request(NivaloCliIdentifySchema, '2'));
    session.poll(handler);
    // The first reply's deadline passes; the second's hasn't. The host reads again.
    session.clock().now = first + Session::WriteDeadlineMs;
    usb.hostReads();
    session.poll(handler);
    require(exactly(replies(usb.wire, "deadlines"), {expect(NivaloCliIdentifySchema, '2', true)}),
            "a reply was written after its deadline, or the next one waited for it: " + usb.wire);
    require(session.takeCutReplies() == 1U && session.idle(), "the expired reply wasn't counted as cut");
    require(!hintedDeadlines.empty() && hintedDeadlines.back() == first + 200U + Session::WriteDeadlineMs,
            "the stream wasn't told the frame's own deadline");
}

// identify's device hint (a USB provision would be admitted for that device) is withheld while the gate
// is held: during the setup page's Wi-Fi change and during a held provision. Idle, it is there.
void identifyHintFollowsTheGate()
{
    const char *const journal = "7c9e6679-7425-40de-944b-e07fc1f90ae7";
    const auto identify = [&](Session &session) {
        // The document keeps pointers to the strings it is given: this one outlives the serialisation.
        const std::string id = requestId('1');
        StaticJsonDocument<384> reply;
        nivaloCliReplyHead(reply.to<JsonObject>(), NivaloCliIdentifySchema, id.c_str(), true);
        NivaloCliIdentity identity = {"FF:FF:FF:FF:FF:FF", "esp32-ffffffffffff", "production", "ok", NULL,
                                      session.provisionableDeviceId(journal)};
        nivaloCliIdentityMembers(reply.as<JsonObject>(), identity);
        std::string text;
        serializeJson(reply, text);
        return text;
    };
    Bench idle;
    const std::string idleReply = identify(idle.session);
    require(idleReply.find("\"device\":\"7c9e6679\"") != std::string::npos, "an idle board didn't advertise its device");
    Bench wifi;
    require(wifi.session.hold(Session::NoStream, NULL, HELD_WIFI), "test setup");
    Bench provision;
    provision.usb.send(request(NivaloCliProvisionSchema, '2'));
    provision.poll();
    require(provision.session.heldKind() == HELD_PROVISION, "test setup: the provision isn't held");
    for (Session *busy : {&wifi.session, &provision.session})
    {
        const std::string reply = identify(*busy);
        require(reply.find("\"device\"") == std::string::npos, "a busy board advertised its device: " + reply);
    }
    wifi.session.release();
    require(identify(wifi.session) == idleReply, "the idle reply changed once the gate was released");
}
// A second begin() starts from nothing: no old stream, hold, queued reply or partial frame is kept.
void resetForgetsEverything()
{
    Bench bench;
    bench.usb.room = 0U;
    bench.usb.send(request(NivaloCliClaimSchema, '1') + request(NivaloCliIdentifySchema, '2'));
    bench.uart.send(request(NivaloCliIdentifySchema, '3').substr(0U, 30U));
    bench.poll();
    require(bench.session.busy() && !bench.session.idle(), "test setup");
    bench.session.reset();
    require(bench.session.count() == 0U && !bench.session.busy() && bench.session.idle() &&
                bench.session.heldRequestId() == NULL,
            "reset() kept a stream, a hold or a queued reply");
    for (size_t index = 0U; index < 30U; ++index)
        require(bench.uartBuffer[index] == '\0', "reset() left a partial frame in its buffer");
    FakePort other;
    require(bench.session.add(&other, bench.usbBuffer.data(), true) && !bench.session.add(&bench.uart, bench.usbBuffer.data(), true),
            "after reset() a buffer could be shared by two streams");
}

// How many replies on wire refuse with reason invalid.
size_t invalidRefusals(const std::string &wire)
{
    size_t found = 0U;
    for (size_t at = wire.find("\"reason\":\"invalid\""); at != std::string::npos; at = wire.find("\"reason\":\"invalid\"", at + 1U))
        ++found;
    return found;
}

// A request cut off before its line end stays as a partial frame, and the next request's line end
// completes it (#111). The joined frame runs neither request: it is refused invalid with the first
// request's schema and ID (the one the board would have run), and the second gets no answer, so its
// client times out and sends it again, which then runs alone. Where the object ends is ArduinoJson's
// reading of it, so braces and escaped quotes in a string don't end it, and whitespace after it (a
// space, a tab, the \r of a \r\n line end) changes nothing.
void joinedFramesRunNothing()
{
    const auto cut = [](const char *schema, char digit) {
        std::string text = request(schema, digit);
        text.pop_back();
        return text;
    };

    // A claim cut off before its line end, then an identify: the claim's code is never used.
    Bench bench;
    bench.usb.send(cut(NivaloCliClaimSchema, '1'));
    bench.poll();
    require(bench.usb.wire.empty() && bench.handler.mutations.empty(), "test setup: the cut-off claim ran on its own");
    bench.usb.send(request(NivaloCliIdentifySchema, '2'));
    bench.poll();
    require(bench.handler.mutations.empty() && bench.handler.reads.empty() && !bench.session.busy(),
            "a cut-off claim joined with the next request ran a request");
    require(exactly(replies(bench.usb.wire, "joined"), {expect(NivaloCliClaimSchema, '1', false)}) &&
                invalidRefusals(bench.usb.wire) == 1U,
            "a joined frame wasn't refused invalid with the first request's ID: " + bench.usb.wire);
    require(bench.session.takeOversizedRequests() == 0U, "a joined frame was counted as oversized");
    bench.usb.wire.clear();
    bench.usb.hostReads();
    bench.usb.send(request(NivaloCliIdentifySchema, '2'));
    bench.poll();
    require(exactly(replies(bench.usb.wire, "sent again"), {expect(NivaloCliIdentifySchema, '2', true)}) &&
                bench.handler.reads.size() == 1U,
            "the request sent again after a joined frame isn't answered: " + bench.usb.wire);

    // The other way round, on UART0: an identify cut off, then a claim; the claim never runs either.
    Bench reverse;
    reverse.uart.send(cut(NivaloCliIdentifySchema, '3') + request(NivaloCliClaimSchema, '4'));
    reverse.poll();
    require(reverse.handler.reads.empty() && reverse.handler.mutations.empty() && !reverse.session.busy() &&
                exactly(replies(reverse.uart.wire, "reverse"), {expect(NivaloCliIdentifySchema, '3', false)}),
            "a cut-off identify joined with a claim: " + reverse.uart.wire);

    // Whatever follows the object (another value, a stray brace, a check like a reply's) is refused the
    // same way; whitespace before or after it is answered as ever.
    const std::string identify = cut(NivaloCliIdentifySchema, '5');
    for (const char *tail : {"x", "}", " {", "\t1", " \"\"", "*29b1"})
    {
        Bench extra;
        extra.usb.send(identify + tail + "\n");
        extra.poll();
        require(extra.handler.reads.empty() && exactly(replies(extra.usb.wire, "extra"), {expect(NivaloCliIdentifySchema, '5', false)}),
                std::string("a request followed by \"") + tail + "\" was answered as a request: " + extra.usb.wire);
    }
    for (const char *tail : {"", " ", "\t", "  \t ", "\r", " \t\r"})
    {
        Bench spaced;
        spaced.usb.send(std::string(" \t") + identify + tail + "\n");
        spaced.poll();
        require(spaced.handler.reads.size() == 1U && invalidRefusals(spaced.usb.wire) == 0U &&
                    exactly(replies(spaced.usb.wire, "spaced"), {expect(NivaloCliIdentifySchema, '5', true)}),
                "a request with whitespace around it wasn't answered: " + spaced.usb.wire);
    }

    // Braces, quotes and backslashes in a string, as ArduinoJson reads them.
    const std::string tricky = std::string("{\"schema\":\"") + NivaloCliIdentifySchema + "\",\"requestId\":\"" + requestId('6') +
                               "\",\"note\":\"} {\\\"\\\\\"}";
    Bench strings;
    for (const char *tail : {" ", "}", "{\"x\":1}"})
    {
        strings.usb.send(tricky + tail + "\n");
        strings.poll();
        strings.usb.hostReads();
    }
    require(strings.handler.reads.size() == 1U &&
                exactly(replies(strings.usb.wire, "strings"), {expect(NivaloCliIdentifySchema, '6', true),
                                                               expect(NivaloCliIdentifySchema, '6', false),
                                                               expect(NivaloCliIdentifySchema, '6', false)}),
            "a string with braces and quotes was misread: " + strings.usb.wire);

    // A request cut off inside its JSON, then the next: not JSON, dropped without an answer, as before.
    Bench partial;
    partial.usb.send(request(NivaloCliClaimSchema, '7').substr(0U, 60U) + request(NivaloCliIdentifySchema, '8'));
    partial.poll();
    require(partial.handler.reads.empty() && partial.handler.mutations.empty() && partial.usb.wire.empty(),
            "a request cut off inside its JSON, joined with the next, was answered: " + partial.usb.wire);
    // The console's frame reset ("\0\n", at the start of every link) still ends a cut-off request before
    // the next one, which then runs alone.
    Bench reset;
    reset.usb.send(cut(NivaloCliClaimSchema, '9') + std::string(1U, '\0') + "\n" + request(NivaloCliIdentifySchema, 'a'));
    reset.poll();
    require(reset.handler.mutations.empty() && reset.handler.reads.size() == 1U &&
                exactly(replies(reset.usb.wire, "reset"), {expect(NivaloCliIdentifySchema, 'a', true)}),
            "after a frame reset the next request didn't run alone: " + reset.usb.wire);
}
} // namespace

int main()
{
    interleavedPartialFrames();
    crossStreamRoutingAndRefusals();
    readOnlyStreamRefusesChanges();
    uart0NeverWaitsOnUsbsBuffer();
    setupPageAndUsbShareTheGate();
    heldProvisionAndUnplug();
    stalledStreamNeverHoldsUpTheOther();
    requestsAndTheFrameLimit();
    eachReplyKeepsItsDeadline();
    identifyHintFollowsTheGate();
    resetForgetsEverything();
    joinedFramesRunNothing();
    std::cout << "CLI session: two streams, one change at a time with the setup page, every reply on the stream and "
                 "with the request ID that started it, nothing waits for a host\n";
    return 0;
}

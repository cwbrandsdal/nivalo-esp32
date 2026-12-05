// The setup protocol on two streams at once (NivaloCliSession.h), as on an ESP32-S3 or C3 whose USB
// and UART0 are both served: partial frames on one never feed the other, every reply goes to the
// stream and request ID that started it, one change at a time across both streams and the setup page
// (another is refused before its handler runs, so nothing reaches NVS), a stalled or vanished stream
// never holds up the other one, and a whole request sent in one burst fits the receive buffer the SDK
// gives its streams. NivaloProvisioning::begin() registers its streams once (start()): a second begin()
// changes nothing. A request over the frame limit, or a change on a port that takes none, is refused
// at once, also when its line end is lost. What info says of the claim after a failed save
// (NivaloClaimState).

#include "NivaloClaimState.h"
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
    std::string reason;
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
        if (!document["reason"].isNull()) reply.reason = document["reason"].as<std::string>();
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

// The SDK's stock streams as start() asks about them (NivaloProvisioning's StockCliPorts): every port
// here is one, and readOnly (when set) takes no changes.
struct StockPorts
{
    FakePort *readOnly = NULL;
    bool stock(FakePort *) const { return true; }
    const char *changesRefused(FakePort *port) const { return port == readOnly ? NivaloCliReasonReadOnlyPort : NULL; }
    Session::DeadlineHint deadlineHint() const { return NULL; }
};

// Frame buffers as NivaloProvisioning allocates them, the first left buffers ones succeeding.
struct Buffers
{
    std::vector<std::unique_ptr<char[]>> pool;
    int left = 2;
    unsigned calls = 0U;
    char *allocate()
    {
        ++calls;
        if (left-- <= 0) return NULL;
        pool.emplace_back(new char[MaximumLength + 1U]);
        return pool.back().get();
    }
};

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
}

// How many replies on wire refuse with reason.
size_t refusals(const std::string &wire, const std::string &reason)
{
    size_t found = 0U;
    for (const Reply &reply : replies(wire, "refusals"))
        if (!reply.ok && reply.reason == reason) ++found;
    return found;
}

// A claim as Add device sends it, its Wi-Fi name and password escaped by the CLI (System.Text.Json):
// 753 bytes and its line end, longer than the core's 256-byte USB receive queue.
std::string longClaim(char digit)
{
    std::string ssid, password;
    for (int index = 0; index < 32; ++index) ssid += "\\u003C";
    for (int index = 0; index < 63; ++index) password += "\\u003E";
    std::string claim = std::string("{\"schema\":\"") + NivaloCliClaimSchema + "\",\"requestId\":\"" + requestId(digit) +
                        "\",\"expectedHardwareId\":\"esp32-0123456789ab\",\"wifi\":{\"ssid\":\"" + ssid +
                        "\",\"password\":\"" + password + "\"},\"claim\":{\"code\":\"ABCD2345\"}}";
    claim += std::string(753U - claim.size(), ' ');
    return claim + "\n";
}

// A change on a port that takes none (the S2's USB with the core's 256-byte queue) is refused as soon
// as its schema and request ID are in, so a claim longer than the queue, whose line end is lost with
// its tail, is still answered: once, with its request ID and the port's reason, never by a handler.
// The rest of its frame is discarded: up to its line end when that arrives (the next request is then
// answered at once), else until the frame's deadline. A read is answered as ever, and a change whose
// schema and request ID don't come first is refused at its line end.
void readOnlyPortRefusesChangesEarly()
{
    const std::string claim = longClaim('1');
    require(claim.size() == 754U, "test setup: the claim is " + std::to_string(claim.size()) + " bytes");
    Bench lossy;
    require(lossy.session.refuseChanges(0U, NivaloCliReasonReadOnlyPort), "test setup");
    lossy.usb.receiveCapacity = 256U;
    lossy.usb.send(claim);
    require(lossy.usb.lost == claim.size() - 256U, "test setup: the queue didn't lose the claim's tail");
    lossy.poll(3U);
    require(lossy.handler.mutations.empty() &&
                exactly(replies(lossy.usb.wire, "lossy"), {expect(NivaloCliClaimSchema, '1', false)}) &&
                refusals(lossy.usb.wire, NivaloCliReasonReadOnlyPort) == 1U,
            "a long claim on a read-only port wasn't refused once with its reason: " + lossy.usb.wire);
    // Its line end never comes: the frame ends at its deadline, and the next request is answered.
    lossy.usb.wire.clear();
    lossy.usb.hostReads();
    lossy.session.clock().now += NivaloCliProvisioningPolicy::FrameTimeoutMs;
    lossy.poll();
    lossy.usb.send(request(NivaloCliIdentifySchema, '2'));
    lossy.poll();
    require(exactly(replies(lossy.usb.wire, "after the deadline"), {expect(NivaloCliIdentifySchema, '2', true)}),
            "the request after a refused claim's deadline wasn't answered: " + lossy.usb.wire);

    // The whole claim arrives (a host that sends slowly enough): one refusal, nothing at its line end,
    // and the request after it answered at once.
    Bench whole;
    require(whole.session.refuseChanges(0U, NivaloCliReasonReadOnlyPort), "test setup");
    whole.usb.send(claim + request(NivaloCliIdentifySchema, '3'));
    for (int pass = 0; pass < 6; ++pass)
    {
        whole.poll();
        whole.usb.hostReads();
    }
    require(whole.handler.mutations.empty() &&
                exactly(replies(whole.usb.wire, "whole"),
                        {expect(NivaloCliClaimSchema, '1', false), expect(NivaloCliIdentifySchema, '3', true)}),
            "a claim on a read-only port wasn't refused once, or the next request wasn't answered: " + whole.usb.wire);

    // The refusal goes before the claim's tail is read: the host gets it while it still sends.
    Bench early;
    require(early.session.refuseChanges(0U, NivaloCliReasonReadOnlyPort), "test setup");
    early.usb.send(claim.substr(0U, 120U));
    early.poll();
    require(exactly(replies(early.usb.wire, "early"), {expect(NivaloCliClaimSchema, '1', false)}),
            "a claim on a read-only port wasn't refused from its first 120 bytes: " + early.usb.wire);
    for (size_t index = 0U; index < 120U; ++index)
        require(early.usbBuffer[index] == '\0', "a refused claim was left in its frame buffer");

    // JSON whitespace between the members, however much (the request ID ends past byte 140 here): the
    // refusal still goes once they are in, also when the line end is lost.
    Bench spaced;
    require(spaced.session.refuseChanges(0U, NivaloCliReasonReadOnlyPort), "test setup");
    spaced.usb.receiveCapacity = 256U;
    const std::string padding(64U, ' ');
    const std::string spacedClaim = std::string("{ \"schema\" :") + padding + "\"" + NivaloCliClaimSchema + "\" ,\t\"requestId\": \"" +
                                    requestId('6') + "\"" + claim.substr(claim.find(",\"expectedHardwareId\""));
    require(spacedClaim.find(requestId('6')) + 33U > 140U && spacedClaim.size() > 256U, "test setup: the spaced claim");
    spaced.usb.send(spacedClaim);
    spaced.poll(3U);
    require(spaced.handler.mutations.empty() &&
                exactly(replies(spaced.usb.wire, "spaced"), {expect(NivaloCliClaimSchema, '6', false)}) &&
                refusals(spaced.usb.wire, NivaloCliReasonReadOnlyPort) == 1U,
            "a claim with whitespace between its members wasn't refused on a read-only port: " + spaced.usb.wire);

    // Its schema and request ID not first: refused at its line end, as before; a read is answered.
    Bench late;
    require(late.session.refuseChanges(0U, NivaloCliReasonReadOnlyPort), "test setup");
    late.usb.send(std::string("{\"part\":\"x\",\"schema\":\"") + NivaloCliClaimSchema + "\",\"requestId\":\"" +
                  requestId('4') + "\"}\n" + request(NivaloCliIdentifySchema, '5'));
    late.poll();
    require(late.handler.mutations.empty() && late.handler.reads.size() == 1U &&
                exactly(replies(late.usb.wire, "late"),
                        {expect(NivaloCliClaimSchema, '4', false), expect(NivaloCliIdentifySchema, '5', true)}) &&
                refusals(late.usb.wire, NivaloCliReasonReadOnlyPort) == 1U,
            "a change with its schema later, or a read, on a read-only port: " + late.usb.wire);
}

// The stock streams as NivaloProvisioning::begin() starts them (start()): UART0's frame buffer first,
// so when memory runs out after it the USB port is left out and UART0 is served alone, changes
// included; without UART0's there is no setup stream at all, and none is served. The session is
// started either way: a second start is refused.
void uart0NeverWaitsOnUsbsBuffer()
{
    const NivaloCliStart outcomes[] = {NIVALO_CLI_START_NO_STREAM, NIVALO_CLI_START_USB_LEFT_OUT, NIVALO_CLI_START_STARTED};
    for (int allowed = 0; allowed <= 2; ++allowed)
    {
        FakePort usb, uart;
        Buffers memory;
        memory.left = allowed;
        FakePort *streams[2] = {&usb, &uart};
        char *buffers[2] = {NULL, NULL};
        Session session;
        StockPorts ports;
        const NivaloCliStart started = session.start(streams, buffers, 2U, [&]() { return memory.allocate(); }, ports);
        require(started == outcomes[allowed], "stock streams with " + std::to_string(allowed) + " buffers: " + std::to_string(started));
        const size_t count = session.count();
        require(count == (size_t)allowed, "stock streams with " + std::to_string(allowed) + " buffers served " + std::to_string(count));
        require(session.start(streams, buffers, 2U, [&]() { return memory.allocate(); }, ports) == NIVALO_CLI_START_REPEATED &&
                    session.count() == count && memory.calls == 2U,
                "a second start wasn't refused, or allocated");
        if (allowed == 0) continue;
        require(session.port(count - 1U) == &uart && buffers[allowed - 1] != NULL, "UART0 didn't keep its buffer");
        if (allowed == 1) require(streams[0] == &uart && streams[1] == NULL && buffers[1] == NULL, "USB wasn't left out");
        // UART0 answers and takes a claim.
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
    Session alone;
    require(alone.start(streams, buffers, 1U, []() -> char * { return NULL; }, StockPorts()) == NIVALO_CLI_START_NO_STREAM &&
                alone.count() == 0U,
            "a stream without its buffer was served");
    // A stream that can't be added (twice the same port): none is served, nothing is left of the first.
    FakePort same;
    FakePort *twice[2] = {&same, &same};
    char *twiceBuffers[2] = {NULL, NULL};
    Buffers memory;
    Session refused;
    require(refused.start(twice, twiceBuffers, 2U, [&]() { return memory.allocate(); }, StockPorts()) ==
                    NIVALO_CLI_START_NO_STREAM &&
                refused.count() == 0U,
            "a session with a stream it couldn't add served the other");
    // No stream asked for (enableCliSerial off): started, none served.
    FakePort *nothing[2] = {NULL, NULL};
    char *noBuffers[2] = {NULL, NULL};
    Session off;
    require(off.start(nothing, noBuffers, 0U, []() -> char * { return NULL; }, StockPorts()) == NIVALO_CLI_START_STARTED &&
                off.count() == 0U,
            "a session with no stream didn't start");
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
std::string cliProvision(bool escapeAll, bool wifiFirst = false)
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
    const std::string correlation =
        std::string("\"schema\":\"") + NivaloCliProvisionSchema + "\",\"requestId\":\"" + requestId('f') + "\"";
    const std::string wifi = "\"wifi\":{\"ssid\":\"" + escaped(32U) + "\",\"password\":\"" + escaped(63U) + "\"}";
    return "{" + (wifiFirst ? wifi + "," + correlation : correlation + "," + wifi) +
           ",\"mqtt\":{\"deviceId\":\"ffffffff-ffff-4fff-bfff-ffffffffffff\",\"host\":\"" + host +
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
    // Over the limit, into the receive buffer the SDK gives its ports: the burst loses its tail and its
    // line end. It is refused on its first byte past the limit, once, too-large, with its request ID,
    // counted once and never handed to a handler; the frame ends at its deadline, and the next request
    // is answered.
    Bench finite;
    finite.usb.receiveCapacity = NivaloCliProvisioningPolicy::ReceiveBufferBytes;
    finite.usb.send(over);
    require(finite.usb.lost == over.size() - NivaloCliProvisioningPolicy::ReceiveBufferBytes, "test setup: nothing was lost");
    for (int pass = 0; pass < 40; ++pass) finite.poll();
    require(finite.handler.mutations.empty() && finite.session.takeOversizedRequests() == 1U,
            "a request over the frame limit reached its handler or wasn't counted");
    require(exactly(replies(finite.usb.wire, "oversized"), {expect(NivaloCliProvisionSchema, 'f', false)}) &&
                refusals(finite.usb.wire, NivaloCliReasonTooLarge) == 1U,
            "a request over the frame limit wasn't refused too-large on its stream: " + finite.usb.wire);
    finite.usb.wire.clear();
    finite.usb.hostReads();
    finite.session.clock().now += NivaloCliProvisioningPolicy::FrameTimeoutMs;
    finite.usb.send(request(NivaloCliIdentifySchema, '1'));
    finite.poll(2U);
    require(exactly(replies(finite.usb.wire, "after oversized"), {expect(NivaloCliIdentifySchema, '1', true)}) &&
                finite.session.takeOversizedRequests() == 0U,
            "the request after an oversized one's deadline wasn't answered: " + finite.usb.wire);

    // The refusal goes on the first byte past the limit, before the rest is read.
    Bench first;
    first.usb.send(over.substr(0U, MaximumLength + 1U));
    for (int pass = 0; pass < 20; ++pass) first.poll();
    require(exactly(replies(first.usb.wire, "first byte"), {expect(NivaloCliProvisionSchema, 'f', false)}),
            "a request over the limit wasn't refused on its first byte past it: " + first.usb.wire);
    for (size_t index = 0U; index < MaximumLength; ++index)
        require(first.usbBuffer[index] == '\0', "a refused oversized request was left in its frame buffer");

    // All of it arrives, its line end too: still one refusal, and the request after it is answered.
    Bench whole;
    whole.usb.send(over + request(NivaloCliIdentifySchema, '2'));
    for (int pass = 0; pass < 40; ++pass)
    {
        whole.poll();
        whole.usb.hostReads();
    }
    require(exactly(replies(whole.usb.wire, "whole"), {expect(NivaloCliProvisionSchema, 'f', false), expect(NivaloCliIdentifySchema, '2', true)}) &&
                whole.session.takeOversizedRequests() == 1U && whole.handler.mutations.empty(),
            "an oversized request with its line end: " + whole.usb.wire);

    // Its schema and request ID after another member (the Wi-Fi object first): found among the object's
    // members, and answered the same way. Those of a nested object don't count.
    Bench reordered;
    reordered.usb.receiveCapacity = NivaloCliProvisioningPolicy::ReceiveBufferBytes;
    reordered.usb.send(cliProvision(true, true));
    for (int pass = 0; pass < 40; ++pass) reordered.poll();
    require(exactly(replies(reordered.usb.wire, "reordered"), {expect(NivaloCliProvisionSchema, 'f', false)}) &&
                refusals(reordered.usb.wire, NivaloCliReasonTooLarge) == 1U && reordered.handler.mutations.empty(),
            "an oversized request with its schema and request ID after the Wi-Fi object: " + reordered.usb.wire);
    Bench nested;
    nested.usb.send(std::string("{\"note\":{\"schema\":\"") + NivaloCliIdentifySchema + "\",\"requestId\":\"" +
                    requestId('e') + "\",\"list\":[\"}\",{\"a\":\"\\\"]\"}]},\"n\":-1.5e3,\"t\":true,\"schema\":\"" +
                    NivaloCliProvisionSchema + "\",\"requestId\":\"" + requestId('f') + "\",\"pad\":\"" +
                    std::string(MaximumLength, 'x') + "\"}\n");
    for (int pass = 0; pass < 20; ++pass) nested.poll();
    require(exactly(replies(nested.usb.wire, "nested"), {expect(NivaloCliProvisionSchema, 'f', false)}),
            "an oversized request was answered with a nested object's schema or request ID: " + nested.usb.wire);

    // One without its schema and request ID in its first 4 KiB can't be answered: counted, nothing sent.
    Bench anonymous;
    anonymous.usb.send("{\"note\":\"" + std::string(MaximumLength, 'x') + "\",\"schema\":\"" + NivaloCliProvisionSchema +
                       "\",\"requestId\":\"" + requestId('f') + "\"}\n");
    for (int pass = 0; pass < 20; ++pass) anonymous.poll();
    require(anonymous.usb.wire.empty() && anonymous.session.takeOversizedRequests() == 1U,
            "an oversized request without its schema and request ID in its first bytes was answered, or not counted");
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
// A second begin() changes nothing (NivaloProvisioning refuses it before anything else; the session's
// start() refuses it too): the streams, the read-only port, a claim held on UART0 with its request ID,
// a reply queued for a USB host that isn't reading, and a request half read on UART0 all stay, and
// each goes on as if nothing had happened.
void secondStartChangesNothing()
{
    FakePort usb, uart;
    FakePort *streams[2] = {&usb, &uart};
    char *buffers[2] = {NULL, NULL};
    Buffers memory;
    StockPorts ports;
    ports.readOnly = &usb;
    Session session;
    require(session.start(streams, buffers, 2U, [&]() { return memory.allocate(); }, ports) == NIVALO_CLI_START_STARTED,
            "test setup: the first start");
    Handler handler(session);
    uart.send(request(NivaloCliClaimSchema, '1'));
    usb.room = 0U;
    usb.send(request(NivaloCliIdentifySchema, '2'));
    session.poll(handler);
    const std::string half = request(NivaloCliIdentifySchema, '3');
    uart.send(half.substr(0U, 30U));
    session.poll(handler);
    require(session.holder() == 1U && !session.idle() && usb.wire.empty(), "test setup");

    // begin() again, with other streams, buffers and ports.
    FakePort otherUsb, otherUart;
    FakePort *otherStreams[2] = {&otherUsb, &otherUart};
    char *otherBuffers[2] = {NULL, NULL};
    require(session.start(otherStreams, otherBuffers, 2U, [&]() { return memory.allocate(); }, StockPorts()) ==
                NIVALO_CLI_START_REPEATED,
            "a second start wasn't refused");
    require(memory.calls == 2U && otherBuffers[0] == NULL && otherBuffers[1] == NULL && otherStreams[0] == &otherUsb,
            "a second start allocated, or changed what it was given");
    require(session.count() == 2U && session.port(0U) == &usb && session.port(1U) == &uart && session.held() &&
                session.holder() == 1U && session.heldKind() == HELD_CLAIM && session.heldRequestId() != NULL &&
                session.heldRequestId() == requestId('1') && session.changesRefused(0U) == NivaloCliReasonReadOnlyPort &&
                session.changesRefused(1U) == NULL,
            "a second start changed the session");

    // The queued reply goes out once the host reads, the half-read request completes, the read-only
    // port still refuses a change, and the claim's answer goes to UART0 with its request ID.
    usb.hostReads();
    uart.send(half.substr(30U));
    usb.send(request(NivaloCliSetupCodeSchema, '4'));
    session.poll(handler);
    usb.hostReads();
    session.poll(handler);
    require(exactly(replies(usb.wire, "usb"), {expect(NivaloCliIdentifySchema, '2', true), expect(NivaloCliSetupCodeSchema, '4', false)}) &&
                refusals(usb.wire, NivaloCliReasonReadOnlyPort) == 1U,
            "USB after a second start: " + usb.wire);
    require(exactly(replies(uart.wire, "uart"), {expect(NivaloCliIdentifySchema, '3', true)}),
            "UART0's half-read request after a second start: " + uart.wire);
    uart.hostReads();
    uart.wire.clear();
    StaticJsonDocument<192> done;
    nivaloCliReplyHead(done.to<JsonObject>(), NivaloCliClaimSchema, session.heldRequestId(), true);
    require(session.replyToHolder(done), "the held claim's reply wasn't queued");
    session.release();
    require(exactly(replies(uart.wire, "claim"), {expect(NivaloCliClaimSchema, '1', true)}) && otherUsb.wire.empty() &&
                otherUart.wire.empty(),
            "the claim held before a second start didn't answer on its stream: " + uart.wire);
}

// What info says of the claim (NivaloClaimState, as NivaloProvisioning keeps it). A USB claim whose
// pending record fails to save may have written part of it: the claim is unknown, and its failure
// unsaid, through the next attempt, until a claim is committed and its pending record cleared
// (claimed) or the board is erased (none, the failure said again), each verified. An erase that
// isn't verified engages the claim guard, which keeps it unknown.
void claimStateAfterAFailedSave()
{
    NivaloClaimState state;
    require(std::string(state.claim(false, false, false)) == "unknown", "the claim was known before storage was read");
    state.storageRead();
    require(std::string(state.claim(false, false, false)) == "none" &&
                state.failure(false, false, false, NivaloClaimFailureTls) == NivaloClaimFailureTls,
            "an unclaimed board with a failed claim isn't none with its failure");
    state.saveFailed();
    for (bool claiming : {false, true})
        require(std::string(state.claim(false, false, claiming)) == "unknown" &&
                    state.failure(false, false, claiming, NivaloClaimFailureStorage) == NULL,
                "a claim whose save failed isn't unknown");
    NivaloClaimState erase = state;

    // Through a claim: committed and its pending record cleared.
    state.confirmed();
    require(std::string(state.claim(false, true, false)) == "claimed" &&
                state.failure(false, true, false, NivaloClaimFailureStorage) == NULL,
            "a verified claim after a failed save isn't claimed");

    // Through an erase: one that isn't verified holds the board, a verified one says none.
    require(std::string(erase.claim(true, false, false)) == "unknown" &&
                erase.failure(true, false, false, NivaloClaimFailureStorage) == NULL,
            "an unverified erase made the claim known");
    erase.confirmed();
    require(std::string(erase.claim(false, false, false)) == "none" &&
                erase.failure(false, false, false, NivaloClaimFailureStorage) == NivaloClaimFailureStorage,
            "a verified erase after a failed save isn't none with its failure");
    require(std::string(erase.claim(false, false, true)) == "claiming" &&
                erase.failure(false, false, true, NivaloClaimFailureStorage) == NULL,
            "a claim after the erase isn't claiming");
}

// A request cut off before its line end stays as a partial frame, and the next request's line end
// completes it (#111). The joined frame runs neither request: it is refused invalid with the first
// request's schema and ID (the one the board would have run), and the second gets no answer; sent
// again on its own, it runs. Where the object ends is ArduinoJson's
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
                refusals(bench.usb.wire, NivaloClaimFailureInvalid) == 1U,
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
        require(spaced.handler.reads.size() == 1U && refusals(spaced.usb.wire, NivaloClaimFailureInvalid) == 0U &&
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
    readOnlyPortRefusesChangesEarly();
    uart0NeverWaitsOnUsbsBuffer();
    setupPageAndUsbShareTheGate();
    heldProvisionAndUnplug();
    stalledStreamNeverHoldsUpTheOther();
    requestsAndTheFrameLimit();
    eachReplyKeepsItsDeadline();
    identifyHintFollowsTheGate();
    secondStartChangesNothing();
    joinedFramesRunNothing();
    claimStateAfterAFailedSave();
    std::cout << "CLI session: two streams, one change at a time with the setup page, every reply on the stream and "
                 "with the request ID that started it, nothing waits for a host\n";
    return 0;
}

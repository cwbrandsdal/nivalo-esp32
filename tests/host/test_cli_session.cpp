// The setup protocol on two streams at once (NivaloCliSession.h), as on an ESP32-S3 or C3 whose USB
// and UART0 are both served: partial frames on one never feed the other, every reply goes to the
// stream and request ID that started it, one mutation at a time (another is refused before its
// handler runs, so nothing reaches NVS), and a stream that disappears mid-mutation costs a bounded
// write and nothing more.

#include "NivaloCliSession.h"

#include <cstdint>
#include <cstdio>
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

// A serial stream: input waits until read, output is what the host has received. room is what the
// stream takes now; every tick the host reads refill bytes (a USB FIFO, a UART's TX FIFO). Unplugged,
// it reads nothing, takes nothing and has no room.
struct FakePort
{
    std::string input;
    size_t readAt = 0U;
    std::string wire;
    size_t room = 256U;
    size_t capacity = 256U;
    size_t refill = 256U;
    bool plugged = true;
    unsigned writes = 0U;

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
    void tick() { room = room + refill > capacity ? capacity : room + refill; }
    // What the stream held is gone with it.
    void unplug()
    {
        plugged = false;
        input.clear();
        readAt = 0U;
    }
};

// Time moves only when the session waits (or the test says so); every tick the hosts read.
struct FakeClock
{
    uint32_t now = 1000U;
    uint32_t waits = 0U;
    std::vector<FakePort *> ports;
    uint32_t nowMs() const { return now; }
    void wait()
    {
        ++now;
        ++waits;
        for (FakePort *port : ports) port->tick();
    }
};

typedef NivaloCliSession<FakePort, FakeClock> Session;
const size_t MaximumLength = 512U;

enum Held
{
    HELD_CLAIM = 1,
    HELD_PROVISION = 2
};

// Does what NivaloProvisioning does with each request: reads answered at once, a claim held (its
// stream still read), a provision held until the test lets it through (its stream not read), a setup
// code answered at once.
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
            require(session.hold(stream, requestId, HELD_CLAIM, false), "a claim couldn't be held");
        else if (strcmp(schema, NivaloCliProvisionSchema) == 0)
            require(session.hold(stream, requestId, HELD_PROVISION, true), "a provision couldn't be held");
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
    char usbBuffer[MaximumLength + 1U];
    char uartBuffer[MaximumLength + 1U];
    Session session{MaximumLength, 5000U};
    Handler handler{session};
    Bench()
    {
        require(session.add(&usb, usbBuffer, true) && session.add(&uart, uartBuffer, true), "test setup: streams");
        require(!session.add(&usb, usbBuffer, true), "a stream was added twice");
        session.clock().ports = {&usb, &uart};
    }
    void poll(unsigned times = 1U)
    {
        for (unsigned index = 0U; index < times; ++index) session.poll(handler);
    }
};

// Halves of different requests arrive on the two streams in turn, across polls: each stream's
// request is answered whole on that stream; a stream that got only the tail of a frame answers
// nothing; a partial frame is wiped once its deadline passes; a stream flooded with bytes leaves the
// other one answered on the same poll.
void interleavedPartialFrames()
{
    Bench bench;
    const std::string usbRequest = request(NivaloCliIdentifySchema, 'a');
    const std::string uartRequest = request(NivaloCliInfoSchema, 'b');
    for (size_t at = 0U; at < usbRequest.size() || at < uartRequest.size(); at += 7U)
    {
        if (at < usbRequest.size()) bench.usb.input += usbRequest.substr(at, 7U);
        bench.poll();
        if (at < uartRequest.size()) bench.uart.input += uartRequest.substr(at, 7U);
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
    bench.usb.input += split.substr(0U, 40U);
    bench.uart.input += split.substr(40U);
    bench.poll(3U);
    require(bench.usb.wire.empty() && bench.uart.wire.empty() && bench.handler.reads.size() == 2U,
            "a request split across the two streams was answered");
    // The USB stream's partial frame is wiped at its deadline and never completes another one.
    require(memcmp(bench.usbBuffer, split.data(), 40U) == 0, "test setup: the partial frame isn't buffered");
    bench.session.clock().now += 5000U;
    bench.poll();
    for (size_t index = 0U; index < 40U; ++index)
        require(bench.usbBuffer[index] == '\0', "an expired partial frame was left in its buffer");
    bench.usb.input += request(NivaloCliIdentifySchema, 'd');
    bench.poll();
    require(exactly(replies(bench.usb.wire, "usb after expiry"), {expect(NivaloCliIdentifySchema, 'd', true)}),
            "after an expired partial frame the next request isn't answered alone: " + bench.usb.wire);

    // A stream flooded with bytes doesn't starve the other: 256 bytes of it per poll, then the other.
    Bench flooded;
    flooded.usb.input = std::string(100000U, 'x');
    flooded.uart.input = request(NivaloCliIdentifySchema, 'e');
    flooded.poll();
    require(exactly(replies(flooded.uart.wire, "uart beside a flood"), {expect(NivaloCliIdentifySchema, 'e', true)}),
            "a flooded stream held up the other one's request");
    require(flooded.usb.readAt == Session::BytesPerPass, "a stream was read past its budget in one poll");
}

// A claim held on USB: identify on UART is answered on UART; mutations on either stream are refused
// on their own stream with their own request ID, and never reach the handler; the claim's reply goes
// to USB with the claim's request ID; then UART's claim gets through.
void crossStreamRoutingAndRefusals()
{
    Bench bench;
    bench.usb.input = request(NivaloCliClaimSchema, '1');
    bench.poll();
    require(bench.session.held() && bench.session.holder() == 0U && bench.session.heldKind() == HELD_CLAIM &&
                bench.usb.wire.empty(),
            "the claim isn't held, or was answered before it was done");
    bench.uart.input = request(NivaloCliIdentifySchema, '2') + request(NivaloCliClaimSchema, '3') +
                       request(NivaloCliProvisionSchema, '4') + request(NivaloCliSetupCodeSchema, '5');
    bench.usb.input += request(NivaloCliSetupCodeSchema, '6') + request(NivaloCliInfoSchema, '7');
    bench.poll(2U);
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
    StaticJsonDocument<192> done;
    nivaloCliReplyHead(done.to<JsonObject>(), NivaloCliClaimSchema, bench.session.heldRequestId(), true);
    require(bench.session.replyToHolder(done), "the held claim's reply wasn't written");
    bench.session.release();
    require(exactly(replies(bench.usb.wire, "usb"), {expect(NivaloCliClaimSchema, '1', true)}) && bench.uart.wire.empty(),
            "the claim's reply didn't go to the stream and request ID that started it");
    require(!bench.session.busy() && bench.session.heldRequestId() == NULL, "the released claim still holds the session");
    bench.uart.input += request(NivaloCliClaimSchema, '8');
    bench.poll();
    require(bench.handler.mutations.size() == 2U && bench.handler.mutations[1] == "1:" + requestId('8') &&
                bench.session.holder() == 1U,
            "a claim after the first one was done didn't get through");

    // A restart about to happen: every mutation refused, reads still answered.
    Bench closing;
    closing.session.closeMutations();
    closing.usb.input = request(NivaloCliClaimSchema, '9') + request(NivaloCliIdentifySchema, 'a');
    closing.poll();
    require(closing.handler.mutations.empty() &&
                exactly(replies(closing.usb.wire, "closing"),
                        {expect(NivaloCliClaimSchema, '9', false), expect(NivaloCliIdentifySchema, 'a', true)}),
            "a mutation was let through while the board is about to restart");
}

// A provision held on USB (waiting for the identity gate): USB is not read meanwhile, UART is.
// USB is unplugged; when the gate opens, its reply is given up within the deadline, and nothing
// else is affected: the session is free, the request ID wiped, UART's next provision gets through.
void unplugDuringHeldMutation()
{
    Bench bench;
    bench.usb.input = request(NivaloCliProvisionSchema, '1') + request(NivaloCliIdentifySchema, '2');
    bench.poll();
    require(bench.session.held() && bench.session.paused(0U) && bench.usb.wire.empty(), "the provision isn't held");
    const size_t waiting = bench.usb.input.size() - bench.usb.readAt;
    bench.uart.input = request(NivaloCliIdentifySchema, '3') + request(NivaloCliProvisionSchema, '4');
    bench.poll(3U);
    require(bench.usb.input.size() - bench.usb.readAt == waiting, "the held provision's stream was read");
    require(exactly(replies(bench.uart.wire, "uart"),
                    {expect(NivaloCliIdentifySchema, '3', true), expect(NivaloCliProvisionSchema, '4', false)}),
            "UART while USB holds a provision: " + bench.uart.wire);

    bench.usb.unplug();
    StaticJsonDocument<192> answer;
    nivaloCliReplyHead(answer.to<JsonObject>(), NivaloCliProvisionSchema, bench.session.heldRequestId(), true);
    const uint32_t before = bench.session.clock().now;
    require(!bench.session.replyToHolder(answer), "a reply to an unplugged stream was reported written");
    const uint32_t spent = bench.session.clock().now - before;
    require(spent >= Session::WriteDeadlineMs && spent <= Session::WriteDeadlineMs + 1U,
            "the reply to an unplugged stream wasn't given up at its deadline: " + std::to_string(spent) + " ms");
    bench.session.release();
    require(!bench.session.busy() && bench.session.heldRequestId() == NULL && !bench.session.paused(0U),
            "the given-up provision still holds the session");
    bench.uart.wire.clear();
    bench.uart.input += request(NivaloCliProvisionSchema, '5');
    bench.poll();
    require(bench.handler.mutations.size() == 2U && bench.handler.mutations[1] == "1:" + requestId('5'),
            "UART's provision didn't get through after USB's was given up");
    // USB plugged in again: a new request there is answered there.
    bench.session.release();
    bench.usb.plugged = true;
    bench.usb.room = bench.usb.capacity;
    bench.usb.input = request(NivaloCliIdentifySchema, '6');
    bench.poll();
    require(exactly(replies(bench.usb.wire, "usb again"), {expect(NivaloCliIdentifySchema, '6', true)}),
            "USB plugged in again isn't answered: " + bench.usb.wire);
}

// The S2's TinyUSB stream takes 64 bytes at a time: a whole reply still goes out, in pieces, while
// the host reads. A stream the sketch passed in (unbounded) gets each reply in one write, as before.
void smallFifoAndSketchStream()
{
    FakePort tinyUsb;
    tinyUsb.capacity = tinyUsb.room = tinyUsb.refill = 64U;
    char buffer[MaximumLength + 1U];
    Session session(MaximumLength, 5000U);
    require(session.add(&tinyUsb, buffer, true), "test setup");
    session.clock().ports = {&tinyUsb};
    Handler handler(session);
    tinyUsb.input = request(NivaloCliIdentifySchema, 'a');
    session.poll(handler);
    require(exactly(replies(tinyUsb.wire, "tinyusb"), {expect(NivaloCliIdentifySchema, 'a', true)}),
            "a reply on a 64-byte FIFO didn't arrive whole: " + tinyUsb.wire);
    require(session.clock().waits < Session::WriteDeadlineMs, "test setup: the reply took the whole deadline");

    FakePort sketch;
    Session own(MaximumLength, 5000U);
    require(own.add(&sketch, buffer, false), "test setup");
    Handler ownHandler(own);
    sketch.input = request(NivaloCliIdentifySchema, 'b');
    own.poll(ownHandler);
    require(sketch.writes == 1U && own.clock().waits == 0U &&
                exactly(replies(sketch.wire, "sketch"), {expect(NivaloCliIdentifySchema, 'b', true)}),
            "a sketch's stream wasn't written in one write");
}
} // namespace

int main()
{
    interleavedPartialFrames();
    crossStreamRoutingAndRefusals();
    unplugDuringHeldMutation();
    smallFifoAndSketchStream();
    std::cout << "CLI session: two streams, one mutation at a time, every reply on the stream and with the request ID "
                 "that started it, bounded writes\n";
    return 0;
}

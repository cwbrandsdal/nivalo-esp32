// The S2's TinyUSB CDC receive queue replaced while a host has already sent (NivaloEarlyReceive.h): an
// identify waiting in the core's 256-byte queue before the SDK starts is kept and answered, and a
// whole claim sent in one burst afterwards, during a service gap, fits the new queue. Without the
// replacement the same burst loses bytes. A full queue is emptied first and replaced on the next try.

#include "NivaloCliSession.h"
#include "NivaloEarlyReceive.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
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

// The core's receive queue: bytes the host sends beyond its capacity are dropped (after the core's
// ten-tick wait, which a busy service lets pass).
struct FakeReceiver
{
    std::deque<uint8_t> queue;
    size_t capacity = 256U;
    size_t lost = 0U;
    bool canResize = true;

    void hostSends(const std::string &bytes)
    {
        for (char c : bytes)
        {
            if (queue.size() < capacity)
                queue.push_back((uint8_t)c);
            else
                ++lost;
        }
    }
    int available() const { return (int)queue.size(); }
    int read()
    {
        if (queue.empty()) return -1;
        const int next = queue.front();
        queue.pop_front();
        return next;
    }
    size_t setRxBufferSize(size_t bytes)
    {
        if (!canResize) return 0U;
        capacity = bytes;
        return bytes;
    }
};

// The S2 stream as the SDK reads it: the early bytes first, then the queue. Writes go to wire.
struct UsbStream
{
    NivaloEarlyBytes &early;
    FakeReceiver &receiver;
    std::string wire;
    int available() const { return early.available() + receiver.available(); }
    int read() { return early.available() > 0 ? early.read() : receiver.read(); }
    int availableForWrite() const { return 256; }
    size_t write(const uint8_t *data, size_t length)
    {
        wire.append(reinterpret_cast<const char *>(data), length);
        return length;
    }
};

struct FakeClock
{
    uint32_t now = 1000U;
    uint32_t nowMs() const { return now; }
    void wait() { ++now; }
};

typedef NivaloCliSession<UsbStream, FakeClock> Session;

struct Handler
{
    Session &session;
    std::vector<std::string> requests;
    explicit Handler(Session &owner) : session(owner) {}
    void cliRequestStarted(size_t) {}
    void cliRead(size_t stream, const char *schema, const char *requestId, JsonObject)
    {
        requests.push_back(schema);
        (void)session.replyHead(stream, schema, requestId, true);
    }
    void cliMutate(size_t stream, const char *schema, const char *requestId, JsonObject)
    {
        requests.push_back(schema);
        require(session.hold(stream, requestId, 1), "a claim couldn't be held");
    }
};

std::string requestId(char digit) { return std::string(32U, digit); }

// A claim as the platform CLI writes it at its longest: a 32-byte SSID and a 63-byte password, every
// character a six-byte escape.
std::string longestClaim()
{
    const auto escaped = [](size_t bytes) {
        std::string text;
        for (size_t index = 0U; index < bytes; ++index) text += "\\u003C";
        return text;
    };
    return std::string("{\"schema\":\"") + NivaloCliClaimSchema + "\",\"requestId\":\"" + requestId('2') +
           "\",\"expectedHardwareId\":\"esp32-aabbccddeeff\",\"wifi\":{\"ssid\":\"" + escaped(32U) +
           "\",\"password\":\"" + escaped(63U) + "\"},\"claim\":{\"code\":\"ABCDEFGH\"}}\n";
}

// The early identify, the replacement (or none), then the claim burst while nothing is read; then the
// service reads everything.
std::vector<std::string> run(bool replace)
{
    FakeReceiver receiver;
    NivaloEarlyBytes early;
    const std::string identify = std::string("{\"schema\":\"") + NivaloCliIdentifySchema + "\",\"requestId\":\"" +
                                 requestId('1') + "\"}\n";
    receiver.hostSends(identify);
    if (replace)
        require(nivaloEnlargeReceiveQueue(receiver, early, NivaloCliProvisioningPolicy::ReceiveBufferBytes, 256U) ==
                    NIVALO_ENLARGE_DONE,
                "the queue holding an early identify wasn't replaced");
    const std::string claim = longestClaim();
    require(claim.size() > 256U && claim.size() - 1U <= NivaloCliProvisioningPolicy::MaximumLineLength,
            "test setup: claim size " + std::to_string(claim.size()));
    receiver.hostSends(claim);
    UsbStream stream{early, receiver, std::string()};
    std::vector<char> buffer(NivaloCliProvisioningPolicy::MaximumLineLength + 1U);
    Session session;
    require(session.add(&stream, buffer.data(), true), "test setup");
    Handler handler(session);
    for (int pass = 0; pass < 20; ++pass) session.poll(handler);
    require(replace == (receiver.lost == 0U), "bytes lost: " + std::to_string(receiver.lost));
    return handler.requests;
}

void earlyIdentifyThenClaimBurst()
{
    const std::vector<std::string> replaced = run(true);
    require(replaced.size() == 2U && replaced[0] == NivaloCliIdentifySchema && replaced[1] == NivaloCliClaimSchema,
            "with the queue replaced, the early identify and the claim burst didn't both arrive, in order");
    const std::vector<std::string> kept = run(false);
    require(kept.size() == 1U && kept[0] == NivaloCliIdentifySchema, "test setup: the 256-byte queue kept the burst");
}

void fullQueueIsEmptiedThenReplaced()
{
    FakeReceiver receiver;
    NivaloEarlyBytes early;
    std::string sent;
    for (int index = 0; index < 256; ++index) sent += (char)('a' + index % 26);
    receiver.hostSends(sent);
    require(nivaloEnlargeReceiveQueue(receiver, early, 4097U, 256U) == NIVALO_ENLARGE_RETRY && receiver.capacity == 256U,
            "a full queue (the USB task may wait on it) was replaced");
    receiver.hostSends("xyz");
    require(nivaloEnlargeReceiveQueue(receiver, early, 4097U, 256U) == NIVALO_ENLARGE_DONE && receiver.capacity == 4097U,
            "the emptied queue wasn't replaced on the next try");
    std::string read;
    while (early.available() > 0) read += (char)early.read();
    require(read == sent + "xyz", "the early bytes aren't everything sent, in order");
    FakeReceiver broken;
    broken.canResize = false;
    NivaloEarlyBytes none;
    require(nivaloEnlargeReceiveQueue(broken, none, 4097U, 256U) == NIVALO_ENLARGE_FAILED, "a failed allocation was reported done");
}
} // namespace

int main()
{
    earlyIdentifyThenClaimBurst();
    fullQueueIsEmptiedThenReplaced();
    std::cout << "early receive: bytes sent before the SDK started are kept, in order, and a whole claim fits the "
                 "replaced queue\n";
    return 0;
}

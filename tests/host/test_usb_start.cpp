// The ESP32-S2's USB as the SDK starts it (NivaloUsbStart.h, the initializer NivaloSerialPorts.cpp
// runs): a host waiting for the port sends an identify and a whole claim the moment USB enumerates,
// while the service is busy, and every byte reaches the setup stream in order, without a receive
// queue ever replaced while USB runs. The core's CDC is modelled as in Arduino-ESP32 2.0.17: 64-byte
// packets, each byte sent into the receive queue with a ten-tick wait, the rest of the packet dropped
// when the wait runs out. The same burst into the core's default 256-byte queue loses bytes.

#include "NivaloCliSession.h"
#include "NivaloUsbStart.h"

#include <cstdint>
#include <cstdlib>
#include <deque>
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

const size_t PacketBytes = 64U;
const uint32_t SendWaitTicks = 10U;

// The core's USBCDC: setRxBufferSize() makes the receive queue, begin() makes a 256-byte one when
// there is none, and the USB task moves each packet into it (_onRX()).
struct FakeCdc
{
    std::vector<std::string> &calls;
    bool &usbRunning;
    bool allocationFails = false;
    size_t capacity = 0U;
    std::deque<uint8_t> queue;
    size_t replacedWhileRunning = 0U;
    size_t dropped = 0U;
    // The packet the USB task is moving, and until when it waits for room.
    std::string packet;
    size_t packetAt = 0U;
    uint32_t waitUntil = 0U;

    FakeCdc(std::vector<std::string> &log, bool &running) : calls(log), usbRunning(running) { calls.push_back("cdc"); }
    size_t setRxBufferSize(size_t bytes)
    {
        calls.push_back("setRxBufferSize");
        if (usbRunning) ++replacedWhileRunning;
        if (allocationFails) return 0U;
        capacity = bytes;
        return bytes;
    }
    void begin()
    {
        calls.push_back("cdc.begin");
        if (capacity == 0U) capacity = 256U;
    }
    // One tick of the USB task: moves bytes of the current packet while there is room; a byte that
    // waited ten ticks is dropped with the rest of its packet.
    bool busy() const { return packetAt < packet.size(); }
    void take(const std::string &next, uint32_t now)
    {
        packet = next;
        packetAt = 0U;
        waitUntil = now + SendWaitTicks;
    }
    void tick(uint32_t now)
    {
        while (busy() && queue.size() < capacity)
        {
            queue.push_back((uint8_t)packet[packetAt++]);
            waitUntil = now + SendWaitTicks;
        }
        if (busy() && now >= waitUntil)
        {
            dropped += packet.size() - packetAt;
            packetAt = packet.size();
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
};

// ESPUSB: an interface is registered only before USB starts; begin() enumerates.
struct FakeUsb
{
    typedef FakeCdc Cdc;
    std::vector<std::string> calls;
    bool running = false;
    bool cdcAllocationFails = false;
    std::unique_ptr<FakeCdc> cdc;

    bool started() { return running; }
    FakeCdc *makeCdc()
    {
        require(!running, "a CDC was made after USB started: its interface isn't enumerated");
        cdc.reset(new FakeCdc(calls, running));
        cdc->allocationFails = cdcAllocationFails;
        return cdc.get();
    }
    bool begin()
    {
        calls.push_back("usb.begin");
        running = true;
        return true;
    }
};

// The setup stream on the CDC, as the SDK's TinyUSB stream reads it. Writes go to wire.
struct UsbStream
{
    FakeCdc *cdc;
    std::string received;
    std::string wire;
    int available() const { return cdc != NULL ? cdc->available() : 0; }
    int read()
    {
        const int next = cdc != NULL ? cdc->read() : -1;
        if (next >= 0) received += (char)next;
        return next;
    }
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

std::string identify()
{
    return std::string("{\"schema\":\"") + NivaloCliIdentifySchema + "\",\"requestId\":\"" + requestId('1') + "\"}\n";
}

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

struct Run
{
    NivaloUsbStart result;
    size_t capacity;
    size_t dropped;
    size_t replacedWhileRunning;
    std::vector<std::string> calls;
    std::string received;
    std::vector<std::string> requests;
};

// The production initializer, then the host's bytes as one 64-byte packet a millisecond from the
// moment USB enumerates, while the service is busy for busyMs; then the service reads everything.
Run run(const std::string &sent, bool allocationFails, uint32_t busyMs)
{
    FakeUsb usb;
    usb.cdcAllocationFails = allocationFails;
    FakeCdc *cdc = NULL;
    Run outcome;
    outcome.result = nivaloStartUsbCdc(usb, cdc, NivaloCliProvisioningPolicy::ReceiveBufferBytes);
    require(cdc != NULL && usb.running, "test setup: USB didn't start");
    UsbStream stream{cdc, std::string(), std::string()};
    std::vector<char> buffer(NivaloCliProvisioningPolicy::MaximumLineLength + 1U);
    Session session;
    require(session.add(&stream, buffer.data(), true), "test setup");
    Handler handler(session);
    size_t offset = 0U;
    for (uint32_t now = 0U; now < busyMs + 1000U; ++now)
    {
        if (!cdc->busy() && offset < sent.size())
        {
            cdc->take(sent.substr(offset, PacketBytes), now);
            offset += PacketBytes;
        }
        cdc->tick(now);
        if (now >= busyMs) session.poll(handler);
    }
    outcome.capacity = cdc->capacity;
    outcome.dropped = cdc->dropped;
    outcome.replacedWhileRunning = cdc->replacedWhileRunning;
    outcome.calls = usb.calls;
    outcome.received = stream.received;
    outcome.requests = handler.requests;
    return outcome;
}

void burstAfterEnumerationIsReceivedWhole()
{
    const std::string sent = identify() + longestClaim();
    require(sent.size() > 256U && sent.size() <= NivaloCliProvisioningPolicy::ReceiveBufferBytes,
            "test setup: burst size " + std::to_string(sent.size()));
    const Run sized = run(sent, false, 200U);
    require(sized.result == NIVALO_USB_START_SIZED, "the started port wasn't reported sized");
    require(sized.calls == std::vector<std::string>({"cdc", "setRxBufferSize", "cdc.begin", "usb.begin"}),
            "the CDC wasn't made and sized before its begin() and before USB started");
    require(sized.capacity == NivaloCliProvisioningPolicy::ReceiveBufferBytes, "the queue isn't a whole request");
    require(sized.replacedWhileRunning == 0U, "a receive queue was replaced while USB ran");
    require(sized.dropped == 0U && sized.received == sent, "bytes lost: " + std::to_string(sized.dropped));
    require(sized.requests.size() == 2U && sized.requests[0] == NivaloCliIdentifySchema &&
                sized.requests[1] == NivaloCliClaimSchema,
            "the identify and the claim didn't both arrive, in order");

    // A whole request at its longest, 4,096 bytes and its line feed, fills the queue exactly.
    std::string longest(NivaloCliProvisioningPolicy::MaximumLineLength, 'x');
    longest += '\n';
    const Run full = run(longest, false, 500U);
    require(full.dropped == 0U && full.received == longest, "a 4,097-byte burst lost bytes");

    // Negative control: without memory for the queue the CDC keeps the core's 256 bytes, which is
    // reported, and the same burst loses bytes.
    const Run unsized = run(sent, true, 200U);
    require(unsized.result == NIVALO_USB_START_UNSIZED && unsized.capacity == 256U, "a 256-byte queue was reported sized");
    require(unsized.dropped > 0U, "test setup: the 256-byte queue kept the burst");
}

void usbStartedBySketchIsLeftAlone()
{
    FakeUsb usb;
    usb.running = true;
    FakeCdc *cdc = NULL;
    require(nivaloStartUsbCdc(usb, cdc, NivaloCliProvisioningPolicy::ReceiveBufferBytes) == NIVALO_USB_START_SKETCH_OWNED,
            "USB started by the sketch wasn't reported");
    require(cdc == NULL && usb.cdc == nullptr && usb.calls.empty(), "the sketch's running USB was touched");
}
} // namespace

int main()
{
    burstAfterEnumerationIsReceivedWhole();
    usbStartedBySketchIsLeftAlone();
    std::cout << "usb start: the S2's CDC is sized before USB enumerates, and a whole request sent at once arrives\n";
    return 0;
}

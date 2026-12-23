// NivaloActivityClient's SUBACK count (PR 143 review, round 2): only a connection's first two SUBACKs, the
// commands' and the OTA subscription's, can mark the session subscribed. The x/down subscription that each poll
// repeat sends again before a welcome must never count, however often it repeats.

#include "NivaloActivityClient.h"

#include <cstdio>
#include <vector>

namespace
{
int failures = 0;

void check(bool condition, const char *what)
{
    if (!condition)
    {
        std::printf("FAIL: %s\n", what);
        failures++;
    }
}

// The broker's side of one connection: the bytes it has sent and not yet read.
class Broker : public Client
{
public:
    std::vector<uint8_t> bytes;
    size_t at = 0U;

    void connack() { bytes.insert(bytes.end(), {0x20, 0x02, 0x00, 0x00}); }
    void suback(uint16_t packetId, uint8_t code)
    {
        bytes.insert(bytes.end(), {0x90, 0x03, (uint8_t)(packetId >> 8), (uint8_t)packetId, code});
    }

    int connect(IPAddress, uint16_t) override { return 1; }
    int connect(const char *, uint16_t) override { return 1; }
    size_t write(uint8_t) override { return 1U; }
    size_t write(const uint8_t *, size_t size) override { return size; }
    int available() override { return (int)(bytes.size() - at); }
    int read() override { return at < bytes.size() ? bytes[at++] : -1; }
    int read(uint8_t *buffer, size_t size) override
    {
        size_t count = 0U;
        while (count < size && at < bytes.size()) buffer[count++] = bytes[at++];
        return (int)count;
    }
    int peek() override { return at < bytes.size() ? bytes[at] : -1; }
    void flush() override {}
    void stop() override {}
    uint8_t connected() override { return 1U; }
    operator bool() override { return true; }
};

void drain(NivaloActivityClient &client)
{
    while (client.available() > 0) (void)client.read();
}
} // namespace

int main()
{
    nivaloFakeTimerUs() = 7000000;
    {
        // Commands granted, OTA refused, then 300 granted x/down subscriptions: more than an 8-bit count holds.
        Broker broker;
        NivaloActivityClient client;
        client.attach(&broker);
        (void)client.connect("broker", 8883);
        broker.connack();
        broker.suback(1U, 0x01);
        broker.suback(2U, 0x80);
        for (uint16_t i = 0; i < 300U; i++) broker.suback((uint16_t)(3U + i), 0x01);
        drain(client);
        check(client.subscribedAtMs() == 0, "a repeated x/down SUBACK counted as the OTA subscription's");
        check(client.lastPacketMs() == 7000, "the packets were followed");
    }
    {
        // Both granted: subscribed at the second SUBACK, and later ones change nothing.
        Broker broker;
        NivaloActivityClient client;
        client.attach(&broker);
        (void)client.connect("broker", 8883);
        broker.connack();
        broker.suback(1U, 0x01);
        broker.suback(2U, 0x00);
        drain(client);
        check(client.subscribedAtMs() == 7000, "two granted SUBACKs mark the session subscribed");
        nivaloFakeTimerUs() = 9000000;
        for (uint16_t i = 0; i < 300U; i++) broker.suback((uint16_t)(3U + i), 0x01);
        drain(client);
        check(client.subscribedAtMs() == 7000, "a later SUBACK moved the subscription time");
    }
    if (failures == 0) std::printf("activity client: 2 cases passed\n");
    return failures == 0 ? 0 : 1;
}

// The starter API's service task (Nivalo.cpp): when it starts the device and when it restarts the
// board for another identity (NivaloServicePolicy.h), and the bounded mailbox
// between the sketch's task and the service (NivaloMailbox.h), also on two real threads.
#include "NivaloCredentials.h"
#include "NivaloMailbox.h"
#include "NivaloServicePolicy.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <thread>

namespace
{
void require(bool condition, const char *message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    std::exit(1);
}

typedef NivaloServicePolicy Policy;

void deviceStarts()
{
    // next(provisioning ready, same identity as the last start, stored credentials written, now)
    Policy policy;
    require(policy.next(false, false, false, 0U) == Policy::WAIT, "nothing starts before provisioning is ready");
    require(policy.next(true, false, false, 5U) == Policy::START_DEVICE, "the device starts once provisioning is ready");

    // A temporary failure is tried again RetryMs after the attempt began, across the millis() wrap.
    const uint32_t first = UINT32_MAX - 1000U;
    policy.started(false, false, first);
    require(!policy.running(), "a failed start leaves the device stopped");
    require(policy.next(true, true, false, first + Policy::RetryMs - 1U) == Policy::WAIT,
            "a temporary failure waits RetryMs");
    require(policy.next(true, true, false, first + Policy::RetryMs) == Policy::START_DEVICE,
            "a temporary failure is retried after RetryMs, across the wrap");

    // A permanent failure waits for other credentials, however long provisioning stays ready, and
    // through a Wi-Fi outage that changes nothing.
    policy.started(false, true, 100U);
    require(policy.next(true, true, false, 100U + 10U * Policy::RetryMs) == Policy::WAIT,
            "a permanent failure is not retried while provisioning stays ready");
    require(policy.next(false, true, false, 100U + 11U * Policy::RetryMs) == Policy::WAIT,
            "nothing starts while provisioning is not ready");
    require(policy.next(true, true, false, 100U + 12U * Policy::RetryMs) == Policy::WAIT,
            "a Wi-Fi outage with unchanged credentials does not retry a permanent failure");
    policy.started(false, true, 1000U);
    require(policy.next(true, false, false, 1000U + Policy::RetryMs - 1U) == Policy::WAIT,
            "other credentials still wait RetryMs after the failed start");
    require(policy.next(true, false, false, 1000U + Policy::RetryMs) == Policy::START_DEVICE,
            "other credentials retry a permanent failure");

    // A running device is never started again, and keeps running through a Wi-Fi outage.
    policy.started(true, false, 40000U);
    require(policy.running(), "a started device runs");
    require(policy.next(true, true, false, 40000U + 3U * Policy::RetryMs) == Policy::WAIT,
            "a running device is not started again");
    require(policy.next(false, true, false, 40000U + 4U * Policy::RetryMs) == Policy::WAIT,
            "a running device keeps running while provisioning is not ready");

    // Another identity under the running device restarts the board, ready or not.
    require(policy.next(false, false, false, 50000U) == Policy::RESTART_BOARD,
            "another identity restarts the board while provisioning is not ready");
    require(policy.next(true, false, false, 50001U) == Policy::RESTART_BOARD,
            "another identity restarts the board while provisioning is ready");

    // Stored credentials that USB provisioning wrote, finished or not, restart the board even while
    // provisioning's credentials (in RAM) are still the running device's, and before any start.
    require(policy.next(true, true, true, 50002U) == Policy::RESTART_BOARD,
            "stored credentials written under a running device restart the board");
    require(policy.next(false, true, true, 50003U) == Policy::RESTART_BOARD,
            "stored credentials written restart the board while provisioning is not ready");
    Policy stopped;
    require(stopped.next(true, false, true, 0U) == Policy::RESTART_BOARD,
            "stored credentials written before the device started restart the board instead of a start");
}
NivaloRuntimeCredentials claimed()
{
    NivaloRuntimeCredentials credentials;
    credentials.wifiSsid = "office";
    credentials.wifiPassword = "office-password";
    credentials.deviceId = "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c";
    credentials.mqttHost = "mqtt.example.test";
    credentials.mqttPort = 8883U;
    credentials.mqttClientId = "client-1";
    credentials.mqttUsername = "user-1";
    credentials.mqttPassword = "0123456789abcdef0123456789";
    credentials.mqttCaCertificate = "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n";
    credentials.devicePrivateKeyPem = "-----BEGIN PRIVATE KEY-----";
    credentials.claimCodeSha256 = "";
    return credentials;
}

void deviceIdentity()
{
    const NivaloRuntimeCredentials running = claimed();

    NivaloRuntimeCredentials wifiChanged = running;
    wifiChanged.wifiSsid = "home";
    wifiChanged.wifiPassword = "home-password";
    wifiChanged.claimCodeSha256 = "";
    require(Policy::sameIdentity(running, wifiChanged), "a Wi-Fi change keeps the identity");

    String NivaloRuntimeCredentials::*const fields[] = {
        &NivaloRuntimeCredentials::deviceId,     &NivaloRuntimeCredentials::mqttHost,
        &NivaloRuntimeCredentials::mqttClientId, &NivaloRuntimeCredentials::mqttUsername,
        &NivaloRuntimeCredentials::mqttPassword, &NivaloRuntimeCredentials::mqttCaCertificate};
    for (size_t index = 0U; index < sizeof(fields) / sizeof(fields[0]); ++index)
    {
        NivaloRuntimeCredentials other = running;
        other.*fields[index] += "x";
        require(!Policy::sameIdentity(running, other), "every MQTT credential is part of the identity");
    }
    NivaloRuntimeCredentials otherPort = running;
    otherPort.mqttPort = 8884U;
    require(!Policy::sameIdentity(running, otherPort), "the broker port is part of the identity");

    NivaloRuntimeCredentials copy;
    copy.wifiPassword = "stale";
    copy.devicePrivateKeyPem = "stale";
    require(Policy::copyIdentity(running, copy), "the identity copies");
    require(Policy::sameIdentity(running, copy), "the copy is the identity");
    require(copy.wifiSsid.length() == 0U && copy.wifiPassword.length() == 0U &&
                copy.devicePrivateKeyPem.length() == 0U && copy.claimCodeSha256.length() == 0U,
            "the copy holds no Wi-Fi credentials, proof key or claim receipt");
}

struct Record
{
    uint32_t sequence;
    uint8_t payload[60];
};

uint8_t fill(uint32_t sequence) { return static_cast<uint8_t>(sequence * 31U + 7U); }

Record record(uint32_t sequence)
{
    Record made;
    made.sequence = sequence;
    memset(made.payload, fill(sequence), sizeof(made.payload));
    return made;
}

// The record posted as sequence, whole.
bool is(const Record &taken, uint32_t sequence)
{
    if (taken.sequence != sequence) return false;
    for (size_t index = 0U; index < sizeof(taken.payload); ++index)
        if (taken.payload[index] != fill(sequence)) return false;
    return true;
}

void mailboxBounds()
{
    // The counters start just below the wrap and cross it.
    NivaloMailbox<Record, 4U> box(UINT32_MAX - 5U);
    Record taken;
    require(!box.take(taken), "an empty mailbox gives nothing");
    uint32_t posted = 0U;
    uint32_t expected = 0U;
    for (int round = 0; round < 5; ++round)
    {
        // Filled in two steps, so the slots and the counters fall differently each round.
        require(box.post(record(posted++)), "a mailbox with room takes a record");
        require(box.take(taken) && is(taken, expected++), "records come out whole, in order");
        for (int slot = 0; slot < 4; ++slot) require(box.post(record(posted++)), "a mailbox with room takes a record");
        require(!box.post(record(1000U)), "a full mailbox refuses a record");
        for (int slot = 0; slot < 4; ++slot)
            require(box.take(taken) && is(taken, expected++), "a refusal overwrites nothing, and the order holds");
        require(!box.take(taken), "each record comes out once");
    }

    require(box.post(record(2000U)) && box.post(record(2001U)), "a mailbox with room takes records");
    box.discard();
    require(!box.take(taken), "discard() drops what was posted before it");
    require(box.post(record(2002U)), "a mailbox takes records after discard()");
    require(box.take(taken) && is(taken, 2002U), "a record posted after discard() comes out");
    require(!box.take(taken), "and only once");
}

void mailboxThreads()
{
    static NivaloMailbox<Record, 8U> box;
    const uint32_t count = 200000U;
    std::thread poster([&]() {
        for (uint32_t sequence = 0U; sequence < count;)
        {
            if (box.post(record(sequence)))
                ++sequence;
            else
                std::this_thread::yield();
        }
    });
    uint32_t expected = 0U;
    bool whole = true;
    while (expected < count)
    {
        Record taken;
        if (!box.take(taken))
        {
            std::this_thread::yield();
            continue;
        }
        whole = whole && is(taken, expected);
        ++expected;
    }
    poster.join();
    Record extra;
    require(whole, "between two threads every record comes out whole, once and in order");
    require(!box.take(extra), "nothing comes out that was not posted");
}
} // namespace

int main()
{
    deviceStarts();
    deviceIdentity();
    mailboxBounds();
    mailboxThreads();
    std::cout << "service tests passed\n";
    return 0;
}

// Safe-actuator state (README, "Safe actuators"): the confirmed MQTT session an application checks
// before it switches an output on, the publish-age and re-arm filters for commands, and the command
// context and ACK message a handler sees. A mistake here lets a stale command energize an output,
// hides a silent broker or tells the caller the wrong reason.

#include "NivaloDownlink.h"
#include "NivaloInvocation.h"
#include "NivaloMqttFramer.h"
#include "NivaloSession.h"
#include "NivaloUplink.h"
#include "v11_test_support.h"

#include <cstring>
#include <string>
#include <vector>

using namespace v11test;

namespace
{
const int64_t Utc = 1795521605000LL; // 2026-11-24T12:00:05.000Z
const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
const char CommandId[] = "44444444-4444-4444-8444-44440000002a";

NivaloAck ackFor(uint32_t seq, const char *id, NivaloAckStatus status, NivaloAckCode code = NIVALO_CODE_NONE,
                 NivaloOperationClass operationClass = NIVALO_OPERATION_COMMAND)
{
    NivaloAck ack;
    ack.operationClass = operationClass;
    std::memcpy(ack.id, id, std::strlen(id) < sizeof(ack.id) ? std::strlen(id) + 1U : 0U);
    ack.seq = seq;
    ack.result = nivaloResult(status, code);
    return ack;
}

int sessionCases()
{
    int checked = 0;

    context() = "session: established once connected, with its epoch, time and CONNACK";
    {
        NivaloSessionMonitor monitor;
        NivaloSession s = monitor.snapshot(1000);
        V11_CHECK(!s.established && !s.confirmed && s.establishedAtUtcMs == 0, "established before any connection");
        monitor.update(false, 7U, 1U, true, Utc, 1000, 0, 0);
        V11_CHECK(!monitor.snapshot(1000).established, "established while disconnected");
        // CONNACK at 1990; this pass runs at 2000, after the birth and the catalog.
        monitor.update(true, 7U, 1U, true, Utc, 2000, 1990, 0);
        s = monitor.snapshot(2000);
        V11_CHECK(s.established && s.confirmed && s.boot == 7U && s.connection == 1U && s.establishedAtUtcMs == Utc &&
                      s.establishedAtMonotonicMs == 2000 && s.brokerSilentMs == 10U &&
                      s.confirmedSinceMonotonicMs == 1990 && s.confirmedForMs == 10U && s.subscribedAtMonotonicMs == 0,
                  "session not established from its CONNACK: silent " << s.brokerSilentMs);
        // Both SUBACKs at 2050, more packets later.
        monitor.update(true, 7U, 1U, true, Utc + 5000, 7000, 6000, 2050);
        s = monitor.snapshot(7000);
        V11_CHECK(s.establishedAtUtcMs == Utc && s.establishedAtMonotonicMs == 2000 && s.brokerSilentMs == 1000U &&
                      s.subscribedAtMonotonicMs == 2050 && s.confirmedSinceMonotonicMs == 1990 && s.confirmedForMs == 5010U,
                  "the session's times moved");
        checked++;
    }

    context() = "session: without a packet of its own the session is not confirmed";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, true, Utc, 2000, 0, 0);
        const NivaloSession s = monitor.snapshot(2000);
        V11_CHECK(s.established && !s.confirmed && s.confirmedForMs == 0U && s.confirmedSinceMonotonicMs == 0,
                  "confirmed without any packet from the broker");
        checked++;
    }

    context() = "session: a gap in the broker's packets starts the confirmation again";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000, 2010);
        monitor.update(true, 7U, 1U, true, Utc, 40000, 39000, 2010);
        V11_CHECK(monitor.snapshot(40000).confirmedSinceMonotonicMs == 2000, "a short gap restarted it");
        // 70 s or more without a packet: confirmation lapsed and restarts from the next packet.
        monitor.update(true, 7U, 1U, true, Utc, 110000, 109000, 2010);
        const NivaloSession s = monitor.snapshot(110000);
        V11_CHECK(s.confirmed && s.confirmedSinceMonotonicMs == 109000 && s.confirmedForMs == 1000U,
                  "a lapse did not restart the confirmation: since " << s.confirmedSinceMonotonicMs);
        checked++;
    }

    context() = "session: a reconnect within one pass is a new session";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000, 2010);
        monitor.update(true, 7U, 2U, true, Utc + 60000, 62000, 61990, 0);
        const NivaloSession s = monitor.snapshot(62000);
        V11_CHECK(s.established && s.connection == 2U && s.establishedAtUtcMs == Utc + 60000 && s.brokerSilentMs == 10U &&
                      s.subscribedAtMonotonicMs == 0 && s.confirmedSinceMonotonicMs == 61990,
                  "a new connection kept the old session");
        checked++;
    }

    context() = "session: a known loss ends it at once, and a lost epoch never comes back";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000, 2010);
        monitor.markLost();
        NivaloSession s = monitor.snapshot(2001);
        V11_CHECK(!s.established && !s.confirmed && s.brokerSilentMs == 0U && s.confirmedForMs == 0U,
                  "a lost session still counts");
        monitor.noteInbound(2001);
        V11_CHECK(!monitor.snapshot(2002).established, "a packet revived a lost session");
        monitor.update(true, 7U, 1U, true, Utc + 1000, 3000, 3000, 2010);
        V11_CHECK(!monitor.snapshot(3000).established, "the lost epoch was established again");
        monitor.update(false, 7U, 1U, true, Utc + 2000, 4000, 0, 0);
        monitor.update(true, 7U, 2U, true, Utc + 9000, 11000, 10990, 0);
        s = monitor.snapshot(11000);
        V11_CHECK(s.established && s.confirmed && s.connection == 2U && s.establishedAtUtcMs == Utc + 9000,
                  "the next session was not established");
        checked++;
    }

    context() = "session: a silent broker ends confirmed within the window";
    {
        NivaloSessionMonitor monitor;
        V11_CHECK(monitor.confirmWindowMs() == 70000U, "default window " << monitor.confirmWindowMs());
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000, 2010);
        V11_CHECK(monitor.snapshot(2000 + 69999).confirmed, "confirmed ended early");
        V11_CHECK(!monitor.snapshot(2000 + 70000).confirmed, "a silent broker stays confirmed");
        V11_CHECK(monitor.snapshot(2000 + 70000).established, "silence is not a lost connection");
        monitor.update(true, 7U, 1U, true, Utc + 80000, 82000, 81000, 2010);
        V11_CHECK(monitor.snapshot(82000).confirmed, "an answer did not confirm the session");
        monitor.update(true, 7U, 1U, true, Utc + 81000, 83000, 50000, 2010);
        V11_CHECK(monitor.snapshot(83000).brokerSilentMs == 2000U, "the inbound time moved back");
        checked++;
    }

    context() = "session: probing";
    {
        NivaloSessionMonitor monitor;
        V11_CHECK(!monitor.setProbeInterval(4U) && !monitor.setProbeInterval(56U) && monitor.probeIntervalMs() == 0U,
                  "an out-of-range interval was accepted");
        V11_CHECK(monitor.setProbeInterval(10U) && monitor.confirmWindowMs() == 20000U, "probe window");
        V11_CHECK(!monitor.probeDue(100000), "a probe without a session");
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000, 2010);
        V11_CHECK(!monitor.probeDue(11999), "probe before the interval");
        V11_CHECK(monitor.probeDue(12000), "no probe after the interval");
        monitor.probeSent(12000);
        V11_CHECK(!monitor.probeDue(12001), "probe repeated at once");
        V11_CHECK(monitor.probeDue(22000), "no second probe");
        V11_CHECK(monitor.snapshot(21999).confirmed && !monitor.snapshot(22000).confirmed, "probe window not enforced");
        monitor.probeSent(22000);
        monitor.update(true, 7U, 1U, true, Utc + 20100, 22100, 22100, 2010);
        V11_CHECK(monitor.snapshot(22100).confirmed && !monitor.probeDue(30000), "an answer did not end probing");
        // The 20.1 s gap was beyond the probe window: the confirmation restarted.
        V11_CHECK(monitor.snapshot(22100).confirmedSinceMonotonicMs == 22100, "the lapse did not restart it");
        V11_CHECK(monitor.setProbeInterval(0U) && !monitor.probeDue(1000000), "probing did not stop");
        checked++;
    }

    context() = "session: changing the probe never restores or extends a confirmation";
    {
        NivaloSessionMonitor monitor;
        V11_CHECK(monitor.setProbeInterval(10U), "probe");
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000, 2010);
        // 21 s of silence ended the 20 s window.
        V11_CHECK(!monitor.snapshot(23000).confirmed, "confirmed after the window");
        // A longer window does not bring it back without a packet.
        V11_CHECK(monitor.setProbeInterval(0U), "probe off");
        V11_CHECK(!monitor.snapshot(23000).confirmed, "probeBroker(0) restored the confirmation");
        monitor.update(true, 7U, 1U, true, Utc, 30000, 0, 2010);
        V11_CHECK(!monitor.snapshot(30000).confirmed, "an older inbound time restored it");
        // The next packet starts it again, from that packet.
        monitor.update(true, 7U, 1U, true, Utc, 31000, 31000, 2010);
        NivaloSession s = monitor.snapshot(31000);
        V11_CHECK(s.confirmed && s.confirmedSinceMonotonicMs == 31000, "since " << s.confirmedSinceMonotonicMs);
        // A shorter window applies at once: 70 s from 31 s, cut to 20 s.
        V11_CHECK(monitor.snapshot(60000).confirmed, "the 70 s window");
        V11_CHECK(monitor.setProbeInterval(10U) && !monitor.snapshot(60000).confirmed, "a shorter window was ignored");
        checked++;
    }

    context() = "session: established without a valid clock";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, false, 0, 2000, 2000, 0);
        V11_CHECK(monitor.snapshot(2000).establishedAtUtcMs == INT64_MAX, "an unknown establishment time");
        checked++;
    }
    return checked;
}

int feedAll(NivaloMqttFramer &framer, const std::vector<uint8_t> &bytes, std::vector<size_t> *completedAt,
            std::vector<uint8_t> *types = NULL)
{
    int packets = 0;
    for (size_t i = 0; i < bytes.size(); i++)
    {
        const uint8_t type = framer.feed(bytes[i]);
        if (type != 0U)
        {
            packets++;
            completedAt->push_back(i);
            if (types != NULL)
            {
                types->push_back(type);
            }
        }
    }
    return packets;
}

int framerCases()
{
    int checked = 0;

    context() = "framer: only complete packets count, with their type";
    {
        NivaloMqttFramer framer;
        // CONNACK, two SUBACKs, PINGRESP, then a PUBLISH whose 200-byte body needs two length bytes.
        std::vector<uint8_t> stream = {0x20, 0x02, 0x00, 0x00, 0x90, 0x03, 0x00, 0x01, 0x01,
                                       0x90, 0x03, 0x00, 0x02, 0x01, 0xD0, 0x00, 0x32, 0xC8, 0x01};
        stream.insert(stream.end(), 200U, 0x41);
        std::vector<size_t> completedAt;
        std::vector<uint8_t> types;
        V11_CHECK(feedAll(framer, stream, &completedAt, &types) == 5, "packets " << completedAt.size());
        V11_CHECK(completedAt.size() == 5U && completedAt[0] == 3U && completedAt[1] == 8U && completedAt[2] == 13U &&
                      completedAt[3] == 15U && completedAt[4] == stream.size() - 1U,
                  "a packet counted before its last byte");
        V11_CHECK(types.size() == 5U && types[0] == 2U && types[1] == NivaloMqttFramer::Suback &&
                      types[2] == NivaloMqttFramer::Suback && types[3] == 13U && types[4] == 3U,
                  "packet types");
        checked++;
    }

    context() = "framer: a refused subscription is told apart";
    {
        NivaloMqttFramer framer;
        uint8_t type = 0U;
        for (uint8_t byte : std::vector<uint8_t>{0x90, 0x03, 0x00, 0x01, 0x01})
        {
            type = framer.feed(byte);
        }
        V11_CHECK(type == NivaloMqttFramer::Suback && framer.subackGranted(), "a granted SUBACK");
        for (uint8_t byte : std::vector<uint8_t>{0x90, 0x03, 0x00, 0x02, 0x80})
        {
            type = framer.feed(byte);
        }
        V11_CHECK(type == NivaloMqttFramer::Suback && !framer.subackGranted(), "a refused SUBACK counted as granted");
        for (uint8_t byte : std::vector<uint8_t>{0x90, 0x02, 0x00, 0x03})
        {
            type = framer.feed(byte);
        }
        V11_CHECK(type == NivaloMqttFramer::Suback && !framer.subackGranted(), "a SUBACK without a return code");
        // Every success code (the granted QoS 0-2) counts; every reserved one is a refusal.
        for (uint8_t code = 0U; code <= 0x02U; code++)
        {
            for (uint8_t byte : std::vector<uint8_t>{0x90, 0x03, 0x00, 0x04, code})
            {
                type = framer.feed(byte);
            }
            V11_CHECK(type == NivaloMqttFramer::Suback && framer.subackGranted(), "success code " << (int)code);
        }
        for (uint8_t code : std::vector<uint8_t>{0x03, 0x10, 0x7F, 0x81, 0xFF})
        {
            for (uint8_t byte : std::vector<uint8_t>{0x90, 0x03, 0x00, 0x05, code})
            {
                type = framer.feed(byte);
            }
            V11_CHECK(type == NivaloMqttFramer::Suback && !framer.subackGranted(), "reserved code " << (int)code);
        }
        for (uint8_t byte : std::vector<uint8_t>{0xD0, 0x00})
        {
            type = framer.feed(byte);
        }
        V11_CHECK(type == 13U && !framer.subackGranted(), "another packet reported a grant");
        checked++;
    }

    context() = "framer: a packet cut short never counts";
    {
        NivaloMqttFramer framer;
        const std::vector<uint8_t> partial = {0x30, 0x10, 0x00, 0x05, 0x61};
        std::vector<size_t> completedAt;
        V11_CHECK(feedAll(framer, partial, &completedAt) == 0, "a partial packet counted");
        framer.reset();
        V11_CHECK(feedAll(framer, {0xD0, 0x00}, &completedAt) == 1, "the next connection's packet was missed");
        checked++;
    }

    context() = "framer: a malformed length stops counting until the next connection";
    {
        NivaloMqttFramer framer;
        std::vector<size_t> completedAt;
        V11_CHECK(feedAll(framer, {0x30, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0xD0, 0x00}, &completedAt) == 0,
                  "packets counted after a malformed length");
        framer.reset();
        V11_CHECK(feedAll(framer, {0xD0, 0x00}, &completedAt) == 1, "reset did not recover");
        checked++;
    }
    return checked;
}

NivaloFunctionContext deliveredContext(int64_t issuedAtMs, int64_t sentAtMs, uint32_t connection, int64_t receivedAtMs)
{
    NivaloInvocation invocation;
    invocation.prepare(CommandId, 42U, issuedAtMs, issuedAtMs + 300000, sentAtMs, 7U, connection, receivedAtMs);
    invocation.arm(9U);
    NivaloFunctionContext context;
    V11_CHECK(invocation.context(9U, &context), "no context");
    return context;
}

// A session established at 10 s (device monotonic), subscriptions acknowledged at 10.2 s, heard
// without a gap since.
NivaloSession currentSession(uint32_t connection, bool confirmed = true)
{
    NivaloSession session;
    session.established = true;
    session.confirmed = confirmed;
    session.boot = 7U;
    session.connection = connection;
    session.confirmedSinceMonotonicMs = confirmed ? 10000 : 0;
    session.subscribedAtMonotonicMs = 10200;
    return session;
}

int filterCases()
{
    int checked = 0;
    const uint32_t MaxQueued = 5000U;
    const uint32_t Rearm = 60000U;

    context() = "publish age: what the platform's own times show";
    V11_CHECK(nivaloPublishAgeWithin(deliveredContext(Utc, Utc + 800, 3U, 80000), MaxQueued), "a prompt publish");
    V11_CHECK(nivaloPublishAgeWithin(deliveredContext(Utc, Utc + 5000, 3U, 80000), MaxQueued), "the limit itself");
    V11_CHECK(!nivaloPublishAgeWithin(deliveredContext(Utc, Utc + 20 * 60000, 3U, 80000), MaxQueued),
              "a command queued through a 20-minute outage");
    V11_CHECK(!nivaloPublishAgeWithin(deliveredContext(Utc, Utc - 1, 3U, 80000), MaxQueued), "published before issued");
    V11_CHECK(!nivaloPublishAgeWithin(deliveredContext(Utc, 0, 3U, 80000), MaxQueued), "no sentAt");
    V11_CHECK(!nivaloPublishAgeWithin(deliveredContext(0, 0, 3U, 80000), MaxQueued), "no times at all");
    checked++;

    context() = "re-arm: the review's stalled publish, issued before the session";
    {
        // Issued at 92 s, stamped 92.5 s, held up on its way, routed to the new subscription right
        // after it was acknowledged: its age is only 500 ms, but it arrives inside the re-arm delay.
        const NivaloFunctionContext stalled = deliveredContext(Utc + 92000, Utc + 92500, 3U, 11000);
        V11_CHECK(nivaloPublishAgeWithin(stalled, MaxQueued), "the age filter alone cannot see it");
        V11_CHECK(!nivaloArrivedAfterRearm(stalled, currentSession(3U), Rearm), "a stalled publish passed re-arm");
        checked++;
    }

    context() = "re-arm: a command after the delay, in this session";
    V11_CHECK(nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 3U, 10200 + 60000), currentSession(3U), Rearm),
              "a command exactly one delay after the subscription was refused");
    V11_CHECK(!nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 3U, 10200 + 59999), currentSession(3U), Rearm),
              "a command 1 ms early passed");
    checked++;

    context() = "re-arm: counted from the later of subscription and confirmation";
    {
        // The broker went silent and came back at 50 s: the delay counts from there.
        NivaloSession lapsed = currentSession(3U);
        lapsed.confirmedSinceMonotonicMs = 50000;
        V11_CHECK(!nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 3U, 100000), lapsed, Rearm),
                  "re-arm ignored a lapse");
        V11_CHECK(nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 3U, 110000), lapsed, Rearm),
                  "re-arm never ended after a lapse");
        // A lapse after the delivery arrived (handler late) is still counted from the lapse.
        lapsed.confirmedSinceMonotonicMs = 120000;
        V11_CHECK(!nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 3U, 110000), lapsed, Rearm),
                  "a delivery before the restarted confirmation passed");
        checked++;
    }

    context() = "re-arm: anything unproven is refused";
    {
        V11_CHECK(!nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 2U, 100000), currentSession(3U), Rearm),
                  "a delivery from another session");
        V11_CHECK(!nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 3U, 100000), currentSession(3U, false),
                                           Rearm),
                  "an unconfirmed session");
        NivaloSession unsubscribed = currentSession(3U);
        unsubscribed.subscribedAtMonotonicMs = 0;
        V11_CHECK(!nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 3U, 100000), unsubscribed, Rearm),
                  "subscriptions not acknowledged yet");
        NivaloSession lost = currentSession(3U);
        lost.established = false;
        V11_CHECK(!nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 3U, 100000), lost, Rearm), "a lost session");
        V11_CHECK(!nivaloArrivedAfterRearm(deliveredContext(Utc, Utc + 800, 3U, 0), currentSession(3U), Rearm),
                  "no receipt time");
        checked++;
    }

    context() = "the delivery's sentAt comes from the envelope";
    {
        const std::string payload = std::string("{\"commandSeq\":42,\"issuedAt\":\"2026-11-24T12:00:00Z\",") +
                                    "\"expiresAt\":\"2026-11-24T12:05:00Z\",\"command\":\"configure\",\"arguments\":{}}";
        const std::string envelope =
            std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"33333333-3333-4333-8333-3333000000ee\",") +
            "\"deviceId\":\"" + DeviceId + "\",\"sentAt\":\"2026-11-24T12:00:05.250Z\",\"correlationId\":\"" + CommandId +
            "\",\"payload\":" + payload + "}";
        const std::string topic = std::string("nivalo/v1.1/devices/") + DeviceId + "/commands/" + CommandId;
        NivaloTopics topics;
        topics.configure(DeviceId);
        NivaloOperation operation;
        V11_CHECK(nivaloParseDownlink(topics, topic.c_str(), reinterpret_cast<const uint8_t *>(envelope.data()),
                                      envelope.size(), &operation) == NIVALO_DOWNLINK_IDENTIFIED &&
                      operation.valid,
                  "downlink not valid");
        V11_CHECK(operation.sentAtMs == Utc + 250 && operation.issuedAtMs == Utc - 5000,
                  "sentAt " << operation.sentAtMs << " issuedAt " << operation.issuedAtMs);
        checked++;
    }
    return checked;
}

std::string commandEnvelope(const std::string &session)
{
    const std::string payload = std::string("{\"commandSeq\":42,\"issuedAt\":\"2026-11-24T12:00:00Z\",") +
                                "\"expiresAt\":\"2026-11-24T12:05:00Z\",\"command\":\"setHeater\",\"arguments\":{\"on\":true}}";
    return std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"33333333-3333-4333-8333-3333000000ef\",") +
           "\"deviceId\":\"" + DeviceId + "\",\"sentAt\":\"2026-11-24T12:00:05.250Z\",\"correlationId\":\"" + CommandId +
           "\"," + session + "\"payload\":" + payload + "}";
}

NivaloDownlinkOutcome parseCommand(const std::string &envelope, NivaloOperation *operation)
{
    const std::string topic = std::string("nivalo/v1.1/devices/") + DeviceId + "/commands/" + CommandId;
    NivaloTopics topics;
    topics.configure(DeviceId);
    return nivaloParseDownlink(topics, topic.c_str(), reinterpret_cast<const uint8_t *>(envelope.data()), envelope.size(),
                               operation);
}

// The context a handler reads for operation, delivered in session (7, arrivalConnection), through the
// same mapping the device uses (NivaloDevice::Platform::prepareFunction).
NivaloFunctionContext preparedContext(const NivaloOperation &operation, uint32_t arrivalConnection)
{
    NivaloInvocation invocation;
    invocation.prepare(operation, 7U, arrivalConnection, 80000);
    invocation.arm(4U);
    NivaloFunctionContext context;
    V11_CHECK(invocation.context(4U, &context), "no context");
    return context;
}

int sessionStampCases()
{
    int checked = 0;

    // nivalo-protocol fixtures/v1.1/vectors/session-stamp.json, "check": the device's session check.
    std::unique_ptr<DynamicJsonDocument> document = loadFixture("fixtures/v1.1/vectors/session-stamp.json");
    for (JsonObjectConst testCase : (*document)["check"].as<JsonArrayConst>())
    {
        context() = std::string("session-stamp.json check ") + str(testCase["id"]) + ": " + str(testCase["description"]);
        NivaloInvocation invocation;
        const bool stamped = !testCase["stamp"].isNull();
        invocation.prepare(CommandId, 42U, Utc, Utc + 300000, Utc + 100, testCase["arrival"][0].as<uint32_t>(),
                           testCase["arrival"][1].as<uint32_t>(), 80000, stamped,
                           stamped ? testCase["stamp"][0].as<uint32_t>() : 0U,
                           stamped ? testCase["stamp"][1].as<uint32_t>() : 0U);
        invocation.arm(3U);
        NivaloFunctionContext functionContext;
        V11_CHECK(invocation.context(3U, &functionContext), "no context");
        NivaloSession session;
        session.established = testCase["current"]["established"].as<bool>();
        session.confirmed = session.established;
        session.boot = testCase["current"]["epoch"][0].as<uint32_t>();
        session.connection = testCase["current"]["epoch"][1].as<uint32_t>();
        V11_CHECK(nivaloPublishedForSession(functionContext, session) == testCase["expect"].as<bool>(),
                  "expected " << (testCase["expect"].as<bool>() ? "a pass" : "a refusal"));
        checked++;
    }
    context() = "session-stamp.json check";
    V11_CHECK(checked >= 6, "the check cases were not found");

    context() = "a delivery stamped for the previous connection is refused in the new one";
    {
        // Published for (7, 3) after its birth; the device reconnected as (7, 4) before it landed.
        NivaloOperation operation;
        V11_CHECK(parseCommand(commandEnvelope("\"session\":{\"boot\":7,\"connection\":3},"), &operation) ==
                          NIVALO_DOWNLINK_IDENTIFIED &&
                      operation.valid,
                  "a stamped downlink was not accepted");
        V11_CHECK(operation.sessionStamped && operation.stampBoot == 7U && operation.stampConnection == 3U,
                  "stamp " << operation.stampBoot << "/" << operation.stampConnection);
        const NivaloFunctionContext stale = preparedContext(operation, 4U);
        V11_CHECK(stale.sessionStamped && stale.stampedBoot == 7U && stale.stampedConnection == 3U, "context stamp");
        V11_CHECK(!nivaloPublishedForSession(stale, currentSession(4U)), "a stale-epoch command passed");
        // The same publication arriving in (7, 3) passes while that session is current.
        const NivaloFunctionContext fresh = preparedContext(operation, 3U);
        V11_CHECK(fresh.sessionBoot == 7U && fresh.sessionConnection == 3U && fresh.stampedConnection == 3U,
                  "arrival and stamp mixed up");
        V11_CHECK(nivaloPublishedForSession(fresh, currentSession(3U)), "a command stamped for this session was refused");
        V11_CHECK(!nivaloPublishedForSession(fresh, currentSession(4U)), "the session changed before the effect");
        // A restart before the effect: the new boot's first connection number can be 3 again.
        NivaloSession rebooted = currentSession(3U);
        rebooted.boot = 8U;
        V11_CHECK(!nivaloPublishedForSession(fresh, rebooted), "a new boot with the same connection number passed");
        checked++;
    }

    context() = "the stamp, not the arrival epoch, is what the check compares";
    {
        // Stamped for (7, 3), arrived in (7, 4) and checked in (7, 4): the arrival epoch must not stand in for it.
        NivaloOperation operation;
        V11_CHECK(parseCommand(commandEnvelope("\"session\":{\"boot\":7,\"connection\":3},"), &operation) ==
                      NIVALO_DOWNLINK_IDENTIFIED,
                  "not identified");
        const NivaloFunctionContext stale = preparedContext(operation, 4U);
        V11_CHECK(stale.sessionConnection == 4U && stale.stampedConnection == 3U, "the stamp took the arrival epoch");
        // Stamped for (6, 4): same connection number, earlier boot.
        NivaloOperation earlierBoot;
        V11_CHECK(parseCommand(commandEnvelope("\"session\":{\"boot\":6,\"connection\":4},"), &earlierBoot) ==
                      NIVALO_DOWNLINK_IDENTIFIED,
                  "not identified");
        V11_CHECK(!nivaloPublishedForSession(preparedContext(earlierBoot, 4U), currentSession(4U)),
                  "a stamp of an earlier boot passed");
        checked++;
    }

    context() = "an unstamped delivery proves nothing, whatever re-arm says";
    {
        NivaloOperation operation;
        V11_CHECK(parseCommand(commandEnvelope(""), &operation) == NIVALO_DOWNLINK_IDENTIFIED && operation.valid,
                  "an unstamped downlink was not accepted");
        V11_CHECK(!operation.sessionStamped && operation.stampBoot == 0U && operation.stampConnection == 0U, "a stamp appeared");
        const NivaloFunctionContext unstamped = preparedContext(operation, 3U);
        V11_CHECK(!unstamped.sessionStamped && !nivaloPublishedForSession(unstamped, currentSession(3U)),
                  "an unstamped command passed the session check");
        checked++;
    }

    context() = "a malformed stamp makes the downlink unidentified";
    {
        const char *const Malformed[] = {
            "\"session\":{\"boot\":0,\"connection\":3},",          "\"session\":{\"boot\":7},",
            "\"session\":{\"boot\":7,\"connection\":3,\"x\":1},", "\"session\":[7,3],",
            "\"session\":null,",                                   "\"session\":{\"boot\":7.0,\"connection\":3},",
            "\"session\":{\"boot\":7,\"connection\":4294967296},"};
        for (const char *session : Malformed)
        {
            NivaloOperation operation;
            V11_CHECK(parseCommand(commandEnvelope(session), &operation) == NIVALO_DOWNLINK_DROPPED, session);
        }
        checked++;
    }

    context() = "the old helpers are unchanged by a stamp";
    {
        NivaloOperation operation;
        V11_CHECK(parseCommand(commandEnvelope("\"session\":{\"boot\":7,\"connection\":3},"), &operation) ==
                      NIVALO_DOWNLINK_IDENTIFIED,
                  "not identified");
        const NivaloFunctionContext stamped = preparedContext(operation, 3U);
        // Issued 12:00:00, published 12:00:05.250.
        V11_CHECK(stamped.sentAtMs == Utc + 250 && nivaloPublishAgeWithin(stamped, 5250U) &&
                      !nivaloPublishAgeWithin(stamped, 5249U),
                  "publish age");
        // Arrived at 80 s; the subscriptions were acknowledged at 10.2 s.
        V11_CHECK(nivaloArrivedAfterRearm(stamped, currentSession(3U), 69800U) &&
                      !nivaloArrivedAfterRearm(stamped, currentSession(3U), 69801U),
                  "re-arm");
        checked++;
    }
    return checked;
}

int invocationCases()
{
    int checked = 0;
    const int64_t Issued = Utc - 3000;
    const int64_t Expires = Utc + 297000;

    context() = "invocation: the context exists only for the armed token";
    {
        NivaloInvocation invocation;
        NivaloFunctionContext context;
        V11_CHECK(!invocation.context(5U, &context), "context before any invocation");
        invocation.prepare(CommandId, 42U, Issued, Expires, Utc, 7U, 3U, 12345);
        V11_CHECK(!invocation.context(0U, &context) && !invocation.context(5U, &context), "context before arming");
        invocation.arm(5U);
        V11_CHECK(invocation.context(5U, &context), "no context while running");
        V11_CHECK(std::strcmp(context.commandId, CommandId) == 0 && context.commandSeq == 42U &&
                      context.issuedAtMs == Issued && context.expiresAtMs == Expires && context.sentAtMs == Utc &&
                      context.sessionBoot == 7U && context.sessionConnection == 3U && context.receivedAtMs == 12345,
                  "context fields");
        V11_CHECK(!invocation.context(6U, &context) && !invocation.context(0U, &context), "context of another token");
        invocation.disarm();
        V11_CHECK(!invocation.context(5U, &context), "context after disarm");
        checked++;
    }

    context() = "invocation: the message is fixed with the handler's final result";
    {
        NivaloInvocation invocation;
        invocation.prepare(CommandId, 42U, Issued, Expires, Utc, 7U, 3U, 12345);
        V11_CHECK(!invocation.setMessage(5U, "early"), "message before arming");
        invocation.arm(5U);
        V11_CHECK(!invocation.setMessage(6U, "wrong token"), "message for another token");
        V11_CHECK(!invocation.setMessage(5U, "") && !invocation.setMessage(5U, " leading space") &&
                      !invocation.setMessage(5U, "line\nbreak") && !invocation.setMessage(5U, std::string(96, 'm').c_str()) &&
                      !invocation.setMessage(5U, NULL),
                  "invalid message text accepted");
        V11_CHECK(invocation.setMessage(5U, std::string(95, 'm').c_str()) &&
                      invocation.setMessage(5U, "rearming: switch on again in 12 s"),
                  "valid message refused");
        // Not final yet: no ACK carries it.
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) == NULL,
                  "a message before the result was final");
        invocation.complete(6U, NIVALO_FUNCTION_FAILED);
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) == NULL,
                  "another token completed it");
        invocation.complete(5U, NIVALO_FUNCTION_FAILED);
        V11_CHECK(!invocation.setMessage(5U, "changed after completion"), "the message changed after completion");
        const char *message =
            invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED));
        V11_CHECK(message != NULL && std::strcmp(message, "rearming: switch on again in 12 s") == 0, "terminal message");
        // A second completion does not move it to another result.
        invocation.complete(5U, NIVALO_FUNCTION_SUCCEEDED);
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_SUCCEEDED)) == NULL, "the result moved");
        // Every other answer to the same sequence, even with this ID, gets none.
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_ACCEPTED)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_RUNNING)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_ID_CONFLICT)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_INDETERMINATE,
                                                   NIVALO_CODE_REPLAY_SUPPRESSED)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_EXPIRED)) == NULL,
                  "another answer to this sequence carried the message");
        V11_CHECK(invocation.messageFor(ackFor(43U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED,
                                                   NIVALO_OPERATION_OTA)) == NULL,
                  "message on another operation's ACK");
        // Repeated from RAM (duplicate delivery, heartbeat, birth): the same message.
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) != NULL,
                  "the repeated terminal ACK lost its message");
        // A built-in requestDefinitions (seq 43) prepares nothing: it never gets the message.
        V11_CHECK(invocation.messageFor(ackFor(43U, "44444444-4444-4444-8444-44440000002b", NIVALO_ACK_SUCCEEDED)) == NULL,
                  "a built-in command inherited the message");
        // The next handler starts without one.
        invocation.prepare("44444444-4444-4444-8444-44440000002c", 44U, Issued, Expires, Utc, 7U, 3U, 12345);
        invocation.arm(6U);
        invocation.complete(6U, NIVALO_FUNCTION_SUCCEEDED);
        V11_CHECK(invocation.messageFor(ackFor(44U, "44444444-4444-4444-8444-44440000002c", NIVALO_ACK_SUCCEEDED)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) == NULL,
                  "a message carried over to the next command");
        checked++;
    }

    context() = "invocation: the outcome maps to the executor's result";
    V11_CHECK(nivaloFunctionResult(NIVALO_FUNCTION_SUCCEEDED).status == NIVALO_ACK_SUCCEEDED &&
                  nivaloFunctionResult(NIVALO_FUNCTION_FAILED).code == NIVALO_CODE_HANDLER_FAILED &&
                  nivaloFunctionResult(NIVALO_FUNCTION_UNKNOWN).code == NIVALO_CODE_EXECUTION_UNKNOWN,
              "outcome mapping");
    checked++;
    return checked;
}
// --- v1.2: the poll and the welcome (fixtures/v1.2/vectors/session.json, the device's side) ----------

std::string featureNames(uint8_t features)
{
    static const char *const Names[] = {"settings", "sleep", "store", "trial"};
    std::string names;
    for (unsigned i = 0U; i < 4U; i++)
        if ((features & (1U << i)) != 0U) names += std::string(names.empty() ? "" : ",") + Names[i];
    return names;
}

std::string listed(JsonVariantConst array)
{
    std::string names;
    for (JsonVariantConst item : array.as<JsonArrayConst>()) names += std::string(names.empty() ? "" : ",") + str(item);
    return names;
}

// A welcome as the server publishes it on x/down, through the device's parser.
bool parsedWelcome(JsonObjectConst step, NivaloWelcome *welcome)
{
    std::string payload;
    serializeJson(step["welcome"], payload);
    const std::string envelope =
        std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"33333333-3333-4333-8333-3333000000aa\",\"deviceId\":\"") +
        DeviceId + "\",\"sentAt\":\"2026-11-24T12:00:05Z\",\"session\":{\"boot\":" +
        std::to_string(step["session"][0].as<uint32_t>()) + ",\"connection\":" +
        std::to_string(step["session"][1].as<uint32_t>()) + "},\"payload\":" + payload + "}";
    NivaloTopics topics;
    topics.configure(DeviceId);
    std::vector<uint8_t> writable(envelope.begin(), envelope.end());
    return nivaloParseXDown(topics, topics.xDown(), writable.data(), writable.size(), welcome) == NIVALO_XDOWN_WELCOME;
}

// What the device publishes now: the poll the poller says is due, after the birth before its first welcome.
std::string sendDue(NivaloPoller &poller, int64_t nowMs)
{
    switch (poller.due(nowMs))
    {
    case NivaloPoller::SEND_NEW:
    {
        const uint32_t q = poller.nextQ();
        poller.opened(nowMs);
        return "poll " + std::to_string(q);
    }
    case NivaloPoller::REPEAT_WITH_BIRTH:
        poller.repeated(nowMs);
        return "birth,poll " + std::to_string(poller.q());
    case NivaloPoller::REPEAT:
        poller.repeated(nowMs);
        return "poll " + std::to_string(poller.q());
    default:
        return "";
    }
}

int pollCases()
{
    std::unique_ptr<DynamicJsonDocument> document = loadFixture("fixtures/v1.2/vectors/session.json");
    int checked = 0;

    context() = "session.json schedules.poll: when an unanswered poll goes again";
    {
        NivaloPoller poller;
        NivaloEpoch epoch;
        epoch.boot = 8U;
        epoch.connection = 1U;
        poller.start(epoch, 0U);
        V11_CHECK(sendDue(poller, 0) == "poll 1", "first poll");
        std::string repeats;
        for (int64_t ms = 1; ms <= 110000; ms++)
            if (!sendDue(poller, ms).empty()) repeats += std::string(repeats.empty() ? "" : ",") + std::to_string(ms / 1000);
        std::string expected;
        for (JsonVariantConst offset : (*document)["schedules"]["poll"]["offsets"].as<JsonArrayConst>())
            expected += std::string(expected.empty() ? "" : ",") + std::to_string(offset.as<int>());
        V11_CHECK(repeats == expected, repeats << " instead of " << expected);
        checked++;
    }

    for (JsonObjectConst testCase : (*document)["device"].as<JsonArrayConst>())
    {
        context() = std::string("session.json device ") + str(testCase["id"]) + ": " + str(testCase["description"]);
        uint8_t offered = 0U;
        for (JsonVariantConst name : testCase["offered"].as<JsonArrayConst>()) offered |= nivaloFeatureBit(str(name));
        NivaloPoller poller;
        int64_t nowMs = 0;
        int stepIndex = 0;
        for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
        {
            const std::string action = str(step["do"]);
            JsonObjectConst expect = step["expect"];
            std::string sent;
            nowMs += 1000;
            if (action == "connect")
            {
                NivaloEpoch epoch;
                epoch.boot = step["epoch"][0].as<uint32_t>();
                epoch.connection = step["epoch"][1].as<uint32_t>();
                poller.start(epoch, offered);
                sent = "birth," + sendDue(poller, nowMs);
            }
            else if (action == "repeat")
            {
                // Past the longest gap: the open poll is due again.
                nowMs += 30000;
                sent = sendDue(poller, nowMs);
            }
            else if (action == "ask")
            {
                poller.ask();
                sent = sendDue(poller, nowMs);
            }
            else if (action == "welcome")
            {
                NivaloWelcome welcome;
                V11_CHECK(parsedWelcome(step, &welcome), "step " << stepIndex << ": the welcome didn't parse");
                const bool counted = poller.take(welcome);
                V11_CHECK(counted == (std::string(str(expect["result"])) == "counted"),
                          "step " << stepIndex << ": " << (counted ? "counted" : "ignored"));
            }
            if (expect.containsKey("sent"))
                V11_CHECK(sent == listed(expect["sent"]), "step " << stepIndex << " sent " << sent);
            if (expect.containsKey("features"))
                V11_CHECK(featureNames(poller.features()) == listed(expect["features"]),
                          "step " << stepIndex << " uses " << featureNames(poller.features()));
            if (expect.containsKey("work"))
            {
                const char *work = poller.work() == NIVALO_WORK_NONE ? "none" : poller.work() == NIVALO_WORK_SLEEP ? "sleep" : "wait";
                V11_CHECK(std::string(work) == str(expect["work"]), "step " << stepIndex << " work " << work);
            }
            stepIndex++;
        }
        checked++;
    }

    context() = "a welcome of the right connection for the open poll counts once, and nothing after a stop";
    {
        NivaloPoller poller;
        NivaloEpoch epoch;
        epoch.boot = 8U;
        epoch.connection = 3U;
        poller.start(epoch, NIVALO_FEATURE_STORE);
        (void)sendDue(poller, 0);
        NivaloWelcome welcome;
        welcome.session = epoch;
        welcome.q = 1U;
        welcome.features = NIVALO_FEATURE_STORE | NIVALO_FEATURE_SLEEP;
        V11_CHECK(poller.take(welcome) && poller.features() == NIVALO_FEATURE_STORE, "counted, offered features only");
        V11_CHECK(!poller.take(welcome), "the same welcome again closes nothing");
        V11_CHECK(poller.due(100000) == NivaloPoller::NOTHING, "no poll without a reason after the welcome");
        poller.stop();
        V11_CHECK(poller.features() == 0U && poller.due(200000) == NivaloPoller::NOTHING, "a stopped connection uses nothing");
        checked++;
    }
    return checked;
}
} // namespace

int main()
{
    int checked = sessionCases();
    checked += pollCases();
    checked += framerCases();
    checked += filterCases();
    checked += sessionStampCases();
    checked += invocationCases();
    return finish("safe-actuator state", checked);
}

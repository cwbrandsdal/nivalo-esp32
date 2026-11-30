// Safe-actuator state (README, "Safe actuators"): the confirmed MQTT session an application checks
// before it switches an output on, the freshness rule for commands, and the command context and ACK
// message a handler sees. A mistake here lets a stale command energize an output or hides a silent
// broker.

#include "NivaloDownlink.h"
#include "NivaloInvocation.h"
#include "NivaloMqttFramer.h"
#include "NivaloSession.h"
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
        monitor.update(false, 7U, 1U, true, Utc, 1000, 0);
        V11_CHECK(!monitor.snapshot(1000).established, "established while disconnected");
        // CONNACK at 1990; this pass runs at 2000, after the birth and the catalog.
        monitor.update(true, 7U, 1U, true, Utc, 2000, 1990);
        s = monitor.snapshot(2000);
        V11_CHECK(s.established && s.confirmed && s.boot == 7U && s.connection == 1U && s.establishedAtUtcMs == Utc &&
                      s.establishedAtMonotonicMs == 2000 && s.brokerSilentMs == 10U,
                  "session not established from its CONNACK: silent " << s.brokerSilentMs);
        monitor.update(true, 7U, 1U, true, Utc + 5000, 7000, 6000);
        s = monitor.snapshot(7000);
        V11_CHECK(s.establishedAtUtcMs == Utc && s.establishedAtMonotonicMs == 2000 && s.brokerSilentMs == 1000U,
                  "the establishment time moved");
        checked++;
    }

    context() = "session: without a packet of its own the session is not confirmed";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, true, Utc, 2000, 0);
        const NivaloSession s = monitor.snapshot(2000);
        V11_CHECK(s.established && !s.confirmed, "confirmed without any packet from the broker");
        checked++;
    }

    context() = "session: a reconnect within one pass is a new session";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000);
        monitor.update(true, 7U, 2U, true, Utc + 60000, 62000, 61990);
        const NivaloSession s = monitor.snapshot(62000);
        V11_CHECK(s.established && s.connection == 2U && s.establishedAtUtcMs == Utc + 60000 && s.brokerSilentMs == 10U,
                  "a new connection kept the old session");
        checked++;
    }

    context() = "session: a known loss ends it at once, and a lost epoch never comes back";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000);
        monitor.markLost();
        NivaloSession s = monitor.snapshot(2001);
        V11_CHECK(!s.established && !s.confirmed && s.brokerSilentMs == 0U, "a lost session still counts");
        monitor.noteInbound(2001);
        V11_CHECK(!monitor.snapshot(2002).established, "a packet revived a lost session");
        monitor.update(true, 7U, 1U, true, Utc + 1000, 3000, 3000);
        V11_CHECK(!monitor.snapshot(3000).established, "the lost epoch was established again");
        monitor.update(false, 7U, 1U, true, Utc + 2000, 4000, 0);
        monitor.update(true, 7U, 2U, true, Utc + 9000, 11000, 10990);
        s = monitor.snapshot(11000);
        V11_CHECK(s.established && s.confirmed && s.connection == 2U && s.establishedAtUtcMs == Utc + 9000,
                  "the next session was not established");
        checked++;
    }

    context() = "session: a silent broker ends confirmed within the window";
    {
        NivaloSessionMonitor monitor;
        V11_CHECK(monitor.confirmWindowMs() == 70000U, "default window " << monitor.confirmWindowMs());
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000);
        V11_CHECK(monitor.snapshot(2000 + 69999).confirmed, "confirmed ended early");
        V11_CHECK(!monitor.snapshot(2000 + 70000).confirmed, "a silent broker stays confirmed");
        V11_CHECK(monitor.snapshot(2000 + 70000).established, "silence is not a lost connection");
        monitor.update(true, 7U, 1U, true, Utc + 80000, 82000, 81000);
        V11_CHECK(monitor.snapshot(82000).confirmed, "an answer did not confirm the session");
        monitor.update(true, 7U, 1U, true, Utc + 81000, 83000, 50000);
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
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000);
        V11_CHECK(!monitor.probeDue(11999), "probe before the interval");
        V11_CHECK(monitor.probeDue(12000), "no probe after the interval");
        monitor.probeSent(12000);
        V11_CHECK(!monitor.probeDue(12001), "probe repeated at once");
        V11_CHECK(monitor.probeDue(22000), "no second probe");
        V11_CHECK(monitor.snapshot(21999).confirmed && !monitor.snapshot(22000).confirmed, "probe window not enforced");
        monitor.probeSent(22000);
        monitor.update(true, 7U, 1U, true, Utc + 20100, 22100, 22100);
        V11_CHECK(monitor.snapshot(22100).confirmed && !monitor.probeDue(30000), "an answer did not end probing");
        V11_CHECK(monitor.setProbeInterval(0U) && !monitor.probeDue(1000000), "probing did not stop");
        checked++;
    }

    context() = "session: established without a valid clock";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, false, 0, 2000, 2000);
        V11_CHECK(monitor.snapshot(2000).establishedAtUtcMs == INT64_MAX, "an unknown establishment time");
        checked++;
    }
    return checked;
}

int feedAll(NivaloMqttFramer &framer, const std::vector<uint8_t> &bytes, std::vector<size_t> *completedAt)
{
    int packets = 0;
    for (size_t i = 0; i < bytes.size(); i++)
    {
        if (framer.feed(bytes[i]))
        {
            packets++;
            completedAt->push_back(i);
        }
    }
    return packets;
}

int framerCases()
{
    int checked = 0;

    context() = "framer: only complete packets count";
    {
        NivaloMqttFramer framer;
        // CONNACK, PINGRESP, then a PUBLISH whose 200-byte body needs two length bytes.
        std::vector<uint8_t> stream = {0x20, 0x02, 0x00, 0x00, 0xD0, 0x00, 0x30, 0xC8, 0x01};
        stream.insert(stream.end(), 200U, 0x41);
        std::vector<size_t> completedAt;
        V11_CHECK(feedAll(framer, stream, &completedAt) == 3, "packets " << completedAt.size());
        V11_CHECK(completedAt.size() == 3U && completedAt[0] == 3U && completedAt[1] == 5U &&
                      completedAt[2] == stream.size() - 1U,
                  "a packet counted before its last byte");
        checked++;
    }

    context() = "framer: a packet cut short never counts";
    {
        NivaloMqttFramer framer;
        const std::vector<uint8_t> partial = {0x30, 0x10, 0x00, 0x05, 0x61};
        std::vector<size_t> completedAt;
        V11_CHECK(feedAll(framer, partial, &completedAt) == 0, "a partial packet counted");
        // A new connection starts the framing again.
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

NivaloFunctionContext deliveredContext(int64_t issuedAtMs, int64_t sentAtMs, uint32_t connection)
{
    NivaloInvocation invocation;
    invocation.prepare(CommandId, 42U, issuedAtMs, issuedAtMs + 300000, sentAtMs, 7U, connection);
    invocation.arm(9U);
    NivaloFunctionContext context;
    V11_CHECK(invocation.context(9U, &context), "no context");
    return context;
}

NivaloSession currentSession(uint32_t connection, bool confirmed = true)
{
    NivaloSession session;
    session.established = true;
    session.confirmed = confirmed;
    session.boot = 7U;
    session.connection = connection;
    return session;
}

int freshnessCases()
{
    int checked = 0;
    const uint32_t MaxQueued = 5000U;

    context() = "freshness: a command published soon after it was issued, in this session";
    V11_CHECK(nivaloCommandIsFresh(deliveredContext(Utc, Utc + 800, 3U), currentSession(3U), MaxQueued),
              "a fresh command was refused");
    V11_CHECK(nivaloCommandIsFresh(deliveredContext(Utc, Utc + 5000, 3U), currentSession(3U), MaxQueued),
              "the limit itself was refused");
    checked++;

    context() = "freshness: the review's case, a command issued before the birth and redelivered after it";
    {
        // Server clock: birth seen at 100 s; device clock 10 s behind. The command was issued at
        // 92 s, before the session existed, and published again after the birth at 100.5 s.
        const int64_t issued = Utc + 92000;
        const int64_t republished = Utc + 100500;
        V11_CHECK(!nivaloCommandIsFresh(deliveredContext(issued, republished, 3U), currentSession(3U), MaxQueued),
                  "a command issued before the session was accepted");
        checked++;
    }

    context() = "freshness: a command queued through a 20-minute outage";
    V11_CHECK(!nivaloCommandIsFresh(deliveredContext(Utc, Utc + 20 * 60000, 3U), currentSession(3U), MaxQueued),
              "a stale command was accepted");
    checked++;

    context() = "freshness: anything unproven is refused";
    V11_CHECK(!nivaloCommandIsFresh(deliveredContext(Utc, Utc + 800, 2U), currentSession(3U), MaxQueued),
              "a command from another session");
    V11_CHECK(!nivaloCommandIsFresh(deliveredContext(Utc, Utc + 800, 3U), currentSession(3U, false), MaxQueued),
              "an unconfirmed session");
    {
        NivaloSession lost = currentSession(3U);
        lost.established = false;
        V11_CHECK(!nivaloCommandIsFresh(deliveredContext(Utc, Utc + 800, 3U), lost, MaxQueued), "a lost session");
    }
    V11_CHECK(!nivaloCommandIsFresh(deliveredContext(Utc, Utc - 1, 3U), currentSession(3U), MaxQueued),
              "published before it was issued");
    V11_CHECK(!nivaloCommandIsFresh(deliveredContext(Utc, 0, 3U), currentSession(3U), MaxQueued), "no sentAt");
    V11_CHECK(!nivaloCommandIsFresh(deliveredContext(0, 0, 3U), currentSession(3U), MaxQueued), "no times at all");
    checked++;

    context() = "freshness: the delivery's sentAt comes from the envelope";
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
        invocation.prepare(CommandId, 42U, Issued, Expires, Utc, 7U, 3U);
        V11_CHECK(!invocation.context(0U, &context) && !invocation.context(5U, &context), "context before arming");
        invocation.arm(5U);
        V11_CHECK(invocation.context(5U, &context), "no context while running");
        V11_CHECK(std::strcmp(context.commandId, CommandId) == 0 && context.commandSeq == 42U &&
                      context.issuedAtMs == Issued && context.expiresAtMs == Expires && context.sentAtMs == Utc &&
                      context.sessionBoot == 7U && context.sessionConnection == 3U,
                  "context fields");
        V11_CHECK(!invocation.context(6U, &context) && !invocation.context(0U, &context), "context of another token");
        invocation.disarm();
        V11_CHECK(!invocation.context(5U, &context), "context after disarm");
        checked++;
    }

    context() = "invocation: the message goes only with this command's own terminal ACK";
    {
        NivaloInvocation invocation;
        invocation.prepare(CommandId, 42U, Issued, Expires, Utc, 7U, 3U);
        V11_CHECK(!invocation.setMessage(5U, "early"), "message before arming");
        invocation.arm(5U);
        V11_CHECK(!invocation.setMessage(6U, "wrong token"), "message for another token");
        V11_CHECK(!invocation.setMessage(5U, "") && !invocation.setMessage(5U, " leading space") &&
                      !invocation.setMessage(5U, "line\nbreak") && !invocation.setMessage(5U, std::string(96, 'm').c_str()) &&
                      !invocation.setMessage(5U, NULL),
                  "invalid message text accepted");
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) == NULL,
                  "a message nobody set");
        V11_CHECK(invocation.setMessage(5U, std::string(95, 'm').c_str()) &&
                      invocation.setMessage(5U, "rearming: switch on again in 12 s"),
                  "valid message refused");
        const char *message =
            invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED));
        V11_CHECK(message != NULL && std::strcmp(message, "rearming: switch on again in 12 s") == 0, "terminal message");
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_SUCCEEDED)) != NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_INDETERMINATE,
                                                   NIVALO_CODE_EXECUTION_UNKNOWN)) != NULL,
                  "message missing on another terminal status");
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_ACCEPTED)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_RUNNING)) == NULL,
                  "message on a non-terminal ACK");
        // A different delivery reusing this sequence, even with this ID, gets its own answer.
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_ID_CONFLICT)) == NULL &&
                      invocation.messageFor(ackFor(42U, "55555555-5555-4555-8555-55550000002a", NIVALO_ACK_FAILED,
                                                   NIVALO_CODE_ID_CONFLICT)) == NULL,
                  "an id_conflict answer carried the message");
        V11_CHECK(invocation.messageFor(ackFor(43U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_OTA_REJECTED,
                                                   NIVALO_OPERATION_OTA)) == NULL,
                  "message on another operation's ACK");
        // Repeated from RAM after the invocation ended (heartbeat, birth): the same message.
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) != NULL,
                  "the repeated terminal ACK lost its message");
        invocation.prepare("44444444-4444-4444-8444-44440000002b", 43U, Issued, Expires, Utc, 7U, 3U);
        invocation.arm(6U);
        V11_CHECK(!invocation.setMessage(5U, "late"), "message for the earlier invocation");
        V11_CHECK(invocation.messageFor(ackFor(43U, "44444444-4444-4444-8444-44440000002b", NIVALO_ACK_SUCCEEDED)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) == NULL,
                  "a message carried over to the next command");
        checked++;
    }
    return checked;
}
} // namespace

int main()
{
    int checked = sessionCases();
    checked += framerCases();
    checked += freshnessCases();
    checked += invocationCases();
    return finish("safe-actuator state", checked);
}

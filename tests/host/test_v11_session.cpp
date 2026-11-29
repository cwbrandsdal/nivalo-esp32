// Safe-actuator state (README, "Safe actuators"): the confirmed MQTT session an application checks
// before it switches an output on, and the command context and ACK message a handler sees. A
// mistake here lets a stale command energize an output or hides a silent broker.

#include "NivaloInvocation.h"
#include "NivaloSession.h"
#include "v11_test_support.h"

#include <cstring>
#include <string>

using namespace v11test;

namespace
{
const int64_t Utc = 1795521605000LL; // 2026-11-24T12:00:05.000Z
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

    context() = "session: established once connected, with its epoch and time";
    {
        NivaloSessionMonitor monitor;
        NivaloSession s = monitor.snapshot(1000);
        V11_CHECK(!s.established && !s.confirmed && s.establishedAtUtcMs == 0, "established before any connection");
        monitor.update(false, 7U, 1U, true, Utc, 1000, 0);
        V11_CHECK(!monitor.snapshot(1000).established, "established while disconnected");
        monitor.update(true, 7U, 1U, true, Utc, 2000, 1990);
        s = monitor.snapshot(2000);
        V11_CHECK(s.established && s.confirmed && s.boot == 7U && s.connection == 1U && s.establishedAtUtcMs == Utc &&
                      s.establishedAtMonotonicMs == 2000 && s.brokerSilentMs == 0U,
                  "session not established");
        // Later passes keep the establishment time.
        monitor.update(true, 7U, 1U, true, Utc + 5000, 7000, 6000);
        s = monitor.snapshot(7000);
        V11_CHECK(s.establishedAtUtcMs == Utc && s.establishedAtMonotonicMs == 2000 && s.brokerSilentMs == 1000U,
                  "the establishment time moved");
        checked++;
    }

    context() = "session: a reconnect within one pass is a new session";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000);
        // The connection dropped and came back before the next pass: a new connection epoch.
        monitor.update(true, 7U, 2U, true, Utc + 60000, 62000, 62000);
        const NivaloSession s = monitor.snapshot(62000);
        V11_CHECK(s.established && s.connection == 2U && s.establishedAtUtcMs == Utc + 60000,
                  "a new connection kept the old establishment time");
        checked++;
    }

    context() = "session: lost, then established again";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, true, Utc, 2000, 2000);
        monitor.update(false, 7U, 1U, true, Utc + 1000, 3000, 2000);
        NivaloSession s = monitor.snapshot(3000);
        V11_CHECK(!s.established && !s.confirmed && s.brokerSilentMs == 0U, "a lost session still counts");
        monitor.update(true, 7U, 2U, true, Utc + 9000, 11000, 11000);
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
        // Any packet from the broker confirms it again.
        monitor.update(true, 7U, 1U, true, Utc + 80000, 82000, 81000);
        V11_CHECK(monitor.snapshot(82000).confirmed, "an answer did not confirm the session");
        // An older inbound time never moves it back.
        monitor.update(true, 7U, 1U, true, Utc + 81000, 83000, 50000);
        V11_CHECK(monitor.snapshot(83000).brokerSilentMs == 2000U, "inbound time moved back");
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
        // No answer: the next probe one interval later, and confirmed ends 10 s after the probe.
        V11_CHECK(monitor.probeDue(22000), "no second probe");
        V11_CHECK(monitor.snapshot(21999).confirmed && !monitor.snapshot(22000).confirmed, "probe window not enforced");
        // An answer resets the silence.
        monitor.probeSent(22000);
        monitor.update(true, 7U, 1U, true, Utc + 20100, 22100, 22100);
        V11_CHECK(monitor.snapshot(22100).confirmed && !monitor.probeDue(30000), "an answer did not end probing");
        V11_CHECK(monitor.setProbeInterval(0U) && !monitor.probeDue(1000000), "probing did not stop");
        checked++;
    }

    context() = "session: established without a valid clock is never later than a command";
    {
        NivaloSessionMonitor monitor;
        monitor.update(true, 7U, 1U, false, 0, 2000, 2000);
        V11_CHECK(monitor.snapshot(2000).establishedAtUtcMs == INT64_MAX, "an unknown establishment time");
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
        invocation.prepare(CommandId, 42U, Issued, Expires, 7U, 3U);
        V11_CHECK(!invocation.context(0U, &context) && !invocation.context(5U, &context), "context before arming");
        invocation.arm(5U);
        V11_CHECK(invocation.context(5U, &context), "no context while running");
        V11_CHECK(std::strcmp(context.commandId, CommandId) == 0 && context.commandSeq == 42U &&
                      context.issuedAtMs == Issued && context.expiresAtMs == Expires && context.sessionBoot == 7U &&
                      context.sessionConnection == 3U,
                  "context fields");
        // Another operation runs (or none): no context.
        V11_CHECK(!invocation.context(6U, &context) && !invocation.context(0U, &context), "context of another token");
        invocation.disarm();
        V11_CHECK(!invocation.context(5U, &context), "context after disarm");
        checked++;
    }

    context() = "invocation: the message goes only with this command's terminal ACK";
    {
        NivaloInvocation invocation;
        invocation.prepare(CommandId, 42U, Issued, Expires, 7U, 3U);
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
        V11_CHECK(invocation.messageFor(ackFor(43U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) == NULL &&
                      invocation.messageFor(ackFor(42U, "55555555-5555-4555-8555-55550000002a", NIVALO_ACK_FAILED,
                                                   NIVALO_CODE_ID_CONFLICT)) == NULL &&
                      invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_OTA_REJECTED,
                                                   NIVALO_OPERATION_OTA)) == NULL,
                  "message on another operation's ACK");
        // Repeated from RAM after the invocation ended (heartbeat, birth): the same message.
        invocation.disarm();
        V11_CHECK(invocation.messageFor(ackFor(42U, CommandId, NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED)) != NULL,
                  "the repeated terminal ACK lost its message");
        V11_CHECK(!invocation.setMessage(5U, "late"), "message after the invocation");
        // The next command starts without one.
        invocation.prepare("44444444-4444-4444-8444-44440000002b", 43U, Issued, Expires, 7U, 3U);
        invocation.arm(6U);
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
    checked += invocationCases();
    return finish("safe-actuator state", checked);
}

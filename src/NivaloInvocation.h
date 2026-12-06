#ifndef NIVALO_INVOCATION_H
#define NIVALO_INVOCATION_H

// What a function handler may know about the command that invoked it, and the message it may
// attach to that command's terminal ACK (NivaloDevice::functionContext() and
// setFunctionMessage()). Arduino-free; the host tests drive it directly.

#include <stddef.h>
#include <stdint.h>

#include "NivaloExecutor.h"
#include "NivaloSession.h"
#include "NivaloWire.h"

struct NivaloFunctionContext
{
    char commandId[37] = {0};
    uint32_t commandSeq = 0U;
    // The command payload's issuedAt and expiresAt: server UTC, Unix milliseconds.
    int64_t issuedAtMs = 0;
    int64_t expiresAtMs = 0;
    // The envelope sentAt of the delivery being run: when the platform published it, on the same
    // server clock as issuedAtMs. 0 when unknown.
    int64_t sentAtMs = 0;
    // The session epoch (NivaloSession boot and connection) the delivery arrived in, and when it
    // arrived (monotonic ms since boot, the device's own timer).
    uint32_t sessionBoot = 0U;
    uint32_t sessionConnection = 0U;
    int64_t receivedAtMs = 0;
    // The delivery's session stamp (nivalo-protocol#7): the session epoch the platform published it
    // for, after it had processed that session's birth. It can be another session's than the one
    // the delivery arrived in (published before a reconnect the platform hadn't seen yet).
    // sessionStamped is false when the delivery carried none (a platform that doesn't stamp, a
    // session whose birth it hasn't processed, or a payload stored before it reserved room for
    // one); stampedBoot and stampedConnection are 0 then.
    bool sessionStamped = false;
    uint32_t stampedBoot = 0U;
    uint32_t stampedConnection = 0U;
};

class NivaloInvocation
{
public:
    // Before the claim, when a generic command's handler is prepared. Clears the context, the
    // message and the result of the previous invocation.
    void prepare(const char *commandId, uint32_t commandSeq, int64_t issuedAtMs, int64_t expiresAtMs,
                 int64_t sentAtMs, uint32_t sessionBoot, uint32_t sessionConnection, int64_t receivedAtMs,
                 bool sessionStamped = false, uint32_t stampedBoot = 0U, uint32_t stampedConnection = 0U);
    // The same for a parsed delivery (what the device calls): its ID, sequence, times and session
    // stamp, with the session epoch it arrived in (arrivalBoot, arrivalConnection) and when.
    void prepare(const NivaloOperation &operation, uint32_t arrivalBoot, uint32_t arrivalConnection, int64_t receivedAtMs);
    // The executor's token for this invocation (armPrepared), or 0 when the final clock reading
    // refused it (disarmPrepared).
    void arm(uint32_t token) { _token = token; }
    void disarm() { _token = 0U; }

    // The context while activeToken (the executor's NivaloExecutor::activeToken()) is this
    // invocation's: during the handler call and until a PENDING handler's result is recorded.
    bool context(uint32_t activeToken, NivaloFunctionContext *out) const;
    // 1-95 bytes of text (spec 10.5), copied; while activeToken is this invocation's and its
    // result is not final yet. Replaces an earlier message of the same invocation.
    bool setMessage(uint32_t activeToken, const char *message);
    // The handler's result is final (it returned one, or its PENDING completion is being
    // recorded): the message is fixed from here on and belongs to exactly this result.
    void complete(uint32_t token, NivaloFunctionOutcome outcome);
    // The message to send with ack, or NULL: only on this invocation's own final result for its
    // command, never on another answer to the same sequence (replay_suppressed, id_conflict) or to
    // another operation.
    const char *messageFor(const NivaloAck &ack) const;

private:
    NivaloFunctionContext _context;
    uint32_t _token = 0U;
    bool _prepared = false;
    bool _completed = false;
    NivaloResult _result;
    char _message[NivaloV11::MaxAckMessageBytes + 1U] = {0};
};

// The ACK result the executor records for a handler outcome.
NivaloResult nivaloFunctionResult(NivaloFunctionOutcome outcome);

// The session check (spec 10.4, nivalo-protocol#7), a proof: the delivery carries a session stamp,
// the stamp is the epoch it arrived in, and session (read now, with device.session()) is still that
// session, established. Then the platform published it after it had processed this session's birth,
// so nothing published for an earlier session, or before this one's birth, passes; no re-arm delay is
// needed. False without a stamp (a platform that doesn't stamp yet, or a session whose birth it
// hasn't processed once it has seen the session), and false with the stamp of another session (a
// delivery published before a reconnect the platform hadn't seen yet). Evaluate it right before
// the effect, on the loop task, with a fresh device.session(): a pass from before a wait or a
// hand-off doesn't count. It says nothing about when the command was issued:
// nivaloPublishAgeWithin() bounds the time from issuance to publication only.
bool nivaloPublishedForSession(const NivaloFunctionContext &context, const NivaloSession &session);

// A filter, not a proof: the platform published this delivery at most maxQueuedMs after it issued
// the command (sentAt - issuedAt, both the platform's clock). It drops commands that sat in the
// platform's queue (an outage, a restart, a busy device). It bounds only that interval, from
// issuance to publication: the time on the way to the device and before the handler runs is
// outside it, so it is no limit on how old a command is when it takes effect. A publish that left
// the gateway in time and was delayed on its way passes, so it cannot show that a command was
// issued after this session started. Use it together with nivaloPublishedForSession() (or, on a
// platform that doesn't stamp, nivaloArrivedAfterRearm()) and an output lease of the
// application's own (README, "Safe actuators").
bool nivaloPublishAgeWithin(const NivaloFunctionContext &context, uint32_t maxQueuedMs);

// A heuristic, not a proof: the delivery arrived in the current session, while it was confirmed,
// and at least rearmDelayMs after the later of: the broker granted both subscriptions, and the
// broker started being heard without a gap. Nothing published before the subscription arrives
// (clean session, no retained commands), and the delay is meant to outlast an ordinary delay on
// the way from the platform. Nothing bounds a single publication's delay, so one held up longer
// passes (README, "Safe actuators"). On a platform that stamps sessions, nivaloPublishedForSession()
// replaces it; it is not a fallback for an unstamped delivery there.
bool nivaloArrivedAfterRearm(const NivaloFunctionContext &context, const NivaloSession &session, uint32_t rearmDelayMs);

#endif

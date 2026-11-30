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
    // The session epoch (NivaloSession boot and connection) the command arrived in.
    uint32_t sessionBoot = 0U;
    uint32_t sessionConnection = 0U;
};

class NivaloInvocation
{
public:
    // Before the claim, when a generic command's handler is prepared. Clears the context and the
    // message of the previous invocation.
    void prepare(const char *commandId, uint32_t commandSeq, int64_t issuedAtMs, int64_t expiresAtMs,
                 int64_t sentAtMs, uint32_t sessionBoot, uint32_t sessionConnection);
    // The executor's token for this invocation (armPrepared), or 0 when the final clock reading
    // refused it (disarmPrepared).
    void arm(uint32_t token) { _token = token; }
    void disarm() { _token = 0U; }

    // The context while activeToken (the executor's NivaloExecutor::activeToken()) is this
    // invocation's: during the handler call and until a PENDING handler's result is recorded.
    bool context(uint32_t activeToken, NivaloFunctionContext *out) const;
    // 1-95 bytes of text (spec 10.5), copied; while activeToken is this invocation's. Replaces an
    // earlier message of the same invocation.
    bool setMessage(uint32_t activeToken, const char *message);
    // The message to send with ack, or NULL: only on a terminal ACK (succeeded, failed or
    // indeterminate) of this invocation's command.
    const char *messageFor(const NivaloAck &ack) const;

private:
    NivaloFunctionContext _context;
    uint32_t _token = 0U;
    bool _prepared = false;
    char _message[NivaloV11::MaxAckMessageBytes + 1U] = {0};
};

// Whether a command may switch an output on: it arrived in the current session, that session is
// established and confirmed, and the platform published this delivery at most maxQueuedMs after
// issuing the command.
//
// Why that proves it is not stale, without comparing the device's clock with the server's: the
// device connects with a clean session and commands are never retained (spec sections 1 and 2),
// so the broker delivers a command on this connection only if it was published after this
// connection subscribed. sentAt and issuedAt are both the platform's clock, so their difference is
// the command's true age when it was published. A command delivered now was therefore issued at
// most maxQueuedMs before this session subscribed. A command queued during an outage, or sent
// before a restart, is republished after the next birth with its old issuedAt: its age is the
// outage, and it is refused. A fresh command that waited in the platform's queue longer (for
// example while the device was busy) is refused too; sending it again works.
bool nivaloCommandIsFresh(const NivaloFunctionContext &context, const NivaloSession &session, uint32_t maxQueuedMs);

#endif

#ifndef NIVALO_INVOCATION_H
#define NIVALO_INVOCATION_H

// What a function handler may know about the command that invoked it, and the message it may
// attach to that command's terminal ACK (NivaloDevice::functionContext() and
// setFunctionMessage()). Arduino-free; the host tests drive it directly.

#include <stddef.h>
#include <stdint.h>

#include "NivaloExecutor.h"
#include "NivaloWire.h"

struct NivaloFunctionContext
{
    char commandId[37] = {0};
    uint32_t commandSeq = 0U;
    // The command payload's issuedAt and expiresAt: server UTC, Unix milliseconds.
    int64_t issuedAtMs = 0;
    int64_t expiresAtMs = 0;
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
                 uint32_t sessionBoot, uint32_t sessionConnection);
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

#endif

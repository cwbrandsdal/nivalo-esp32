#include "NivaloInvocation.h"

#include <string.h>

void NivaloInvocation::prepare(const char *commandId, uint32_t commandSeq, int64_t issuedAtMs, int64_t expiresAtMs,
                               int64_t sentAtMs, uint32_t sessionBoot, uint32_t sessionConnection)
{
    _context = NivaloFunctionContext();
    if (commandId != NULL)
    {
        const size_t length = strnlen(commandId, sizeof(_context.commandId) - 1U);
        memcpy(_context.commandId, commandId, length);
        _context.commandId[length] = '\0';
    }
    _context.commandSeq = commandSeq;
    _context.issuedAtMs = issuedAtMs;
    _context.expiresAtMs = expiresAtMs;
    _context.sentAtMs = sentAtMs;
    _context.sessionBoot = sessionBoot;
    _context.sessionConnection = sessionConnection;
    _token = 0U;
    _prepared = true;
    _message[0] = '\0';
}

bool NivaloInvocation::context(uint32_t activeToken, NivaloFunctionContext *out) const
{
    if (!_prepared || _token == 0U || activeToken != _token || out == NULL)
    {
        return false;
    }
    *out = _context;
    return true;
}

bool NivaloInvocation::setMessage(uint32_t activeToken, const char *message)
{
    if (!_prepared || _token == 0U || activeToken != _token ||
        !nivaloIsText(message, NivaloV11::MaxAckMessageBytes))
    {
        return false;
    }
    memcpy(_message, message, strlen(message) + 1U);
    return true;
}

const char *NivaloInvocation::messageFor(const NivaloAck &ack) const
{
    // An id_conflict answers a different delivery that reuses this sequence (or even this ID): never
    // this invocation's result.
    const bool terminal = (ack.result.status == NIVALO_ACK_SUCCEEDED || ack.result.status == NIVALO_ACK_FAILED ||
                           ack.result.status == NIVALO_ACK_INDETERMINATE) &&
                          ack.result.code != NIVALO_CODE_ID_CONFLICT;
    if (!_prepared || _message[0] == '\0' || !terminal || ack.operationClass != NIVALO_OPERATION_COMMAND ||
        ack.seq != _context.commandSeq || strcmp(ack.id, _context.commandId) != 0)
    {
        return NULL;
    }
    return _message;
}

bool nivaloCommandIsFresh(const NivaloFunctionContext &context, const NivaloSession &session, uint32_t maxQueuedMs)
{
    return session.established && session.confirmed && context.sessionBoot == session.boot &&
           context.sessionConnection == session.connection && context.sentAtMs > 0 &&
           context.issuedAtMs > 0 && context.sentAtMs >= context.issuedAtMs &&
           context.sentAtMs - context.issuedAtMs <= (int64_t)maxQueuedMs;
}

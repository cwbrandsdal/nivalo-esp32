#include "NivaloInvocation.h"

#include <string.h>

void NivaloInvocation::prepare(const char *commandId, uint32_t commandSeq, int64_t issuedAtMs, int64_t expiresAtMs,
                               int64_t sentAtMs, uint32_t sessionBoot, uint32_t sessionConnection,
                               int64_t receivedAtMs, bool sessionStamped, uint32_t stampedBoot,
                               uint32_t stampedConnection)
{
    _context = NivaloFunctionContext();
    if (commandId != NULL)
    {
        const size_t length = strnlen(commandId, sizeof(_context.commandId) - 1U);
        memcpy(_context.commandId, commandId, length);
        _context.commandId[length] = 0;
    }
    _context.commandSeq = commandSeq;
    _context.issuedAtMs = issuedAtMs;
    _context.expiresAtMs = expiresAtMs;
    _context.sentAtMs = sentAtMs;
    _context.sessionBoot = sessionBoot;
    _context.sessionConnection = sessionConnection;
    _context.receivedAtMs = receivedAtMs;
    _context.sessionStamped = sessionStamped;
    _context.stampedBoot = sessionStamped ? stampedBoot : 0U;
    _context.stampedConnection = sessionStamped ? stampedConnection : 0U;
    _token = 0U;
    _prepared = true;
    _completed = false;
    _result = NivaloResult();
    _message[0] = 0;
}

void NivaloInvocation::prepare(const NivaloOperation &operation, uint32_t arrivalBoot, uint32_t arrivalConnection,
                               int64_t receivedAtMs)
{
    prepare(operation.id, operation.seq, operation.issuedAtMs, operation.expiresAtMs, operation.sentAtMs, arrivalBoot,
            arrivalConnection, receivedAtMs, operation.sessionStamped, operation.stampBoot, operation.stampConnection);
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
    if (!_prepared || _completed || _token == 0U || activeToken != _token ||
        !nivaloIsText(message, NivaloV11::MaxAckMessageBytes))
    {
        return false;
    }
    memcpy(_message, message, strlen(message) + 1U);
    return true;
}

void NivaloInvocation::complete(uint32_t token, NivaloFunctionOutcome outcome)
{
    if (!_prepared || _completed || _token == 0U || token != _token || outcome == NIVALO_FUNCTION_PENDING)
    {
        return;
    }
    _completed = true;
    _result = nivaloFunctionResult(outcome);
}

const char *NivaloInvocation::messageFor(const NivaloAck &ack) const
{
    if (!_prepared || !_completed || _message[0] == 0 || ack.operationClass != NIVALO_OPERATION_COMMAND ||
        ack.seq != _context.commandSeq || strcmp(ack.id, _context.commandId) != 0 ||
        ack.result.status != _result.status || ack.result.code != _result.code)
    {
        return NULL;
    }
    return _message;
}

NivaloResult nivaloFunctionResult(NivaloFunctionOutcome outcome)
{
    switch (outcome)
    {
    case NIVALO_FUNCTION_SUCCEEDED:
        return nivaloResult(NIVALO_ACK_SUCCEEDED);
    case NIVALO_FUNCTION_FAILED:
        return nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED);
    default:
        // Anything the handler cannot vouch for may have had an effect.
        return nivaloResult(NIVALO_ACK_INDETERMINATE, NIVALO_CODE_EXECUTION_UNKNOWN);
    }
}

bool nivaloPublishedForSession(const NivaloFunctionContext &context, const NivaloSession &session)
{
    // Stamped for the session it arrived in (a stamp is never 0), and that session is still the
    // established one now.
    return context.sessionStamped && context.stampedBoot != 0U && context.stampedConnection != 0U &&
           context.stampedBoot == context.sessionBoot && context.stampedConnection == context.sessionConnection &&
           session.established && session.boot == context.sessionBoot && session.connection == context.sessionConnection;
}

bool nivaloPublishAgeWithin(const NivaloFunctionContext &context, uint32_t maxQueuedMs)
{
    return context.sentAtMs > 0 && context.issuedAtMs > 0 && context.sentAtMs >= context.issuedAtMs &&
           context.sentAtMs - context.issuedAtMs <= (int64_t)maxQueuedMs;
}

bool nivaloArrivedAfterRearm(const NivaloFunctionContext &context, const NivaloSession &session, uint32_t rearmDelayMs)
{
    if (!session.established || !session.confirmed || context.sessionBoot != session.boot ||
        context.sessionConnection != session.connection || context.receivedAtMs <= 0 ||
        session.confirmedSinceMonotonicMs <= 0 || session.subscribedAtMonotonicMs <= 0)
    {
        return false;
    }
    // From the later of: the broker acknowledged both subscriptions (nothing published before can
    // arrive here), and the broker has been heard without a gap since.
    const int64_t from = session.confirmedSinceMonotonicMs > session.subscribedAtMonotonicMs
                             ? session.confirmedSinceMonotonicMs
                             : session.subscribedAtMonotonicMs;
    return context.receivedAtMs - from >= (int64_t)rearmDelayMs;
}

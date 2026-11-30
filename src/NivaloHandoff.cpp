#include "NivaloHandoff.h"

#include <string.h>

void NivaloHandoff::attach(NivaloExecutor &executor)
{
    _executor = &executor;
    executor.handOffInvocations(true);
}

NivaloHandoff::Turn NivaloHandoff::beginService()
{
    uint8_t state = _state.load(std::memory_order_acquire);
    if (state == TAKEN)
    {
        return SKETCH_HOLDS;
    }
    if (state == OFFERED)
    {
        if (!_state.compare_exchange_strong(state, (uint8_t)SERVICE, std::memory_order_acquire,
                                            std::memory_order_relaxed))
        {
            // The sketch took it in the meantime.
            return SKETCH_HOLDS;
        }
        // One bounded step: a fresh reading against the deadline. Unless that passed, the offer is
        // takeable again straight away.
        if (_executor != NULL && _executor->offeredToken() != 0U && !_executor->withdrawOfferedIfRefused())
        {
            _state.store(OFFERED, std::memory_order_release);
            return OFFER_WAITING;
        }
    }
    else if (state == RETURNED && _executor != NULL)
    {
        _executor->resolveOffered(_returned.invoked, _returned.outcome, _returned.refusal, _returned.deferred);
    }
    _state.store(SERVICE, std::memory_order_relaxed);
    return SERVICE_PASS;
}

void NivaloHandoff::endService()
{
    const bool waiting =
        _executor != NULL && _executor->offeredToken() != 0U && !_executor->withdrawOfferedIfRefused();
    _state.store(waiting ? OFFERED : IDLE, std::memory_order_release);
}

bool NivaloHandoff::takeCompletion(NivaloHandoffCompletion *completion)
{
    return completion != NULL && _completions.take(*completion);
}

bool NivaloHandoff::completionApplies(const NivaloHandoffCompletion &completion) const
{
    return _executor != NULL && completion.token != 0U && completion.token == _executor->activeToken() &&
           _executor->offeredToken() == 0U;
}

bool NivaloHandoff::runOffered()
{
    uint8_t expected = OFFERED;
    if (_executor == NULL ||
        !_state.compare_exchange_strong(expected, (uint8_t)TAKEN, std::memory_order_acquire, std::memory_order_relaxed))
    {
        return false;
    }
    Returned returned;
    const uint32_t token = _executor->offeredToken();
    if (_executor->checkOffered(&returned.refusal, &returned.deferred))
    {
        _callToken = token;
        _completionAdmitted = false;
        _inCall = true;
        returned.outcome = _executor->invokeOffered();
        _inCall = false;
        returned.invoked = true;
        // A result is final: a later completion is refused, and one made during the call is dropped.
        if (returned.outcome != NIVALO_FUNCTION_PENDING)
        {
            _completionAdmitted = true;
        }
    }
    _returned = returned;
    _state.store(RETURNED, std::memory_order_release);
    return true;
}

bool NivaloHandoff::complete(uint32_t token, NivaloFunctionOutcome outcome, const char *message)
{
    if (token == 0U || token != _callToken || _completionAdmitted || outcome == NIVALO_FUNCTION_PENDING)
    {
        return false;
    }
    NivaloHandoffCompletion completion;
    completion.token = token;
    completion.outcome = outcome;
    completion.message[0] = '\0';
    if (message != NULL && nivaloIsText(message, NivaloV11::MaxAckMessageBytes))
    {
        memcpy(completion.message, message, strlen(message) + 1U);
    }
    if (!_completions.post(completion))
    {
        return false;
    }
    // Once. The token stays the running handler's functionToken() until it returns.
    _completionAdmitted = true;
    return true;
}

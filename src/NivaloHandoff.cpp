#include "NivaloHandoff.h"

#include <string.h>

void NivaloHandoff::attach(NivaloExecutor &executor)
{
    _executor = &executor;
    executor.handOffInvocations(true);
}

bool NivaloHandoff::beginService()
{
    uint8_t state = _state.load(std::memory_order_acquire);
    if (state == TAKEN)
    {
        return false;
    }
    if (state == OFFERED &&
        !_state.compare_exchange_strong(state, (uint8_t)SERVICE, std::memory_order_acquire, std::memory_order_relaxed))
    {
        // The sketch took it in the meantime.
        return false;
    }
    if (state == RETURNED && _executor != NULL)
    {
        _executor->resolveOffered(_returned.invoked, _returned.outcome, _returned.refusal, _returned.deferred);
    }
    _state.store(SERVICE, std::memory_order_relaxed);
    return true;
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
        _inCall = true;
        returned.outcome = _executor->invokeOffered();
        _inCall = false;
        returned.invoked = true;
        // A result is final: a later completion is stale, and one made during the call is dropped.
        if (returned.outcome != NIVALO_FUNCTION_PENDING)
        {
            _callToken = 0U;
        }
    }
    _returned = returned;
    _state.store(RETURNED, std::memory_order_release);
    return true;
}

bool NivaloHandoff::complete(uint32_t token, NivaloFunctionOutcome outcome, const char *message)
{
    if (token == 0U || token != _callToken || outcome == NIVALO_FUNCTION_PENDING)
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
    // Once: the token is spent.
    _callToken = 0U;
    return true;
}

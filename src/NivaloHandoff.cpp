#include "NivaloHandoff.h"

#include <string.h>

void NivaloHandoff::attach(NivaloExecutor &executor)
{
    _executor = &executor;
    executor.handOffInvocations(&NivaloHandoff::offered, this);
}

void NivaloHandoff::offered(void *context)
{
    // Everything the sketch's step reads was set before this store.
    static_cast<NivaloHandoff *>(context)->_state.store(OFFERED, std::memory_order_release);
}

void NivaloHandoff::service()
{
    if (_executor == NULL)
    {
        return;
    }
    uint8_t state = _state.load(std::memory_order_acquire);
    if (state == RETURNED)
    {
        _executor->resolveOffered(_returned.invoked, _returned.outcome, _returned.refusal, _returned.deferred);
        _state.store(IDLE, std::memory_order_release);
        return;
    }
    if (state != OFFERED)
    {
        return;
    }
    NivaloResult refusal;
    bool deferred = false;
    if (_executor->checkOffered(&refusal, &deferred))
    {
        // Still permitted: it stays takeable.
        return;
    }
    if (!_state.compare_exchange_strong(state, (uint8_t)WITHDRAWING, std::memory_order_acquire,
                                        std::memory_order_relaxed))
    {
        // The sketch took it first; its own reading decides, and it returns the result.
        return;
    }
    _executor->resolveOffered(false, NIVALO_FUNCTION_FAILED, refusal, deferred);
    _state.store(IDLE, std::memory_order_release);
}

void NivaloHandoff::armBudget(uint32_t token)
{
    if (_timer == NULL)
    {
        return;
    }
    // The time first: a callback that sees this token sees this time (or a later invocation's).
    _budgetSinceMs.store(_timer->nowMs(), std::memory_order_relaxed);
    _budgetToken.store(token, std::memory_order_release);
    _timer->start(HandlerBudgetMs);
}

void NivaloHandoff::disarmBudget(uint32_t token)
{
    uint32_t expected = token;
    // Lost only to a callback that has already claimed it: the board is restarting.
    if (_timer != NULL && _budgetToken.compare_exchange_strong(expected, 0U, std::memory_order_acq_rel))
    {
        _timer->stop();
    }
}

bool NivaloHandoff::handlerOverdue()
{
    if (_timer == NULL)
    {
        return false;
    }
    uint32_t token = _budgetToken.load(std::memory_order_acquire);
    if (token == 0U)
    {
        return false;
    }
    // A callback of an earlier start that ran late sees a later invocation's time, not yet due.
    const uint32_t sinceMs = _budgetSinceMs.load(std::memory_order_relaxed);
    if (static_cast<uint32_t>(_timer->nowMs() - sinceMs) < HandlerBudgetMs)
    {
        return false;
    }
    return _budgetToken.compare_exchange_strong(token, 0U, std::memory_order_acq_rel);
}

bool NivaloHandoff::takeCompletion(NivaloHandoffCompletion *completion)
{
    // An accepted completion is never dropped for arriving early: it stays queued until the
    // offered invocation is resolved, and then applies, or is dropped as the handler's result had
    // already ended the invocation.
    return completion != NULL && _executor != NULL && _executor->offeredToken() == 0U &&
           _completions.take(*completion);
}

bool NivaloHandoff::readyForIdentityChange()
{
    if (_executor == NULL)
    {
        return true;
    }
    // Records a returned invocation (or withdraws an offer whose deadline has passed).
    service();
    uint8_t state = OFFERED;
    if (_state.compare_exchange_strong(state, (uint8_t)WITHDRAWING, std::memory_order_acquire,
                                       std::memory_order_relaxed))
    {
        _executor->resolveOffered(false, NIVALO_FUNCTION_FAILED, nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED),
                                  false);
        _state.store(IDLE, std::memory_order_release);
    }
    // Lost to a take: the handler runs, and a later call finds it returned.
    return _state.load(std::memory_order_acquire) == IDLE;
}

bool NivaloHandoff::handOffPhase(NivaloOtaPhase phase, NivaloHandoffWait &wait)
{
    _phasesNumbered++;
    if (_phasesNumbered == 0U)
    {
        _phasesNumbered = 1U;
    }
    const Phase record = {phase, _phasesNumbered};
    // Room for STARTING and the phase that ends its job was reserved before the claim
    // (roomForOtaJob()); STARTING still goes in only with room for both, so its end always fits.
    const uint32_t needed = phase == NIVALO_OTA_PHASE_STARTING ? 2U : 1U;
    bool posted = _phases.room(needed) && _phases.post(record);
    if (phase == NIVALO_OTA_PHASE_FAILED)
    {
        // Not waited for; it fits, as reserved.
        return posted;
    }
    const uint32_t startedMs = wait.nowMs();
    for (;;)
    {
        if (!posted)
        {
            posted = _phases.room(needed) && _phases.post(record);
        }
        if (posted && static_cast<int32_t>(_phaseDone.load(std::memory_order_acquire) - record.number) >= 0)
        {
            return true;
        }
        if (phase == NIVALO_OTA_PHASE_STARTING && !wait.permitted())
        {
            return false;
        }
        if (phase == NIVALO_OTA_PHASE_RESTARTING &&
            static_cast<uint32_t>(wait.nowMs() - startedMs) >= RestartingWaitMs)
        {
            return false;
        }
        wait.service(phase);
    }
}

bool NivaloHandoff::takeReentryNotice()
{
    if (_reentryReported || !_reentered.load(std::memory_order_relaxed))
    {
        return false;
    }
    _reentryReported = true;
    return true;
}

bool NivaloHandoff::runGuarded(void (*run)(void *context), void *context)
{
    if (_inCallback)
    {
        _reentered.store(true, std::memory_order_relaxed);
        return false;
    }
    _inCallback = true;
    run(context);
    _inCallback = false;
    return true;
}

bool NivaloHandoff::runPhase(void (*callback)(NivaloOtaPhase phase))
{
    if (_inCallback)
    {
        _reentered.store(true, std::memory_order_relaxed);
        return false;
    }
    Phase record;
    if (!_phases.take(record))
    {
        return false;
    }
    // Bounded like a handler; its own token, so it never matches an invocation's.
    const uint32_t budgetToken = 0x80000000U | (record.number & 0x7FFFFFFFU);
    armBudget(budgetToken);
    if (callback != NULL)
    {
        _inCallback = true;
        callback(record.phase);
        _inCallback = false;
    }
    disarmBudget(budgetToken);
    _phaseDone.store(record.number, std::memory_order_release);
    return true;
}

bool NivaloHandoff::completionApplies(const NivaloHandoffCompletion &completion) const
{
    return _executor != NULL && completion.token != 0U && completion.token == _executor->activeToken() &&
           _executor->offeredToken() == 0U;
}

bool NivaloHandoff::runOffered()
{
    if (_inCallback)
    {
        _reentered.store(true, std::memory_order_relaxed);
        return false;
    }
    uint8_t expected = OFFERED;
    if (_executor == NULL ||
        !_state.compare_exchange_strong(expected, (uint8_t)TAKEN, std::memory_order_acquire, std::memory_order_relaxed))
    {
        return false;
    }
    // Taken (acquire), every phase posted before this offer is visible. One that waits runs first,
    // on a later pass: the offer is put back untouched. While it is TAKEN, the service cannot
    // withdraw it, and nothing has started yet.
    if (!_phases.empty())
    {
        _state.store(OFFERED, std::memory_order_release);
        return false;
    }
    Returned returned;
    const uint32_t token = _executor->offeredToken();
    armBudget(token);
    if (_executor->checkOffered(&returned.refusal, &returned.deferred))
    {
        _callToken = token;
        _completionAdmitted = false;
        _inCall = true;
        _inCallback = true;
        returned.outcome = _executor->invokeOffered();
        _inCallback = false;
        _inCall = false;
        returned.invoked = true;
        // A result is final: a later completion is refused, and one made during the call is dropped.
        if (returned.outcome != NIVALO_FUNCTION_PENDING)
        {
            _completionAdmitted = true;
        }
    }
    // As soon as the handler returns, whatever it returned, or the check refused.
    disarmBudget(token);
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

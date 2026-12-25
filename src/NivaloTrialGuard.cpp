#include "NivaloTrialGuard.h"

#include "NivaloJournal.h"

void NivaloTrialGuard::begin(bool hasCheck)
{
    *this = NivaloTrialGuard();
    _active = true;
    _hasCheck = hasCheck;
}

void NivaloTrialGuard::connected(int64_t nowMs)
{
    _connected = true;
    _connection++;
    _openedAtMs = nowMs;
    _welcomedNow = false;
    _answer = NIVALO_TRIAL_NOT_YET;
    _loopSeen = false;
}

void NivaloTrialGuard::welcomed()
{
    if (!_connected)
    {
        return;
    }
    _welcomedNow = true;
    _welcomedEver = true;
}

void NivaloTrialGuard::loopSeen(int64_t atMs)
{
    if (!_connected || atMs < _openedAtMs)
    {
        return;
    }
    if (!_loopSeen)
    {
        _loopSeen = true;
        _firstLoopMs = atMs;
        _lastLoopMs = atMs;
    }
    else if (atMs > _lastLoopMs)
    {
        _lastLoopMs = atMs;
    }
}

uint32_t NivaloTrialGuard::question() const
{
    return _active && _hasCheck && _connected && _answer != NIVALO_TRIAL_GOOD ? _connection : 0U;
}

void NivaloTrialGuard::answer(uint32_t question, NivaloTrialAnswer answer)
{
    if (!_active || !_connected || question == 0U || question != _connection)
    {
        return;
    }
    if (answer == NIVALO_TRIAL_GO_BACK)
    {
        _saidNo = true;
    }
    else if (answer == NIVALO_TRIAL_GOOD)
    {
        _answer = NIVALO_TRIAL_GOOD;
    }
}

void NivaloTrialGuard::catalogRefused()
{
    if (_active)
    {
        _catalogRefused = true;
    }
}

NivaloTrialGuard::Decision NivaloTrialGuard::decide(int64_t nowMs) const
{
    if (!_active)
    {
        return WAIT;
    }
    // Before the deadline only.
    if (_saidNo || _catalogRefused || nowMs >= DeadlineMs)
    {
        return GO_BACK;
    }
    const bool sketchSaysYes =
        _hasCheck ? _answer == NIVALO_TRIAL_GOOD : _loopSeen && _lastLoopMs - _firstLoopMs >= LoopSpanMs;
    return _connected && _welcomedNow && sketchSaysYes ? CONFIRM : WAIT;
}

bool NivaloTrialGuard::stillOpen(int64_t nowMs, bool linkUp) const
{
    return _active && !_saidNo && !_catalogRefused && nowMs < DeadlineMs && linkUp && _connected && _welcomedNow;
}

uint8_t NivaloTrialGuard::reason() const
{
    return _saidNo || _catalogRefused || _welcomedEver ? NIVALO_REASON_SELF_CHECK : NIVALO_REASON_NO_SERVER;
}

NivaloTrialGuard::Outcome NivaloTrialGuard::service(NivaloExecutor &executor, int64_t nowMs)
{
    const Decision decision = decide(nowMs);
    if (decision == GO_BACK)
    {
        // Doesn't return on hardware.
        executor.goBack(reason());
        return RUNS;
    }
    if (decision != CONFIRM || nowMs < _retryAtMs)
    {
        return RUNS;
    }
    const bool update = executor.onTrial();
    const NivaloConfirmation confirmation = update ? executor.confirmTrial() : executor.confirmWithoutJob();
    if (confirmation == NIVALO_CONFIRM_NOT_YET)
    {
        _retryAtMs = nowMs + RetryMs;
        return RUNS;
    }
    if (confirmation == NIVALO_CONFIRM_UNCLEAR)
    {
        // The board restarts (on hardware this isn't reached); the watchdog stays armed until it does.
        return RUNS;
    }
    end();
    executor.holdForTrial(false);
    _confirmedUpdate = update && confirmation == NIVALO_CONFIRM_DONE;
    return confirmation == NIVALO_CONFIRM_DONE ? CONFIRMED : MARKED_VALID;
}

bool NivaloImageView::start(NivaloImageRecord record)
{
    _started = record;
    _state = record == NIVALO_RECORD_VALID                                         ? NIVALO_IMAGE_CONFIRMED
             : record == NIVALO_RECORD_PENDING || record == NIVALO_RECORD_UNREADABLE ? NIVALO_IMAGE_UNCONFIRMED
                                                                                     : NIVALO_IMAGE_SETTLED;
    return _state == NIVALO_IMAGE_UNCONFIRMED;
}

NivaloImageRecord nivaloRecordFromEntries(const NivaloOtaEntry entries[2], uint32_t slots, uint32_t runningSlot)
{
    for (size_t i = 0U; slots != 0U && i < 2U; i++)
    {
        if (entries[i].checkGood && (entries[i].seq - 1U) % slots == runningSlot)
        {
            return entries[i].state == NivaloOtaStatePending ? NIVALO_RECORD_PENDING
                   : entries[i].state == NivaloOtaStateValid ? NIVALO_RECORD_VALID
                                                             : NIVALO_RECORD_SETTLED;
        }
    }
    return NIVALO_RECORD_SETTLED;
}

bool NivaloImageView::marked(bool markOk, NivaloImageRecord readBack)
{
    if (!markOk || readBack != NIVALO_RECORD_VALID)
    {
        return false;
    }
    _state = NIVALO_IMAGE_CONFIRMED;
    return true;
}

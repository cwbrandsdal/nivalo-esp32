// Updates on trial (specs/cloud-mqtt-v1.1.md section 11.5, v1.2): the device's side. NivaloTrialGuard decides,
// NivaloExecutor keeps the records, NivaloTrial.cpp touches the chip.
#include "NivaloDevice.h"
#include "NivaloTrial.h"

void NivaloDevice::onTrial(NivaloTrialAnswer (*check)(void *context), void *context)
{
    _trialCheck = check;
    _trialCheckContext = context;
}

void NivaloDevice::trialFromSketchTask(bool hasCheck)
{
    _trialExternal = true;
    _trialExternalCheck = hasCheck;
}

void NivaloDevice::startTrial()
{
    // Once per boot, at the first begin() or turn, after setup() has registered the check. The five minutes run
    // from program start all the same (NivaloTrialGuard::DeadlineMs; nivaloTrialStart() armed the watchdog).
    if (_trialStarted)
    {
        return;
    }
    _trialStarted = true;
    if (nivaloTrialImageState() != NIVALO_IMAGE_UNCONFIRMED)
    {
        return;
    }
    const bool hasCheck = _trialExternal ? _trialExternalCheck : _trialCheck != NULL;
    _trialGuard.begin(hasCheck);
    _log.line(NIVALO_LOG_INFO, hasCheck ? "update: this version is on trial: it is kept once it reaches Nivalo and "
                                          "the sketch's check says yes within 5 minutes of its start; otherwise the "
                                          "board goes back to the previous version"
                                        : "update: this version is on trial: it is kept once it reaches Nivalo and "
                                          "loop() has run for 10 s within 5 minutes of its start; otherwise the "
                                          "board goes back to the previous version");
}

void NivaloDevice::serviceTrial()
{
    startTrial();
    if (!_trialGuard.active())
    {
        return;
    }
    const int64_t nowMs = monotonicUs() / 1000LL;
    if (!_trialExternal)
    {
        // Called from the sketch's loop(): this is its progress, and its check runs here, in the connection the
        // question belongs to.
        _trialGuard.loopSeen(nowMs);
        const uint32_t question = _trialGuard.question();
        if (question != 0U && _trialCheck != NULL)
        {
            const NivaloTrialAnswer answer = _trialCheck(_trialCheckContext);
            if (answer != NIVALO_TRIAL_NOT_YET)
            {
                _trialGuard.answer(question, answer);
            }
        }
    }
    if (!_sessionReady)
    {
        // Not started: nothing can be confirmed, but the deadline goes back all the same.
        if (_trialGuard.decide(nowMs) == NivaloTrialGuard::GO_BACK)
        {
            goBackUnstarted();
        }
        return;
    }
    const NivaloTrialGuard::Outcome outcome = _trialGuard.service(_executor, nowMs);
    if (outcome == NivaloTrialGuard::RUNS)
    {
        return;
    }
    // Kept: the catalog the trial held is stored and published now, as at any start.
    if (_catalogRefreshPending && _connection.connected() && clockValid())
    {
        (void)publishCatalog();
    }
    if (outcome == NivaloTrialGuard::CONFIRMED && _trialGuard.confirmedUpdate())
    {
        // The result is ACKed; the poll follows it (section 11.5 step 5).
        _poller.ask();
    }
    else if (outcome == NivaloTrialGuard::MARKED_VALID)
    {
        _log.line(NIVALO_LOG_WARNING, "update: the new version is kept, but its result couldn't be stored; the next "
                                      "start stores it");
    }
}

void NivaloDevice::goBackUnstarted()
{
    // The device didn't start this boot (no network or no network time, say), so the executor hasn't read the
    // records: the reason goes beside the pending record of a claimed update from here, if both read back. The
    // previous program counts it only when the other slot holds that update's image (section 11.5 step 7).
    NivaloJournal journal;
    NivaloPendingRecord pending;
    if (_store.begin() && _store.loadJournal(&journal) == NIVALO_STORE_OK && journal.hasLast &&
        journal.phase == NIVALO_PHASE_CLAIMED && journal.operationClass == NIVALO_OPERATION_OTA &&
        _store.loadPending(&pending) == NIVALO_STORE_OK && pending.commandSeq == journal.seq)
    {
        (void)_store.writeTrialReason(journal.seq, _trialGuard.reason());
    }
    _platform.goBack();
}

#include "NivaloExecutor.h"

#include <string.h>

#include "NivaloInvocation.h"

namespace
{
// One mapping for the executor and the handler's ACK message (NivaloInvocation).
NivaloResult functionResult(NivaloFunctionOutcome outcome)
{
    return nivaloFunctionResult(outcome);
}

NivaloResult refreshResult(NivaloRefreshOutcome outcome)
{
    switch (outcome)
    {
    case NIVALO_REFRESH_COMPLETE:
        return nivaloResult(NIVALO_ACK_SUCCEEDED);
    case NIVALO_REFRESH_NOT_STARTED:
        return nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_HANDLER_FAILED);
    default:
        return nivaloResult(NIVALO_ACK_INDETERMINATE, NIVALO_CODE_EXECUTION_UNKNOWN);
    }
}
} // namespace

NivaloExecutor::NivaloExecutor(NivaloExecutorPlatform &platform) : _platform(platform) {}

bool NivaloExecutor::persist(const NivaloJournal &journal)
{
    if (!_platform.writeJournal(journal))
    {
        // An unwritable journal cannot guarantee at-most-once: accept nothing until re-claimed.
        _blocked = true;
        return false;
    }
    _journal = journal;
    return true;
}

uint32_t NivaloExecutor::nextToken()
{
    // Unique within a boot; never 0, so a zero-initialised token never matches.
    _lastToken++;
    if (_lastToken == 0U)
    {
        _lastToken = 1U;
    }
    return _lastToken;
}

void NivaloExecutor::begin(const char *deviceId, const NivaloJournal *journal, NivaloOtaDevice *ota,
                           const NivaloImageIdentity &runningImage)
{
    _ota = ota;
    _runningImage = runningImage;
    _trial = false;
    _busy = false;
    _offered = false;
    _token = 0U;
    stopDeadline();
    _reconcile = RECONCILE_NONE;
    _imageVerdict = IMAGE_UNCHECKED;
    readFloor();
    readPending();
    if (journal == NULL || deviceId == NULL || strcmp(journal->deviceId, deviceId) != 0)
    {
        // Whatever pending record exists stays as it is.
        _journal = NivaloJournal();
        _blocked = true;
        return;
    }
    _journal = *journal;
    _blocked = false;
    reconcile();
}

void NivaloExecutor::readPending()
{
    NivaloPendingRecord pending;
    _pendingRead = _platform.readPending(&pending);
    _hasPending = _pendingRead != NIVALO_STORE_MISSING;
    if (_pendingRead == NIVALO_STORE_OK)
    {
        _pending = pending;
    }
}

void NivaloExecutor::readFloor()
{
    if (_ota == NULL)
    {
        return;
    }
    uint32_t floor = 0U;
    const NivaloStoreRead read = _platform.readFloor(&floor);
    // Damaged or unreadable: no security version can be judged against it, so OTA stays off and
    // the record is left for recovery.
    _ota->floorReadable = read == NIVALO_STORE_OK || read == NIVALO_STORE_MISSING;
    _ota->committedFloor = read == NIVALO_STORE_OK ? floor : 0U;
}

void NivaloExecutor::retryReconciliation()
{
    // Held: nothing to read again, the trial's deadline decides.
    if (_blocked || _reconcile == RECONCILE_NONE || _reconcile == RECONCILE_HELD)
    {
        return;
    }
    if (_reconcile == RECONCILE_PENDING)
    {
        readPending();
    }
    else if (_reconcile == RECONCILE_FLOOR)
    {
        readFloor();
    }
    // RECONCILE_IMAGE: the slot is hashed again (a failed hash isn't kept).
    reconcile();
}

void NivaloExecutor::waitFor(Reconcile stage)
{
    // The claim and its pending record stay as they are. Busy: the same operation is answered as
    // running, higher sequences are not consumed, nothing new starts.
    _reconcile = stage;
    _busy = true;
}

NivaloExecutor::ImageVerdict NivaloExecutor::matchRunningImage()
{
    if (_imageVerdict == IMAGE_UNCHECKED)
    {
        char slotSha256[65] = {0};
        if (!_platform.hashRunningSlot(_pending.sizeBytes, slotSha256))
        {
            return IMAGE_UNCHECKED;
        }
        _imageVerdict = nivaloImageMatchesPending(_runningImage, slotSha256, _pending) ? IMAGE_MATCHES : IMAGE_DIFFERS;
    }
    return _imageVerdict;
}

bool NivaloExecutor::commitFloor()
{
    if (_ota != NULL && !_ota->floorReadable)
    {
        // Success is never journaled over an unknown floor: once the pending record is gone, a
        // later slot fallback would find the old floor and accept a version below this one.
        waitFor(RECONCILE_FLOOR);
        return false;
    }
    const uint32_t floor =
        _ota != NULL && _ota->committedFloor > _pending.securityVersion ? _ota->committedFloor : _pending.securityVersion;
    // writeFloor() reads the record back: the floor is durable when it returns true.
    if (!_platform.writeFloor(floor))
    {
        _blocked = true;
        return false;
    }
    if (_ota != NULL)
    {
        _ota->committedFloor = floor;
    }
    return true;
}

void NivaloExecutor::reconcile()
{
    _reconcile = RECONCILE_NONE;
    _busy = false;
    if (_journal.hasLast && _journal.phase == NIVALO_PHASE_CLAIMED)
    {
        NivaloResult result = nivaloResult(NIVALO_ACK_INDETERMINATE, NIVALO_CODE_EXECUTION_UNKNOWN);
        if (_journal.operationClass == NIVALO_OPERATION_OTA)
        {
            if (_pendingRead == NIVALO_STORE_UNREADABLE)
            {
                // Possibly the record of the image now running: decide once it can be read.
                waitFor(RECONCILE_PENDING);
                return;
            }
            const bool samePending = _pendingRead == NIVALO_STORE_OK && _pending.commandSeq == _journal.seq;
            const ImageVerdict verdict = samePending ? matchRunningImage() : IMAGE_DIFFERS;
            if (verdict == IMAGE_UNCHECKED)
            {
                // A slot that couldn't be hashed is no answer: it is matched again, whatever the boot loader holds of
                // the image (also one marked valid after its trial, whose result is still to be journaled).
                waitFor(RECONCILE_IMAGE);
                return;
            }
            const NivaloImageState state = _platform.runningImageState();
            if (state == NIVALO_IMAGE_UNCONFIRMED)
            {
                // The boot loader holds the running image unconfirmed (section 11.5 step 3): the claim and its records
                // stay as they are, whatever they say, and only the trial keeps the image.
                if (verdict == IMAGE_MATCHES)
                {
                    // On trial: the floor and the journal wait for the confirmation.
                    _trial = true;
                    _busy = true;
                    return;
                }
                // Any other image isn't the update's as far as the records tell: nothing confirms it, the trial's
                // deadline goes back, and the previous program reports.
                waitFor(RECONCILE_HELD);
                return;
            }
            if (verdict == IMAGE_MATCHES)
            {
                // Floor, then result, then clear: each write is idempotent, so a reset in between
                // repeats this step at the next boot. An image marked valid after its trial was confirmed,
                // also when a reset came between the mark and the journal (section 11.5 step 5).
                if (!commitFloor())
                {
                    return;
                }
                result = state == NIVALO_IMAGE_CONFIRMED ? nivaloConfirmed() : nivaloResult(NIVALO_ACK_SUCCEEDED);
            }
            else if (samePending && _platform.otherSlotRejected(_pending))
            {
                // The previous program reports (section 11.5 step 7): the update's image is in the other slot and
                // the boot loader rejected it. Why, as the new version wrote it for this update, else as this
                // start's reset says.
                uint32_t reasonSeq = 0U;
                uint8_t reason = NIVALO_REASON_NONE;
                if (_platform.readTrialReason(&reasonSeq, &reason) != NIVALO_STORE_OK || reasonSeq != _journal.seq ||
                    (reason != NIVALO_REASON_SELF_CHECK && reason != NIVALO_REASON_NO_SERVER))
                {
                    reason = _platform.lastResetReason();
                }
                // The floor stays.
                result = nivaloWentBack(reason);
            }
        }
        NivaloJournal done = _journal;
        done.phase = NIVALO_PHASE_DONE;
        done.result = result;
        if (!persist(done))
        {
            // Blocked. The pending record stays: it is the evidence the next boot reconciles.
            return;
        }
        // Published by republishResult() after the next birth and with every heartbeat.
    }
    clearStalePending();
}

void NivaloExecutor::clearStalePending()
{
    // No claim is open (or its terminal result is durable), so no pending record is evidence of
    // anything: a stale, damaged or unreadable one is cleared, and the trial's reason with it. A failed
    // clear is retried at the next boot.
    if (_hasPending && _platform.clearPending())
    {
        _hasPending = false;
        _pendingRead = NIVALO_STORE_MISSING;
    }
    if (!_hasPending)
    {
        (void)_platform.clearTrialReason();
    }
}

namespace
{
bool sameClaim(const NivaloJournal &a, const NivaloJournal &b)
{
    return strcmp(a.deviceId, b.deviceId) == 0 && a.highWater == b.highWater && a.hasLast == b.hasLast &&
           a.seq == b.seq && strcmp(a.commandId, b.commandId) == 0 && a.operationClass == b.operationClass &&
           a.phase == b.phase;
}
} // namespace

bool NivaloExecutor::recordsWork(bool claimed)
{
    NivaloJournal journal;
    if (_platform.readJournal(&journal) != NIVALO_STORE_OK || !sameClaim(journal, _journal))
    {
        return false;
    }
    NivaloPendingRecord stored;
    const NivaloStoreRead read = _platform.readPending(&stored);
    if (claimed ? read != NIVALO_STORE_OK || stored.commandSeq != _pending.commandSeq ||
                      strcmp(stored.sha256, _pending.sha256) != 0
                : read == NIVALO_STORE_UNREADABLE)
    {
        return false;
    }
    // A write of bytes a record holds already writes nothing, so the records themselves aren't rewritten.
    return _platform.checkStorage();
}

NivaloConfirmation NivaloExecutor::markValid()
{
    // Read now: the sketch's check and the storage check took time since the guard decided.
    if (!_platform.trialStillOpen())
    {
        return NIVALO_CONFIRM_NOT_YET;
    }
    if (!_platform.markRunningValid())
    {
        // Nothing is known of the mark, so nothing is marked invalid either: the board restarts with the claim and
        // its records as they are, and the boot loader and the next start decide.
        _platform.restart();
        return NIVALO_CONFIRM_UNCLEAR;
    }
    return NIVALO_CONFIRM_DONE;
}

NivaloConfirmation NivaloExecutor::confirmTrial()
{
    if (!_trial || _blocked)
    {
        return NIVALO_CONFIRM_NOT_YET;
    }
    // (c) of section 11.5 step 5: the confirmation's records can be read and written before the image is kept.
    if (!recordsWork(true))
    {
        return NIVALO_CONFIRM_NOT_YET;
    }
    const NivaloConfirmation marked = markValid();
    if (marked != NIVALO_CONFIRM_DONE)
    {
        return marked;
    }
    // From here a reset finishes the rest at the next boot (reconcile(), the image now confirmed). The claim
    // stays busy until its result is durable.
    _trial = false;
    if (!commitFloor())
    {
        return NIVALO_CONFIRM_MARKED_VALID;
    }
    NivaloJournal done = _journal;
    done.phase = NIVALO_PHASE_DONE;
    done.result = nivaloConfirmed();
    if (!persist(done))
    {
        return NIVALO_CONFIRM_MARKED_VALID;
    }
    _busy = false;
    _token = 0U;
    _hasPending = !_platform.clearPending();
    (void)_platform.clearTrialReason();
    ack((NivaloOperationClass)done.operationClass, done.commandId, done.seq, done.result);
    return NIVALO_CONFIRM_DONE;
}

NivaloConfirmation NivaloExecutor::confirmWithoutJob()
{
    // Only with no claim at all: an open claim (also one its image can't be matched to) is never kept without its
    // trial, and a journal that can't be read may hold one.
    if (_trial || _blocked || _busy || (_journal.hasLast && _journal.phase == NIVALO_PHASE_CLAIMED) ||
        !recordsWork(false))
    {
        return NIVALO_CONFIRM_NOT_YET;
    }
    return markValid();
}

void NivaloExecutor::goBack(uint8_t reason)
{
    // Only the trial of a known update writes a reason, with its commandSeq: the previous program reads it beside
    // that update's pending record. Going back doesn't wait for the write.
    if (_trial && reason != NIVALO_REASON_NONE)
    {
        (void)_platform.writeTrialReason(_journal.seq, reason);
    }
    _platform.goBack();
}

void NivaloExecutor::ack(NivaloOperationClass operationClass, const char *id, uint32_t seq,
                         const NivaloResult &result, bool deferred)
{
    NivaloAck message;
    message.operationClass = operationClass;
    memcpy(message.id, id, sizeof(message.id));
    message.id[36] = '\0';
    message.seq = seq;
    message.result = result;
    message.deferred = deferred;
    _platform.publishAck(message);
}

void NivaloExecutor::republishResult()
{
    if (!_blocked && _journal.hasLast && _journal.phase == NIVALO_PHASE_DONE)
    {
        ack((NivaloOperationClass)_journal.operationClass, _journal.commandId, _journal.seq, _journal.result);
    }
}

void NivaloExecutor::onClockSample(int64_t utcUs, int64_t monotonicUs)
{
    // The platform passes it on with the clock lock held.
    _deadline.observe(utcUs, monotonicUs);
}

void NivaloExecutor::stopDeadline()
{
    _platform.lockClock();
    _deadline.stop();
    _platform.unlockClock();
}

void NivaloExecutor::deliver(const NivaloOperation &operation)
{
    if (_blocked || operation.seq == 0U || !nivaloSeqMatchesId(operation.seq, operation.id))
    {
        return;
    }
    if (operation.seq < _journal.highWater)
    {
        ack(operation.operationClass, operation.id, operation.seq,
            nivaloResult(NIVALO_ACK_INDETERMINATE, NIVALO_CODE_REPLAY_SUPPRESSED));
        return;
    }
    if (operation.seq == _journal.highWater)
    {
        const bool same = _journal.hasLast && strcmp(_journal.commandId, operation.id) == 0 &&
                          _journal.operationClass == (uint8_t)operation.operationClass &&
                          memcmp(_journal.fingerprint, operation.fingerprint, sizeof(operation.fingerprint)) == 0;
        if (!same)
        {
            ack(operation.operationClass, operation.id, operation.seq,
                nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_ID_CONFLICT));
            return;
        }
        ack(operation.operationClass, operation.id, operation.seq,
            _busy ? nivaloResult(NIVALO_ACK_RUNNING) : _journal.result);
        return;
    }
    if (_busy || _trialHold)
    {
        // Not consumed; the server redelivers once this operation (or the image's trial) has ended.
        return;
    }
    if (!_platform.roomForResults() ||
        (operation.operationClass == NIVALO_OPERATION_OTA && !_platform.roomForOtaPhases()))
    {
        // Not consumed either: the server redelivers once earlier results have been sent, or the
        // application has heard earlier updates' phases.
        return;
    }
    execute(operation);
}

NivaloAckCode NivaloExecutor::validate(const NivaloOperation &operation)
{
    if (!operation.valid)
    {
        return NIVALO_CODE_INVALID_COMMAND;
    }
    if (operation.operationClass == NIVALO_OPERATION_OTA)
    {
        // The result is kept only to be reported (lastOtaPrecheck()); the decision is the same.
        _otaPrecheck = NIVALO_OTA_PRECHECK_OK;
        if (_ota == NULL)
        {
            return NIVALO_CODE_OTA_REJECTED;
        }
        _otaPrecheck = nivaloOtaPrecheck(*_ota, operation);
        // Asked again for every update, before its download (section 11.5).
        if (_otaPrecheck == NIVALO_OTA_PRECHECK_OK && !_platform.bootRecordNamesRunning())
        {
            _otaPrecheck = NIVALO_OTA_PRECHECK_BOOT_RECORD;
        }
        return _otaPrecheck == NIVALO_OTA_PRECHECK_OK ? NIVALO_CODE_NONE : NIVALO_CODE_OTA_REJECTED;
    }
    if (strcmp(operation.command, "requestDefinitions") == 0)
    {
        return NIVALO_CODE_NONE;
    }
    if (!_platform.hasFunction(operation.command))
    {
        return NIVALO_CODE_NOT_ALLOWED;
    }
    return _platform.prepareFunction(operation) ? NIVALO_CODE_NONE : NIVALO_CODE_INVALID_COMMAND;
}

void NivaloExecutor::execute(const NivaloOperation &operation)
{
    const bool generic = operation.operationClass == NIVALO_OPERATION_COMMAND &&
                         strcmp(operation.command, "requestDefinitions") != 0;
    // expiresAt becomes a monotonic deadline from the clock's anchor at the claim reading, in the
    // same step, so every SNTP sample after that reading can only shorten it. It is stopped again
    // below unless the operation is claimed.
    _platform.lockClock();
    const NivaloClockReading claimReading = _platform.readClock();
    if (claimReading.valid)
    {
        _deadline.start(operation.expiresAtMs, claimReading);
    }
    else
    {
        _deadline.stop();
    }
    _platform.unlockClock();
    NivaloAckCode failure = validate(operation);
    bool deferred = false;
    if (failure == NIVALO_CODE_NONE)
    {
        if (!claimReading.valid)
        {
            failure = NIVALO_CODE_CLOCK_UNSYNCED;
            deferred = true;
        }
        else if (operation.issuedAtMs > claimReading.utcMs + NivaloV11::IssuedAheadMs)
        {
            failure = NIVALO_CODE_CLOCK_UNSYNCED;
        }
        else if (claimReading.utcMs >= operation.expiresAtMs)
        {
            failure = NIVALO_CODE_EXPIRED;
        }
    }

    NivaloJournal record = _journal;
    record.highWater = operation.seq;
    record.hasLast = true;
    record.seq = operation.seq;
    memcpy(record.commandId, operation.id, sizeof(record.commandId));
    record.operationClass = (uint8_t)operation.operationClass;
    memcpy(record.fingerprint, operation.fingerprint, sizeof(record.fingerprint));
    record.result = NivaloResult();

    if (failure != NIVALO_CODE_NONE)
    {
        stopDeadline();
        if (generic)
        {
            _platform.releasePrepared();
        }
        // A rejection before the effect consumes the sequence.
        record.phase = NIVALO_PHASE_DONE;
        record.result = nivaloResult(NIVALO_ACK_FAILED, failure);
        if (persist(record))
        {
            ack(operation.operationClass, operation.id, operation.seq, record.result, deferred);
        }
        return;
    }

    record.phase = NIVALO_PHASE_CLAIMED;
    if (!persist(record))
    {
        stopDeadline();
        if (generic)
        {
            _platform.releasePrepared();
        }
        return;
    }
    _busy = true;
    _token = nextToken();
    _manifest = operation.manifest;
    ack(operation.operationClass, operation.id, operation.seq, nivaloResult(NIVALO_ACK_ACCEPTED));

    if (operation.operationClass == NIVALO_OPERATION_OTA)
    {
        if (!_platform.otaPhase(NIVALO_OTA_PHASE_STARTING))
        {
            // The application was not told in time, so its outputs may not be safe: nothing is
            // downloaded, and the job ends as an aborted download does (from a fresh reading).
            afterDownload(NIVALO_DOWNLOAD_ABORTED);
            return;
        }
        const NivaloDownloadOutcome outcome = _platform.downloadImage(operation, _token);
        if (outcome != NIVALO_DOWNLOAD_PENDING)
        {
            afterDownload(outcome);
        }
        return;
    }

    NivaloResult rejected;
    bool rejectedDeferred = false;
    if (!generic)
    {
        // requestDefinitions: the refresh is the effect.
        if (!recheck(&rejected, &rejectedDeferred))
        {
            (void)finish(rejected, rejectedDeferred);
            return;
        }
        (void)finish(refreshResult(_platform.refreshCatalog()));
        return;
    }
    // The handler and its arguments were prepared before the claim. Arming (the completion
    // mailbox for this token, the handler and its argument view) also precedes the fresh reading
    // below, so the handler call is the next step after it.
    if (!_platform.armPrepared(_token))
    {
        // The claim is durable already; nothing ran, so this is a known zero-effect failure.
        _platform.releasePrepared();
        (void)finish(functionResult(NIVALO_FUNCTION_FAILED));
        return;
    }
    if (_offeredCallback != NULL)
    {
        // The final reading and the handler call run together on the handler's task
        // (checkOffered(), invokeOffered()); resolveOffered() then takes the steps that follow
        // them below.
        _offered = true;
        _offeredCallback(_offeredContext);
        return;
    }
    if (!recheck(&rejected, &rejectedDeferred))
    {
        _platform.disarmPrepared();
        _platform.releasePrepared();
        (void)finish(rejected, rejectedDeferred);
        return;
    }
    const NivaloFunctionOutcome outcome = _platform.invokePrepared();
    _platform.releasePrepared();
    if (outcome != NIVALO_FUNCTION_PENDING)
    {
        (void)finish(functionResult(outcome));
    }
}

bool NivaloExecutor::recheck(NivaloResult *result, bool *deferred)
{
    // A fresh reading immediately before the effect; one taken earlier never counts. Folding what is
    // queued, reading the time and deciding are one step: no synchronisation made before the reading
    // is left out of the deadline it is judged against.
    bool clockInvalid = false;
    _platform.lockClock();
    const NivaloClockReading reading = _platform.readClock();
    const bool permitted = _deadline.permits(reading, &clockInvalid);
    _platform.unlockClock();
    if (permitted)
    {
        return true;
    }
    *result = nivaloResult(NIVALO_ACK_FAILED, clockInvalid ? NIVALO_CODE_CLOCK_UNSYNCED : NIVALO_CODE_EXPIRED);
    *deferred = clockInvalid;
    return false;
}

bool NivaloExecutor::deadlinePermits()
{
    if (!_busy)
    {
        return false;
    }
    bool clockInvalid = false;
    bool permitted = false;
    _platform.lockClock();
    if (_deadline.active())
    {
        permitted = _deadline.permits(_platform.readClock(), &clockInvalid);
    }
    _platform.unlockClock();
    return permitted;
}

bool NivaloExecutor::finish(const NivaloResult &result, bool deferred)
{
    NivaloJournal done = _journal;
    done.phase = NIVALO_PHASE_DONE;
    done.result = result;
    if (!persist(done))
    {
        // Still claimed in flash: stay busy (and blocked), so nothing else can start and a reboot
        // reconciles the claim.
        return false;
    }
    _busy = false;
    _token = 0U;
    stopDeadline();
    ack((NivaloOperationClass)done.operationClass, done.commandId, done.seq, done.result, deferred);
    return true;
}

void NivaloExecutor::finishOta(const NivaloResult &result, bool deferred)
{
    // Section 11.4 step 3: the result is durable before the pending record is cleared. When it is
    // not, the pending record stays as the evidence boot reconciliation needs.
    if (finish(result, deferred))
    {
        _hasPending = !_platform.clearPending();
    }
}

void NivaloExecutor::finishUnselected(const NivaloResult &result, bool deferred)
{
    // The verified image is still in the update slot. When otadata selects that slot while another
    // image runs (after a selected image stopped loading, or a factory app with boot_app0's otadata),
    // an ordinary reset would start it, past its deadline and with nothing left to reconcile. So it is
    // discarded before the result is stored, and the result stands only once the slot holds no image.
    // Otherwise the effect is unknown; still no restart, which could start it at once.
    if (_platform.discardImage())
    {
        finishOta(result, deferred);
        return;
    }
    finishOta(nivaloResult(NIVALO_ACK_INDETERMINATE, NIVALO_CODE_EXECUTION_UNKNOWN), deferred);
}

bool NivaloExecutor::completeFunction(uint32_t token, NivaloFunctionOutcome outcome)
{
    if (_blocked || !_busy || _offered || token == 0U || token != _token ||
        _journal.operationClass != NIVALO_OPERATION_COMMAND || outcome == NIVALO_FUNCTION_PENDING)
    {
        return false;
    }
    return finish(functionResult(outcome));
}

bool NivaloExecutor::checkOffered(NivaloResult *refusal, bool *deferred)
{
    // The same check as the inline path's, on whichever task asks.
    return _offered && recheck(refusal, deferred);
}

NivaloFunctionOutcome NivaloExecutor::invokeOffered()
{
    // The handler call is the first thing here: it directly follows checkOffered().
    return _platform.invokePrepared();
}

void NivaloExecutor::resolveOffered(bool invoked, NivaloFunctionOutcome outcome, const NivaloResult &refusal,
                                    bool deferred)
{
    if (!_offered)
    {
        return;
    }
    _offered = false;
    // The same steps as the inline path in execute(), after the reading and the handler call.
    if (!invoked)
    {
        _platform.disarmPrepared();
        _platform.releasePrepared();
        (void)finish(refusal, deferred);
        return;
    }
    _platform.recordInvocation(outcome);
    _platform.releasePrepared();
    if (outcome != NIVALO_FUNCTION_PENDING)
    {
        (void)finish(functionResult(outcome));
    }
}

bool NivaloExecutor::completeDownload(uint32_t token, NivaloDownloadOutcome outcome)
{
    if (_blocked || !_busy || token == 0U || token != _token || _journal.operationClass != NIVALO_OPERATION_OTA ||
        outcome == NIVALO_DOWNLOAD_PENDING)
    {
        return false;
    }
    afterDownload(outcome);
    return true;
}

void NivaloExecutor::afterDownload(NivaloDownloadOutcome outcome)
{
    NivaloResult rejected;
    bool rejectedDeferred = false;
    if (outcome == NIVALO_DOWNLOAD_ABORTED)
    {
        // The transfer stopped because the image could no longer be activated; record why from a
        // fresh reading.
        if (recheck(&rejected, &rejectedDeferred))
        {
            rejected = nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_OTA_REJECTED);
            rejectedDeferred = false;
        }
        (void)finish(rejected, rejectedDeferred);
        _platform.otaPhase(NIVALO_OTA_PHASE_FAILED);
        return;
    }
    if (outcome == NIVALO_DOWNLOAD_UNCERTAIN)
    {
        // The update slot may hold an image a bootloader fallback could start, so this isn't a
        // zero-effect refusal. No restart: that could start it before the pending record and the
        // activation reading exist. The running image stays.
        (void)finish(nivaloResult(NIVALO_ACK_INDETERMINATE, NIVALO_CODE_EXECUTION_UNKNOWN));
        _platform.otaPhase(NIVALO_OTA_PHASE_FAILED);
        return;
    }
    if (outcome != NIVALO_DOWNLOAD_VERIFIED)
    {
        (void)finish(nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_OTA_REJECTED));
        _platform.otaPhase(NIVALO_OTA_PHASE_FAILED);
        return;
    }
    NivaloPendingRecord pending;
    pending.commandSeq = _journal.seq;
    memcpy(pending.productId, _manifest.productId, sizeof(pending.productId));
    pending.securityVersion = _manifest.securityVersion;
    pending.sizeBytes = _manifest.sizeBytes;
    memcpy(pending.sha256, _manifest.sha256, sizeof(pending.sha256));
    // From here the verified image is in the update slot; every path that does not select it ends
    // through finishUnselected().
    if (!_platform.writePending(pending))
    {
        // Possibly partly written: cleared only once the failure is durable.
        finishUnselected(nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_STORAGE_ERROR));
        _platform.otaPhase(NIVALO_OTA_PHASE_FAILED);
        return;
    }
    _pending = pending;
    _hasPending = true;

    // The reading that gates activation is taken after the pending record is durable.
    if (!recheck(&rejected, &rejectedDeferred))
    {
        finishUnselected(rejected, rejectedDeferred);
        _platform.otaPhase(NIVALO_OTA_PHASE_FAILED);
        return;
    }
    // Exactly one activation call per operation.
    const NivaloActivationOutcome activation = _platform.activateImage();
    if (activation == NIVALO_ACTIVATION_REJECTED)
    {
        finishUnselected(nivaloResult(NIVALO_ACK_FAILED, NIVALO_CODE_OTA_REJECTED));
        _platform.otaPhase(NIVALO_OTA_PHASE_FAILED);
        return;
    }
    // Selected, or possibly selected: keep the claim and the pending record; boot reconciliation
    // decides what is running.
    _platform.otaPhase(NIVALO_OTA_PHASE_RESTARTING);
    _platform.restart();
}

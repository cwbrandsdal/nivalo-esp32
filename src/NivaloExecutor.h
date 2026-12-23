#ifndef NIVALO_EXECUTOR_H
#define NIVALO_EXECUTOR_H

// The device's single executor (specs/cloud-mqtt-v1.1.md sections 9, 10.4 and 11.4). Every
// journal transition (claim, rejection before the effect, terminal result, boot reconciliation)
// happens here, on one task. The table check and the transition it leads to are one call, so
// two deliveries of one sequence never both execute.

#include <stddef.h>
#include <stdint.h>

#include "NivaloClock.h"
#include "NivaloDownlink.h"
#include "NivaloJournal.h"
#include "NivaloOtaPolicy.h"

struct NivaloAck
{
    NivaloOperationClass operationClass = NIVALO_OPERATION_COMMAND;
    char id[37] = {0};
    uint32_t seq = 0U;
    NivaloResult result;
    // The clock was invalid when the result was reached: publish once it is valid again.
    bool deferred = false;
};

enum NivaloFunctionOutcome
{
    NIVALO_FUNCTION_SUCCEEDED = 0,
    // The handler knows the effect did not happen.
    NIVALO_FUNCTION_FAILED = 1,
    // The effect may have happened (timeout, error after an output may have changed).
    NIVALO_FUNCTION_UNKNOWN = 2,
    // Still running; the application reports the outcome later with the invocation's token.
    NIVALO_FUNCTION_PENDING = 3
};

enum NivaloDownloadOutcome
{
    // Exactly sizeBytes bytes with the signed SHA-256 and the manifest's embedded identity, and
    // the image passed validation.
    NIVALO_DOWNLOAD_VERIFIED = 0,
    // Definitely refused: the job left no candidate image in the update slot that the bootloader could
    // start (a refusal before the download leaves the slot, and any older image in it, as it was).
    NIVALO_DOWNLOAD_REJECTED = 1,
    NIVALO_DOWNLOAD_PENDING = 2,
    // Stopped because NivaloExecutor::deadlinePermits() failed: the image could no longer be
    // activated. The executor records expired or clock_unsynced from a fresh reading.
    NIVALO_DOWNLOAD_ABORTED = 3,
    // Failed in a way that may have left the candidate in the update slot where a bootloader fallback
    // could start it (its header was written, then it couldn't be validated or cleared). The job ends
    // indeterminate/execution_unknown without a restart; the running image stays.
    NIVALO_DOWNLOAD_UNCERTAIN = 4
};

enum NivaloActivationOutcome
{
    NIVALO_ACTIVATION_SELECTED = 0,
    // The image was definitely not selected; the running image stays.
    NIVALO_ACTIVATION_REJECTED = 1,
    // The call failed in a way that may have selected the image.
    NIVALO_ACTIVATION_UNCERTAIN = 2
};

// Where an OTA job stands, for an application that must hold its outputs safe during an update
// (NivaloDevice::onOta). Reported only; nothing the receiver does changes an OTA decision.
enum NivaloOtaPhase
{
    // The job passed every precheck and was claimed; the download starts next.
    NIVALO_OTA_PHASE_STARTING = 0,
    // The job ended without a restart (download refused, aborted or indeterminate, image rejected,
    // activation refused, storage error); the running image stays.
    NIVALO_OTA_PHASE_FAILED = 1,
    // The new image is (or may be) selected; the restart follows.
    NIVALO_OTA_PHASE_RESTARTING = 2
};

// NivaloDevice::onOta(): OTA progress, for an application that must hold its outputs safe.
typedef void (*NivaloOtaHook)(void *context, NivaloOtaPhase phase);

enum NivaloRefreshOutcome
{
    // Every packet of the catalog was published.
    NIVALO_REFRESH_COMPLETE = 0,
    // Nothing was published (catalog unreadable or not storable, or the first packet failed).
    NIVALO_REFRESH_NOT_STARTED = 1,
    // Some packets were published, not all.
    NIVALO_REFRESH_PARTIAL = 2
};

// The running image as the boot loader holds it at this start (v1.2, section 11.5; NivaloImageView).
enum NivaloImageState
{
    // Neither on trial nor confirmed by one: marked valid by an SDK without trial, never selected by an update,
    // or on a boot loader that doesn't go back.
    NIVALO_IMAGE_SETTLED = 0,
    // Selected by an update and not marked valid yet: the boot loader goes back to the previous program if
    // it restarts so. Also when the boot loader's record couldn't be read at the start.
    NIVALO_IMAGE_UNCONFIRMED,
    // Marked valid after its trial.
    NIVALO_IMAGE_CONFIRMED
};

// How far a trial's confirmation got (NivaloExecutor::confirmTrial()).
enum NivaloConfirmation
{
    // A step before marking the image valid failed: nothing changed, try again.
    NIVALO_CONFIRM_NOT_YET = 0,
    // Marked valid, the floor committed, succeeded with confirmed journaled and ACKed, the pending record gone.
    NIVALO_CONFIRM_DONE,
    // Marked valid, then a write failed: the claim stays, and the next boot finishes it (11.4 step 4).
    NIVALO_CONFIRM_MARKED_VALID,
    // Marking valid failed or couldn't be read back, so nothing is known of it: the board restarts with the claim
    // and its records as they are, and the boot loader and the next start decide (an image marked valid is
    // confirmed then, one still unconfirmed goes back). Returned only where restart() returns (host tests).
    NIVALO_CONFIRM_UNCLEAR
};

class NivaloExecutor;

class NivaloExecutorPlatform
{
public:
    virtual ~NivaloExecutorPlatform() {}
    // Durable writes, read back before they are relied on. false means not durable.
    virtual bool writeJournal(const NivaloJournal &journal) = 0;
    virtual bool writePending(const NivaloPendingRecord &pending) = 0;
    virtual bool clearPending() = 0;
    virtual bool writeFloor(uint32_t floor) = 0;
    // Reads, with the store's distinction between a missing record, a damaged one and a read
    // that failed. readFloor() is the committed floor of the running product.
    virtual NivaloStoreRead readPending(NivaloPendingRecord *pending) = 0;
    virtual NivaloStoreRead readFloor(uint32_t *floor) = 0;
    // The clock lock: one critical section for the clock's trust state, its queue of
    // synchronisations not folded yet, and the executor's deadline, whichever task takes it
    // (NivaloSystemClock.h). The executor holds it only around readClock() and arithmetic on the
    // deadline. A single-task platform may leave both empty.
    virtual void lockClock() {}
    virtual void unlockClock() {}
    // With the clock lock held: a fresh reading. Every SNTP sample stamped before it has reached the
    // executor (NivaloExecutor::onClockSample(), under the same lock, as it arrived) and been judged
    // by the trust rules. Not valid while the clock is untrusted.
    virtual NivaloClockReading readClock() = 0;
    virtual void publishAck(const NivaloAck &ack) = 0;
    // Room to keep every ACK one more operation produces (accepted, then its result) until it is
    // sent. False: the operation is not consumed and waits at the broker, so no queued result is
    // ever pushed out by a newer one.
    virtual bool roomForResults() { return true; }
    // Room to hand an OTA job's phases to the application (otaPhase()): STARTING and the phase that
    // ends the job. False: the job is not consumed and waits at the broker, so no phase it reports
    // is ever lost.
    virtual bool roomForOtaPhases() { return true; }
    // Generic commands. prepareFunction() runs before the claim: it parses the operation's
    // original argument bytes once into the object the handler will receive (refusing values
    // that object cannot represent) and runs the handler's own argument check. armPrepared()
    // runs after the claim and before the final clock reading: it accepts completions for token
    // from then on (also from a task the handler starts) and resolves the handler and the
    // argument view, so invokePrepared() is the handler call and nothing else. disarmPrepared()
    // withdraws the token when the final reading rejects the operation. releasePrepared() frees
    // the object; it is called after every prepareFunction().
    virtual bool hasFunction(const char *name) = 0;
    virtual bool prepareFunction(const NivaloOperation &operation) = 0;
    virtual bool armPrepared(uint32_t token) = 0;
    virtual NivaloFunctionOutcome invokePrepared() = 0;
    virtual void disarmPrepared() = 0;
    virtual void releasePrepared() = 0;
    virtual NivaloRefreshOutcome refreshCatalog() = 0;
    // OTA. A download may call NivaloExecutor::deadlinePermits() while it runs.
    virtual NivaloDownloadOutcome downloadImage(const NivaloOperation &operation, uint32_t token) = 0;
    virtual NivaloActivationOutcome activateImage() = 0;
    // A verified download the job ends without selecting (the pending write failed, the activation
    // reading refused it, or activateImage() rejected it) is removed from the update slot before the
    // result is stored: a bootloader fallback could otherwise start it later, past its deadline and
    // with no pending record. True when the slot then holds no image the bootloader could start; false
    // ends the job indeterminate/execution_unknown, still without a restart. Never the running slot.
    // The default confirms nothing, so a platform that verifies images must implement it to report a
    // definite failure on those paths.
    virtual bool discardImage() { return false; }
    // SHA-256 (lowercase hex) of the first sizeBytes bytes of the running image's slot. False only when the slot
    // couldn't be read: the executor hashes it again. An image the slot can't hold is an answer: true, with an empty
    // digest, which matches no image.
    virtual bool hashRunningSlot(uint32_t sizeBytes, char sha256Hex[65]) = 0;
    // Restarts the device; does not return on hardware.
    virtual void restart() = 0;
    // OTA progress (NivaloOtaPhase), on the executor's task, in order. For STARTING, true once the
    // application has been told (its outputs latched safe); false when it could not be told while
    // the job could still be activated, and then nothing is downloaded. The other phases' results
    // are not used.
    virtual bool otaPhase(NivaloOtaPhase phase)
    {
        (void)phase;
        return true;
    }

    // --- Updates on trial (v1.2, section 11.5) ---------------------------------------------------------
    // As this start found the running image (NivaloImageView): read once, before storage and the network.
    virtual NivaloImageState runningImageState() { return NIVALO_IMAGE_SETTLED; }
    // Marks the running image valid, so the boot loader keeps it; true once the boot loader's record reads back
    // valid. False: nothing is known of the mark, and the executor restarts (NIVALO_CONFIRM_UNCLEAR).
    virtual bool markRunningValid() { return false; }
    // Marks the running image invalid and restarts into the previous program. Doesn't return on hardware.
    virtual void goBack() {}
    // Read immediately before the image is marked valid, after the sketch's check and the storage check: the
    // trial's deadline hasn't passed and the connection that confirms it is still up.
    virtual bool trialStillOpen() { return true; }
    // Before the image is kept: a record as large as the journal, under a key of its own that no version reads,
    // takes a write of other bytes than it held, reads back and is removed (NivaloDeviceStore::checkWrite()).
    virtual bool checkStorage() { return false; }
    // The journal as stored, read before the image is kept.
    virtual NivaloStoreRead readJournal(NivaloJournal *journal)
    {
        (void)journal;
        return NIVALO_STORE_UNREADABLE;
    }
    // The boot loader's selected record names the running slot. When it doesn't (the board started from the
    // other slot by the boot loader's fallback, say), a failed update couldn't go back: every update is refused
    // before its download (NIVALO_OTA_PRECHECK_BOOT_RECORD).
    virtual bool bootRecordNamesRunning() { return true; }
    // The other application slot holds pending's image (its first sizeBytes bytes hash to its SHA-256) and the
    // boot loader marked that slot rejected.
    virtual bool otherSlotRejected(const NivaloPendingRecord &pending)
    {
        (void)pending;
        return false;
    }
    // The reason a new version writes beside the pending record before it goes back (NivaloWentBackReason), with
    // the commandSeq of the update it counts for.
    virtual NivaloStoreRead readTrialReason(uint32_t *commandSeq, uint8_t *reason)
    {
        *commandSeq = 0U;
        *reason = 0U;
        return NIVALO_STORE_MISSING;
    }
    virtual bool writeTrialReason(uint32_t commandSeq, uint8_t reason)
    {
        (void)commandSeq;
        (void)reason;
        return false;
    }
    virtual bool clearTrialReason() { return true; }
    // What this start's reset says of a version that went back without a written reason: NIVALO_REASON_WATCHDOG,
    // NIVALO_REASON_RESET (a crash, a brownout or a power cut) or NIVALO_REASON_UNKNOWN.
    virtual uint8_t lastResetReason() { return NIVALO_REASON_UNKNOWN; }

    // Handoff only (NivaloExecutor::handOffInvocations()): the outcome the handler returned (and
    // the message invokePrepared() kept with it) becomes the invocation's, on the executor's task,
    // before the result is journaled.
    virtual void recordInvocation(NivaloFunctionOutcome outcome) { (void)outcome; }
};

class NivaloExecutor
{
public:
    explicit NivaloExecutor(NivaloExecutorPlatform &platform);

    // Boot: adopt the stored journal for deviceId and reconcile a claimed record (section 11.4
    // step 4) before any connection. journal is NULL when it is missing or corrupt; then the
    // executor stays blocked until the device is re-claimed. The pending record and the floor are
    // read through the platform; ota supplies the running image's security version and receives
    // the committed floor (and whether it is readable), which the executor keeps up to date.
    //
    // A claimed OTA whose evidence cannot be read yet (pending record unreadable, or the new
    // image runs but the floor cannot be read) stays claimed with its pending record: reconciling()
    // holds the executor busy until retryReconciliation() can finish it. Success is journaled
    // only after a floor of at least the installed version is durable; a pending record is
    // cleared only once no claim depends on it.
    void begin(const char *deviceId, const NivaloJournal *journal, NivaloOtaDevice *ota,
               const NivaloImageIdentity &runningImage);
    // Reads again what boot reconciliation could not read, and finishes it when it can.
    void retryReconciliation();
    bool reconciling() const { return _reconcile != RECONCILE_NONE; }

    // --- Updates on trial (v1.2, section 11.5) -----------------------------------------------------------
    // The running image is the claimed update's and still unconfirmed: the claim and its pending record stay,
    // the device is busy (a redelivery is answered running, others wait), and births carry trialSeq().
    bool onTrial() const { return _trial; }
    uint32_t trialSeq() const { return _trial ? _journal.seq : 0U; }
    // An unconfirmed image with a claimed update it can't be matched to (the pending record missing, damaged or
    // another update's, or the image not the update's): the claim and its records stay as they are, the device
    // is busy, and nothing keeps the image; its trial's deadline goes back.
    bool heldForTrial() const { return _reconcile == RECONCILE_HELD; }
    // Confirms the trial, in order: the journal and the pending record read back as the claim's, and a record as
    // large as the journal takes a write; the deadline and the connection are read again; the running image is
    // marked valid; the floor is committed; the journal holds succeeded with confirmed; the pending record is
    // cleared; the result is ACKed.
    NivaloConfirmation confirmTrial();
    // An unconfirmed image with no claim at all (installed some other way): once the journal and the pending
    // record (if there is one) read back and a record takes a write, it is marked valid. Never while a claim is
    // open, nor with a journal that can't be read.
    NivaloConfirmation confirmWithoutJob();
    // While an unconfirmed image's trial runs without a known update, nothing new starts (section 11.5 step 4):
    // a redelivery is still answered from the journal.
    void holdForTrial(bool hold) { _trialHold = hold; }
    // The trial failed: the reason is written beside the pending record if it can be, then the boot loader is
    // asked to go back. Doesn't return on hardware.
    void goBack(uint8_t reason);

    // One identified downlink.
    void deliver(const NivaloOperation &operation);
    // The invocation identified by token, whose handler returned NIVALO_FUNCTION_PENDING,
    // finished. Called on the executor's task only. False (and nothing changes) for a stale,
    // unknown or zero token, for an invocation whose handler has not run (offered), for
    // NIVALO_FUNCTION_PENDING, or when the terminal result could not be made durable; busy() ends
    // only once it is.
    bool completeFunction(uint32_t token, NivaloFunctionOutcome outcome);

    // --- Handlers on another task (NivaloHandoff.h, the starter API's sketch handoff) ---------------
    // On (offered set): a claimed generic invocation is armed as before, then offered instead of run,
    // and offered(context) is called. From then on until resolveOffered(), the claim, the prepared
    // arguments and the armed handler stay as they are; the executor's own task goes on with
    // everything else and starts nothing new (busy()). The deadline is shared under the clock lock:
    // either task's reading folds what is queued, and a fold only ever shortens it. The handler's
    // task takes the final fresh reading (checkOffered()) and calls the handler (invokeOffered());
    // resolveOffered() records the outcome here. Off (NULL, the default): the reading and the
    // handler call follow the arming on this task, as before.
    void handOffInvocations(void (*offered)(void *context), void *context)
    {
        _offeredCallback = offered;
        _offeredContext = context;
    }
    // The token of the offered invocation; 0 when none waits.
    uint32_t offeredToken() const { return _offered ? _token : 0U; }
    // The final check, for either task: under the clock lock, folds what is queued (shortening the
    // deadline), reads the time and decides; the lock is released on return. The handler's task
    // takes it immediately before the handler, this one to decide on a withdrawal. False: *refusal
    // is expired or clock_unsynced (*deferred: it waits for a valid clock), and the handler must not
    // run.
    bool checkOffered(NivaloResult *refusal, bool *deferred);
    // The handler's task, straight after checkOffered() passed: the handler call.
    NivaloFunctionOutcome invokeOffered();
    // This task, once the handler's task returned the invocation, or once it was withdrawn before
    // that: the handler ran and returned outcome (PENDING leaves the invocation open for
    // completeFunction()), or it did not run (invoked false: refusal). The arguments are released;
    // a terminal result is journaled and ACKed.
    void resolveOffered(bool invoked, NivaloFunctionOutcome outcome, const NivaloResult &refusal, bool deferred);
    // The download identified by token, which returned NIVALO_DOWNLOAD_PENDING, finished.
    bool completeDownload(uint32_t token, NivaloDownloadOutcome outcome);
    // A fresh clock reading against the active operation's deadline (section 9).
    bool deadlinePermits();
    // An SNTP sample (section 9; UTC in microseconds), trusted or not, as it arrives, with the
    // clock lock held: it can only shorten the deadline.
    void onClockSample(int64_t utcUs, int64_t monotonicUs);
    // After every birth and with every heartbeat: the journaled terminal ACK, from RAM.
    void republishResult();

    bool busy() const { return _busy; }
    // The token of the claimed invocation; 0 when none is active.
    uint32_t activeToken() const { return _busy ? _token : 0U; }
    // No downlink is accepted: missing, corrupt or unwritable journal.
    bool blocked() const { return _blocked; }
    const NivaloJournal &journal() const { return _journal; }
    bool hasPending() const { return _hasPending; }
    const NivaloPendingRecord &pending() const { return _pending; }
    // The precheck of the last OTA operation validated (OK when none ran), kept so a refusal can be
    // reported without verifying its signature again.
    NivaloOtaPrecheck lastOtaPrecheck() const { return _otaPrecheck; }

private:
    enum Reconcile
    {
        RECONCILE_NONE = 0,
        // The pending record of the claimed OTA could not be read.
        RECONCILE_PENDING,
        // The pending image runs; the floor could not be read, so it cannot be raised yet.
        RECONCILE_FLOOR,
        // The running slot couldn't be hashed to match it to the claimed update; hashed again.
        RECONCILE_IMAGE,
        // On trial with a claimed update the image can't be matched to (heldForTrial()): nothing to read again.
        RECONCILE_HELD
    };
    enum ImageVerdict
    {
        IMAGE_UNCHECKED = 0,
        IMAGE_MATCHES,
        IMAGE_DIFFERS
    };

    void readPending();
    void readFloor();
    void reconcile();
    // The running slot against the pending record: IMAGE_UNCHECKED when it couldn't be hashed (not kept).
    ImageVerdict matchRunningImage();
    // (c) of section 11.5 step 5, before an image is kept: the journal reads back as it is, the pending record
    // as the claim's (claimed) or at least readably (not), and a record takes a real write.
    bool recordsWork(bool claimed);
    // Directly before the mark: the trial still open, then the mark; DONE once the image is marked valid.
    NivaloConfirmation markValid();
    // A durable floor of at least the pending version (any higher floor kept); false when it is
    // not durable yet (waiting for a readable floor, or blocked on a failed write).
    bool commitFloor();
    void waitFor(Reconcile stage);
    void clearStalePending();
    void execute(const NivaloOperation &operation);
    NivaloAckCode validate(const NivaloOperation &operation);
    // A fresh reading against the deadline, in one step under the clock lock; on failure *result is
    // the terminal failure and *deferred tells whether it waits for a valid clock.
    bool recheck(NivaloResult *result, bool *deferred);
    void stopDeadline();
    // Journals the terminal result; busy ends and the result is ACKed only once it is durable.
    bool finish(const NivaloResult &result, bool deferred = false);
    // Terminal result, then (only when that is durable) the pending record is cleared.
    void finishOta(const NivaloResult &result, bool deferred = false);
    // A job that ends with its verified image unselected: the image is discarded first (discardImage()),
    // and result stands only when the slot then holds no image; otherwise indeterminate/execution_unknown.
    void finishUnselected(const NivaloResult &result, bool deferred = false);
    void afterDownload(NivaloDownloadOutcome outcome);
    void ack(NivaloOperationClass operationClass, const char *id, uint32_t seq, const NivaloResult &result,
             bool deferred = false);
    bool persist(const NivaloJournal &journal);
    uint32_t nextToken();

    NivaloExecutorPlatform &_platform;
    NivaloOtaDevice *_ota = NULL;
    NivaloJournal _journal;
    NivaloPendingRecord _pending;
    // A pending record may be stored (it read, or its read did not report "not found").
    bool _hasPending = false;
    NivaloStoreRead _pendingRead = NIVALO_STORE_MISSING;
    Reconcile _reconcile = RECONCILE_NONE;
    ImageVerdict _imageVerdict = IMAGE_UNCHECKED;
    NivaloImageIdentity _runningImage;
    bool _trial = false;
    bool _trialHold = false;
    bool _blocked = true;
    bool _busy = false;
    void (*_offeredCallback)(void *context) = NULL;
    void *_offeredContext = NULL;
    // A claimed and armed invocation waits for its handler's task (handOffInvocations()).
    bool _offered = false;
    uint32_t _token = 0U;
    uint32_t _lastToken = 0U;
    // Started at the claim reading and only ever shortened; read and written under the clock lock.
    NivaloDeadline _deadline;
    // The active operation.
    NivaloOtaManifest _manifest;
    NivaloOtaPrecheck _otaPrecheck = NIVALO_OTA_PRECHECK_OK;
};

#endif

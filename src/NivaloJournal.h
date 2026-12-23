#ifndef NIVALO_JOURNAL_H
#define NIVALO_JOURNAL_H

// Durable execution records of specs/cloud-mqtt-v1.1.md sections 10.4 and 11.4, and their
// fixed binary encodings (versioned, CRC-protected) for NVS blobs.

#include <stddef.h>
#include <stdint.h>

#include "NivaloOtaPolicy.h"
#include "NivaloWire.h"

enum NivaloAckStatus
{
    NIVALO_ACK_ACCEPTED = 1,
    NIVALO_ACK_RUNNING = 2,
    NIVALO_ACK_SUCCEEDED = 3,
    NIVALO_ACK_FAILED = 4,
    NIVALO_ACK_INDETERMINATE = 5
};

enum NivaloAckCode
{
    NIVALO_CODE_NONE = 0,
    NIVALO_CODE_EXPIRED,
    NIVALO_CODE_CLOCK_UNSYNCED,
    NIVALO_CODE_INVALID_COMMAND,
    NIVALO_CODE_NOT_ALLOWED,
    NIVALO_CODE_ID_CONFLICT,
    NIVALO_CODE_STORAGE_ERROR,
    NIVALO_CODE_OTA_REJECTED,
    NIVALO_CODE_HANDLER_FAILED,
    NIVALO_CODE_EXECUTION_UNKNOWN,
    NIVALO_CODE_REPLAY_SUPPRESSED,
    // v1.2, an update only (section 11.5): the new version didn't stay; with a reason.
    NIVALO_CODE_WENT_BACK
};

// Why an update went back (section 10.5, v1.2), and the reason the new version writes before it does.
enum NivaloWentBackReason : uint8_t
{
    NIVALO_REASON_NONE = 0,
    NIVALO_REASON_SELF_CHECK = 1,
    NIVALO_REASON_NO_SERVER = 2,
    NIVALO_REASON_RESET = 3,
    NIVALO_REASON_WATCHDOG = 4,
    NIVALO_REASON_UNKNOWN = 5
};

struct NivaloResult
{
    uint8_t status = 0U;
    uint8_t code = NIVALO_CODE_NONE;
    // With went_back only.
    uint8_t reason = NIVALO_REASON_NONE;
    // With an update's succeeded only: confirmed after its trial.
    bool confirmed = false;
};

NivaloResult nivaloResult(NivaloAckStatus status, NivaloAckCode code = NIVALO_CODE_NONE);
NivaloResult nivaloWentBack(uint8_t reason);
NivaloResult nivaloConfirmed();
const char *nivaloAckStatusName(uint8_t status);
const char *nivaloAckCodeName(uint8_t code);
const char *nivaloReasonName(uint8_t reason);

enum NivaloJournalPhase
{
    NIVALO_PHASE_CLAIMED = 1,
    NIVALO_PHASE_DONE = 2
};

// High-water mark and the record of that operation, kept as one blob per device ID.
struct NivaloJournal
{
    char deviceId[37] = {0};
    uint32_t highWater = 0U;
    bool hasLast = false;
    uint32_t seq = 0U;
    char commandId[37] = {0};
    uint8_t operationClass = NIVALO_OPERATION_COMMAND;
    uint8_t fingerprint[32] = {0};
    uint8_t phase = NIVALO_PHASE_DONE;
    NivaloResult result;
};

// A fresh journal for a newly claimed device ID: highWater 0, no record.
NivaloJournal nivaloFreshJournal(const char *deviceId);

// How one durable record read.
enum NivaloStoreRead
{
    NIVALO_STORE_OK = 0,
    // Never written (the storage reported exactly "not found").
    NIVALO_STORE_MISSING,
    // Read, but its contents do not decode (damaged or of another format).
    NIVALO_STORE_CORRUPT,
    // The read itself failed (any storage error other than "not found", or no memory to read
    // into). It may succeed later; the record is never treated as absent or written over.
    NIVALO_STORE_UNREADABLE
};

// The committed OTA floor, bound to the product it was committed for.
struct NivaloFloorRecord
{
    char productId[37] = {0};
    uint32_t floor = 0U;
};

// The one crash the device keeps (specs/cloud-mqtt-v1.1.md sections 3 and 8.2, v1.2): taken from the
// core dump at the next start, kept until a welcome names its id, reported in every birth till then.
// Crashes after it are only counted (missed). It belongs to the device identity it was recorded under
// (section 15): a record of another identity counts as none.
enum NivaloCrashCause : uint8_t
{
    NIVALO_CRASH_UNKNOWN = 0,
    NIVALO_CRASH_PANIC = 1,
    NIVALO_CRASH_WATCHDOG = 2
};
static const size_t NivaloCrashMaxPc = 16U;
struct NivaloCrashRecord
{
    // The device ID of the identity the crash was recorded under.
    char owner[37] = {0};
    // A random UUID chosen when it was recorded.
    char id[37] = {0};
    // The boot that crashed: the boot counter of the last start before the crash was found.
    uint32_t boot = 0U;
    uint8_t cause = NIVALO_CRASH_UNKNOWN;
    // The crashed program's ELF SHA-256, 64 lowercase hex digits; empty when unknown.
    char image[65] = {0};
    // The task that crashed ("loop" for the sketch's loop); empty when unknown.
    char task[17] = {0};
    // Instruction addresses, the faulting one first.
    uint8_t pcCount = 0U;
    uint32_t pc[NivaloCrashMaxPc] = {};
    // Crashes after this one that weren't kept.
    uint32_t missed = 0U;
};
const char *nivaloCrashCauseName(uint8_t cause);
// x.crash.task's pattern: 1-16 bytes of letters, digits and _.-
bool nivaloIsCrashTask(const char *value);

// A journal's blob: format 1 (124 bytes), which every SDK reads, or format 2 (126 bytes: format 1 and the
// result's reason and confirmed flag) for a went_back or confirmed result, which only SDKs with trial write.
static const size_t NivaloJournalBlobBytes = 128U;
static const size_t NivaloPendingBlobBytes = 128U;
static const size_t NivaloFloorBlobBytes = 64U;

size_t nivaloEncodeJournal(const NivaloJournal &journal, uint8_t *output, size_t capacity);
bool nivaloDecodeJournal(const uint8_t *data, size_t length, NivaloJournal *journal);
size_t nivaloEncodePending(const NivaloPendingRecord &pending, uint8_t *output, size_t capacity);
bool nivaloDecodePending(const uint8_t *data, size_t length, NivaloPendingRecord *pending);
size_t nivaloEncodeFloor(const NivaloFloorRecord &floor, uint8_t *output, size_t capacity);
bool nivaloDecodeFloor(const uint8_t *data, size_t length, NivaloFloorRecord *floor);
static const size_t NivaloCrashBlobBytes = 240U;
size_t nivaloEncodeCrash(const NivaloCrashRecord &crash, uint8_t *output, size_t capacity);
bool nivaloDecodeCrash(const uint8_t *data, size_t length, NivaloCrashRecord *crash);

uint32_t nivaloCrc32(const uint8_t *data, size_t length);

#endif

#ifndef NIVALO_CLAIM_GUARD_H
#define NIVALO_CLAIM_GUARD_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

// Issue #82: while the board may hold committed credentials it can't confirm, nothing may treat it
// as unclaimed. That is the case when a claim's commit switched the slot selector but couldn't read
// it, or the credentials it names, back; when a claim record is there at boot but can't be read
// (NivaloProvisioningStoreCore::unreadableClaimRecord()); or when an erase failed or couldn't be
// verified.
// Then no claim is exchanged, no setup portal opens (the setup button included), and no USB claim or
// USB provision is taken. USB identification still answers. Only an erase of the credential store
// that verifies (every record reads as absent afterwards) lifts it. Otherwise the board restarts
// once every claim record reads again (the same gate a start passes first), or someone restarts it,
// and the start finishes from what the store then holds: the committed identity, or the same
// pending claim.
//
// Every guarded entry admits through admit() first: the claim exchange, startPortal() and the setup
// button, the portal form, and a USB claim, provision or setup-code write. It refuses while the guard
// holds; otherwise it runs the readability gate, and a record that is there but can't be read (even
// one that became so after a clean boot) engages the guard and refuses before anything is written.
// The host tests (tests/host/test_provisioning_store.cpp, claimGuard()) cover each request.

// How often a board held by the guard reads its store again.
static const unsigned long NivaloClaimGuardCheckMs = 60000UL;

class NivaloClaimGuard
{
public:
    enum Cause
    {
        NONE = 0,
        // A claim's commit (or a USB recovery's) wrote the selector, or found it unreadable, and
        // couldn't confirm the result.
        COMMIT_UNCONFIRMED,
        // At boot a claim record is there but can't be read (NivaloProvisioningBoot::STORAGE_FAULT).
        RECORD_UNREADABLE,
        // An erase failed or couldn't be verified: the identity may survive it.
        ERASE_UNVERIFIED,
        // A USB stage for another environment's broker couldn't be discarded (nivaloAdmitCliStage()).
        STAGE_UNDISCARDED
    };
    enum Request
    {
        EXCHANGE_CLAIM,
        // The setup portal: the setup button, factoryReset(), an unclaimed start, a claim given up.
        OPEN_SETUP,
        // The setup portal's form: Wi-Fi and a claim code.
        SUBMIT_SETUP,
        USB_CLAIM,
        USB_PROVISION,
        USB_SETUP_CODE,
        USB_IDENTIFY
    };

    // The first cause stays: a later one doesn't make the board any less possibly claimed. record:
    // the claim record that couldn't be read, for RECORD_UNREADABLE (a key name, static).
    void engage(Cause cause, const char *record = NULL)
    {
        if (_cause != NONE) return;
        _cause = cause;
        _unreadableRecord = record;
    }
    bool engaged() const { return _cause != NONE; }
    Cause cause() const { return _cause; }
    bool allows(Request request) const { return !engaged() || request == USB_IDENTIFY; }
    // Every guarded entry first: refused while the guard holds; otherwise the readability gate
    // (Store::unreadableClaimRecord()) runs, and a record that is there but can't be read engages the
    // guard and refuses. It only reads, so a refused request has written nothing. Identification is
    // always admitted.
    template <typename Store>
    bool admit(Request request, const Store &store)
    {
        if (request == USB_IDENTIFY) return true;
        if (engaged()) return false;
        const char *record = store.unreadableClaimRecord();
        if (record == NULL) return true;
        engage(RECORD_UNREADABLE, record);
        return false;
    }
    // The record that couldn't be read when the guard engaged for one, or NULL.
    const char *unreadableRecord() const { return _unreadableRecord; }

    // The guard as USB identification reports it (member "guard", #88): NULL while idle, else
    // "unconfirmed", "unreadable:<record>", "erase-unverified" or "stage-undiscarded". At most 20
    // characters (the longest record name is pendingV2). The identify reply describes it into
    // DescribeCapacity bytes, so a longer one would be cut, never overflow the 256-byte frame (#49).
    static const size_t DescribeCapacity = 21U;
    const char *describe(char *text, size_t capacity) const
    {
        if (text == NULL || capacity == 0U) return NULL;
        switch (_cause)
        {
        case COMMIT_UNCONFIRMED: snprintf(text, capacity, "unconfirmed"); break;
        case RECORD_UNREADABLE:
            snprintf(text, capacity, _unreadableRecord == NULL ? "unreadable" : "unreadable:%s",
                     _unreadableRecord == NULL ? "" : _unreadableRecord);
            break;
        case ERASE_UNVERIFIED: snprintf(text, capacity, "erase-unverified"); break;
        case STAGE_UNDISCARDED: snprintf(text, capacity, "stage-undiscarded"); break;
        case NONE:
        default: return NULL;
        }
        return text;
    }
    // After an erase of the credential store: lifted only when the erase verified. A failed or
    // unverified one engages it, whatever held before: the identity may have survived.
    void erased(bool verified)
    {
        if (verified)
            _cause = NONE;
        else
            engage(ERASE_UNVERIFIED);
    }

private:
    Cause _cause = NONE;
    const char *_unreadableRecord = NULL;
};

// The guard's probe restarts the board when every claim record reads again, but at most once per
// power-on: a store that reads, while the start still fails (out of memory, say), must not restart it
// every minute. The count lives in RTC memory that survives esp_restart() (RTC_NOINIT_ATTR on the
// device); after the one restart the board stays held until a power-on or a verified erase.
//
// That memory holds anything after a power-on, and a reset can leave it damaged, so the record is
// valid only with its magic and the complement of both fields (#87). Every start settles it first,
// by why the chip reset (nivaloGuardRestartsAtBoot()):
//   - a power-on: a new budget, whatever the memory holds, so leftover bytes that look valid can't
//     cost the board its one restart;
//   - a brown-out: a valid record carries on. One the brown-out lost leaves no restart: a failing
//     supply is no power-on, and the board can't tell whether it restarted already;
//   - a wake from deep sleep: the same. A sketch that powers RTC slow memory down while it sleeps
//     loses the record, and every wake would otherwise grant another restart;
//   - any other reset (software, watchdog, panic): a valid record carries on, and an invalid one is a
//     new budget.
// Only as precise as the reset reason: on the ESP32-C3, C6 and S3 the ROM reports a chip-level
// brown-out with the power-on code, and on the C3 and S3 a super watchdog reset too (the C6's is a
// watchdog reset), so there one of them can grant one more recovery restart. The software can't tell
// them apart.
struct NivaloGuardRestarts
{
    uint32_t magic;
    uint32_t count;
    uint32_t check;
};
static const uint32_t NivaloGuardRestartsMagic = 0x4E474432U;

enum class NivaloGuardReset : uint8_t
{
    POWER_ON,
    BROWNOUT,
    DEEP_SLEEP,
    OTHER
};

inline uint32_t nivaloGuardRestartsCheck(const NivaloGuardRestarts &restarts)
{
    return ~(restarts.magic ^ restarts.count);
}

inline bool nivaloGuardRestartsValid(const NivaloGuardRestarts &restarts)
{
    return restarts.magic == NivaloGuardRestartsMagic && restarts.check == nivaloGuardRestartsCheck(restarts);
}

inline void nivaloGuardRestartsSet(NivaloGuardRestarts &restarts, uint32_t count)
{
    restarts.magic = NivaloGuardRestartsMagic;
    restarts.count = count;
    restarts.check = nivaloGuardRestartsCheck(restarts);
}

// Once per start, before the probe may restart.
inline void nivaloGuardRestartsAtBoot(NivaloGuardRestarts &restarts, NivaloGuardReset reset)
{
    if (reset == NivaloGuardReset::POWER_ON)
        nivaloGuardRestartsSet(restarts, 0U);
    else if (!nivaloGuardRestartsValid(restarts))
        nivaloGuardRestartsSet(restarts,
                               reset == NivaloGuardReset::BROWNOUT || reset == NivaloGuardReset::DEEP_SLEEP ? 1U : 0U);
}

// Whether the probe restarts now (the gate passes, and this power-on hasn't restarted for the guard
// yet); counts the restart when it does. A record that isn't valid here allows none.
inline bool nivaloGuardMayRestart(bool gatePasses, NivaloGuardRestarts &restarts)
{
    if (!gatePasses || !nivaloGuardRestartsValid(restarts) || restarts.count >= 1U) return false;
    nivaloGuardRestartsSet(restarts, restarts.count + 1U);
    return true;
}

#endif

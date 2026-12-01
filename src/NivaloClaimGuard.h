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
    // characters (the longest record name is pendingV2), so it fits the 256-byte identify reply.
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
// every minute. The count lives in RTC memory that survives esp_restart() but not a power cycle
// (RTC_NOINIT_ATTR on the device), marked by a magic value; after the one restart the board stays held
// until a power cycle or a verified erase.
struct NivaloGuardRestarts
{
    uint32_t magic;
    uint32_t count;
};
static const uint32_t NivaloGuardRestartsMagic = 0x4E474431U;

// Whether the probe restarts now (the gate passes, and this power-on hasn't restarted for the guard
// yet); counts the restart when it does. A record without the magic is a new power-on.
inline bool nivaloGuardMayRestart(bool gatePasses, NivaloGuardRestarts &restarts)
{
    if (restarts.magic != NivaloGuardRestartsMagic)
    {
        restarts.magic = NivaloGuardRestartsMagic;
        restarts.count = 0U;
    }
    if (!gatePasses || restarts.count >= 1U) return false;
    ++restarts.count;
    return true;
}

#endif

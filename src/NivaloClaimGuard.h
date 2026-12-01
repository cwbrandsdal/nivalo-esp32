#ifndef NIVALO_CLAIM_GUARD_H
#define NIVALO_CLAIM_GUARD_H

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
// NivaloProvisioning consults it on every path that could start a claim or open setup; the host
// tests (tests/host/test_provisioning_store.cpp, claimGuard()) cover what each path may do.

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
        ERASE_UNVERIFIED
    };
    enum Request
    {
        EXCHANGE_CLAIM,
        // The setup portal: the setup button, factoryReset(), an unclaimed start, a claim given up.
        OPEN_SETUP,
        USB_CLAIM,
        USB_PROVISION,
        USB_IDENTIFY
    };

    // The first cause stays: a later one doesn't make the board any less possibly claimed.
    void engage(Cause cause)
    {
        if (_cause == NONE) _cause = cause;
    }
    bool engaged() const { return _cause != NONE; }
    Cause cause() const { return _cause; }
    bool allows(Request request) const { return !engaged() || request == USB_IDENTIFY; }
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
};

#endif

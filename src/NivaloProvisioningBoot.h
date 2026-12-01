#ifndef NIVALO_PROVISIONING_BOOT_H
#define NIVALO_PROVISIONING_BOOT_H

// How NivaloProvisioning::begin() continues from what the store reads: the decision of nivalo-esp32
// main at 15a7fbd, unchanged, in a form the host tests run against a copy of that version.

#include "NivaloJournal.h"

namespace NivaloProvisioningBoot
{
enum Start
{
    // An interrupted USB provisioning could not be finished (a restart runs it again).
    USB_RECOVERY_FAILED = 0,
    // An interrupted USB provisioning was finished: connect with its credentials.
    USB_RECOVERED,
    // A pending claim, possibly the recovery marker of a claim commit, cannot be read, and there
    // is no saved identity whose protocol state reads back to carry on without it.
    PENDING_UNREADABLE,
    // A committed claim could not be finished (protocol state or pending cleanup).
    CLAIM_CLEANUP_FAILED,
    // A committed claim was finished: connect with the saved credentials.
    CLAIM_FINISHED,
    // Continue the pending claim attempt.
    RESUME_CLAIM,
    // Connect with the saved credentials.
    SAVED_CREDENTIALS,
    // No saved credentials and no pending claim: open setup.
    UNCLAIMED,
    // admitPendingClaim(): a pending claim made for another claim service could not be discarded.
    PENDING_DISCARD_FAILED,
    // The slot selector is there but can't be read (#82): it may name a committed slot. No claim is
    // exchanged and setup doesn't open until the store reads again (NivaloClaimGuard).
    STORAGE_FAULT
};

// Operations: loadCliStaged(), finishCliStage(), loadCredentials(), selectorUnreadable(),
// protocolStateReady(), pendingWasCommitted(), prepareClaimedState() and clearPending() return bool;
// loadPending() returns NivaloStoreRead. Each is called only where the decision needs it, in this
// order. One change to main's decision (#82): an unreadable selector stops the start.
template <typename Operations>
Start decide(Operations &operations)
{
    // A USB provisioning stage left by a reset comes first, and is all this start does.
    if (operations.loadCliStaged()) return operations.finishCliStage() ? USB_RECOVERED : USB_RECOVERY_FAILED;
    const bool hasCredentials = operations.loadCredentials();
    // The selector may name a committed slot: neither resume a pending claim (it may be committed)
    // nor start as an unclaimed board.
    if (operations.selectorUnreadable()) return STORAGE_FAULT;
    const NivaloStoreRead pending = operations.loadPending();
    const bool hasPending = pending == NIVALO_STORE_OK;
    if (pending == NIVALO_STORE_UNREADABLE || pending == NIVALO_STORE_CORRUPT)
    {
        return hasCredentials && operations.protocolStateReady() ? SAVED_CREDENTIALS : PENDING_UNREADABLE;
    }
    if (hasCredentials && hasPending && operations.pendingWasCommitted())
    {
        // The A/B selector is the commit point: never exchange that claim again, finish it.
        return operations.prepareClaimedState() && operations.clearPending() ? CLAIM_FINISHED : CLAIM_CLEANUP_FAILED;
    }
    if (hasPending)
    {
        return RESUME_CLAIM;
    }
    return hasCredentials ? SAVED_CREDENTIALS : UNCLAIMED;
}

// After decide(): a pending claim is continued only with the claim service it was made for. One
// made for another (the unit was flashed over USB with another environment's image) or recorded
// without its claim service (older firmware) is discarded unsent, so its claim code and proposed
// credential never reach this image's service; the unit then starts as it would without it.
// Operations: pendingMadeForThisImage() and clearPending() return bool, forgetPending() empties
// the attempt in memory, credentialsLoaded is what loadCredentials() returned.
template <typename Operations>
Start admitPendingClaim(Start start, Operations &operations)
{
    if (start != RESUME_CLAIM || operations.pendingMadeForThisImage()) return start;
    operations.forgetPending();
    if (!operations.clearPending()) return PENDING_DISCARD_FAILED;
    return operations.credentialsLoaded ? SAVED_CREDENTIALS : UNCLAIMED;
}
} // namespace NivaloProvisioningBoot

#endif

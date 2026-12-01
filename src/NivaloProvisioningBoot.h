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
    // A claim record is there but can't be read (#82): it may hold or name a committed claim. Nothing
    // is written or exchanged and setup doesn't open until every record reads again (NivaloClaimGuard).
    STORAGE_FAULT
};

// The starts that hold the board in the claim guard (NivaloClaimGuard): it may hold a claim it
// can't confirm, so nothing may claim, provision or open setup.
inline bool holdsClaimGuard(Start start) { return start == STORAGE_FAULT; }

// Operations: claimRecordsReadable(), finishCliStage(), protocolStateReady(), pendingWasCommitted(),
// prepareClaimedState() and clearPending() return bool; loadCliStaged(), loadCredentials() and
// loadPending() return NivaloStoreRead. Each is called only where the
// decision needs it, in this order.
//
// One change to main's decision (#82): a claim record that is there but can't be read stops the
// start (STORAGE_FAULT), before anything else reads, writes or recovers. Each record (the slot
// selector, both credential slots, the pending claim's keys, the USB stage) is first classified by
// the readability gate; a missing or invalid record keeps the rules below.
template <typename Operations>
Start decide(Operations &operations)
{
    // Any record unreadable: it may hold or name a committed claim, so nothing goes on.
    if (!operations.claimRecordsReadable()) return STORAGE_FAULT;
    // A USB provisioning stage left by a reset comes first, and is all this start does. One whose read
    // failed after the gate passed is a fault (#87): never taken for no stage.
    const NivaloStoreRead staged = operations.loadCliStaged();
    if (staged == NIVALO_STORE_UNREADABLE) return STORAGE_FAULT;
    if (staged == NIVALO_STORE_OK) return operations.finishCliStage() ? USB_RECOVERED : USB_RECOVERY_FAILED;
    // A read that failed after the gate passed (the selector, the slot it names) is a fault all the
    // same: never taken for no credentials.
    const NivaloStoreRead credentials = operations.loadCredentials();
    if (credentials == NIVALO_STORE_UNREADABLE) return STORAGE_FAULT;
    const bool hasCredentials = credentials == NIVALO_STORE_OK;
    const NivaloStoreRead pending = operations.loadPending();
    const bool hasPending = pending == NIVALO_STORE_OK;
    if (pending == NIVALO_STORE_UNREADABLE) return STORAGE_FAULT;
    // A pending record that reads but isn't one (invalid) keeps main's rule.
    if (pending == NIVALO_STORE_CORRUPT)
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

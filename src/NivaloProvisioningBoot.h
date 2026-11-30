#ifndef NIVALO_PROVISIONING_BOOT_H
#define NIVALO_PROVISIONING_BOOT_H

// How NivaloProvisioning::begin() continues from what the store reads (after any USB
// provisioning stage was finished). Arduino-free, so the decision is tested on the host against
// the real record reads.

#include "NivaloJournal.h"

namespace NivaloProvisioningBoot
{
enum Start
{
    // The saved identity could not be read or is damaged. The unit may be claimed: nothing is
    // claimed, opened for setup or written over; a restart that reads it carries on.
    STORAGE_UNAVAILABLE = 0,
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
    // Never claimed: open setup.
    UNCLAIMED
};

// Operations: loadCredentials() and loadPending() return NivaloStoreRead; protocolStateReady(),
// pendingWasCommitted(), prepareClaimedState() and clearPending() return bool. Each is called
// only where the decision needs it, in this order.
template <typename Operations>
Start decide(Operations &operations)
{
    const NivaloStoreRead credentials = operations.loadCredentials();
    if (credentials == NIVALO_STORE_UNREADABLE || credentials == NIVALO_STORE_CORRUPT)
    {
        return STORAGE_UNAVAILABLE;
    }
    const bool hasCredentials = credentials == NIVALO_STORE_OK;
    const NivaloStoreRead pending = operations.loadPending();
    if (pending == NIVALO_STORE_UNREADABLE || pending == NIVALO_STORE_CORRUPT)
    {
        return hasCredentials && operations.protocolStateReady() ? SAVED_CREDENTIALS : PENDING_UNREADABLE;
    }
    const bool hasPending = pending == NIVALO_STORE_OK;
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

// A factory claim (USB or the setup page) may start only on a unit whose saved identity read as
// never written. Anything else (read but not yet known, unreadable, damaged, or claimed) refuses.
inline bool admitsFactoryClaim(NivaloStoreRead credentials) { return credentials == NIVALO_STORE_MISSING; }

// What is known of the saved identity after a credential commit: OK when it committed. A commit
// that failed may still have written (the selector can switch and only its read-back fail), so
// whatever was read before no longer holds: unknown (UNREADABLE) until a later read or commit.
inline NivaloStoreRead afterCommit(bool committed) { return committed ? NIVALO_STORE_OK : NIVALO_STORE_UNREADABLE; }
} // namespace NivaloProvisioningBoot

#endif

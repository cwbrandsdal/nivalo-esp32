#ifndef NIVALO_PROVISIONING_BOOT_H
#define NIVALO_PROVISIONING_BOOT_H

// How NivaloProvisioning::begin() continues from what the store reads, after any USB provisioning
// stage was finished: the decision of nivalo-esp32 main at 15a7fbd, unchanged, in a form the host
// tests run against a copy of that version.

#include "NivaloJournal.h"

namespace NivaloProvisioningBoot
{
enum Start
{
    // A pending claim, possibly the recovery marker of a claim commit, cannot be read, and there
    // is no saved identity whose protocol state reads back to carry on without it.
    PENDING_UNREADABLE = 0,
    // A committed claim could not be finished (protocol state or pending cleanup).
    CLAIM_CLEANUP_FAILED,
    // A committed claim was finished: connect with the saved credentials.
    CLAIM_FINISHED,
    // Continue the pending claim attempt.
    RESUME_CLAIM,
    // Connect with the saved credentials.
    SAVED_CREDENTIALS,
    // No saved credentials and no pending claim: open setup.
    UNCLAIMED
};

// Operations: loadCredentials() and protocolStateReady(), pendingWasCommitted(),
// prepareClaimedState() and clearPending() return bool; loadPending() returns NivaloStoreRead.
// Each is called only where the decision needs it, in this order.
template <typename Operations>
Start decide(Operations &operations)
{
    const bool hasCredentials = operations.loadCredentials();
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
} // namespace NivaloProvisioningBoot

#endif

#ifndef NIVALO_SYSTEM_CLOCK_H
#define NIVALO_SYSTEM_CLOCK_H

// The device clock of specs/cloud-mqtt-v1.1.md section 9, one per process. Every SNTP
// synchronisation since boot is observed (the observer is installed before setup()) and judged
// once, so provisioning (claim HTTPS, MQTT identity check), the MQTT session and OTA downloads all
// open TLS under the same validity. A retained wall clock from before a warm restart never counts.
//
// One critical section, the clock lock, covers the clock's trust state, the queue of
// synchronisations not folded yet (NivaloSyncQueue) and, through the observer, the active
// operation's deadline (NivaloExecutor). Whichever task folds the queue (the service, or the sketch's
// final check before a handler) does it under the lock, so every trusted synchronisation shortens the
// deadline exactly once, and a reading taken under the lock has folded every synchronisation stamped
// before it.

#include <stdint.h>

#include "NivaloClock.h"

typedef void (*NivaloTrustedSyncObserver)(void *context, int64_t utcMs, int64_t monotonicUs);

// Folds queued synchronisations into the clock; each trusted one is passed to the observer.
void nivaloPumpSystemClock();
// Folds, then reads the clock now by its own rules: for TLS, envelopes and the session.
NivaloClockReading nivaloReadSystemClock();
// Folds, then answers validity now (nivaloReadSystemClock().valid).
bool nivaloSystemClockValid();
int64_t nivaloMonotonicUs();
// One observer (the device's executor, for its deadline), called with the clock lock held: it must
// only do arithmetic. NULL removes it.
void nivaloSetTrustedSyncObserver(NivaloTrustedSyncObserver observer, void *context);

// The executor's clock lock (NivaloExecutorPlatform::lockClock()), a critical section: hold it only
// for the reading below and arithmetic on the deadline.
void nivaloLockSystemClock();
void nivaloUnlockSystemClock();
// With the lock held: folds, then reads the time, for a deadline. Not valid while trust is lost
// (NivaloSyncQueue::trustLost()).
NivaloClockReading nivaloReadSystemClockLocked();

#endif

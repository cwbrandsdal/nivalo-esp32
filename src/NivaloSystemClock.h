#ifndef NIVALO_SYSTEM_CLOCK_H
#define NIVALO_SYSTEM_CLOCK_H

// The device clock of specs/cloud-mqtt-v1.1.md section 9, one per process. Every SNTP
// synchronisation since boot is observed (the observer is installed before setup()) and judged
// once, so provisioning (claim HTTPS, MQTT identity check), the MQTT session and OTA downloads all
// open TLS under the same validity. A retained wall clock from before a warm restart never counts.
//
// One critical section, the clock lock, covers the clock's trust state, the queue of
// synchronisations not judged yet (NivaloSyncQueue) and, through the observer, the active
// operation's deadline (NivaloExecutor). Each SNTP sample is stamped and passed to the observer
// under the lock the moment it arrives, so it shortens the deadline at once whether or not it is
// trusted, and a reading taken under the lock comes after every sample stamped before it. The queue
// only feeds the trust rules.

#include <stdint.h>

#include "NivaloClock.h"

// Judges queued synchronisations by the trust rules.
void nivaloPumpSystemClock();
// Judges, then reads the clock now by its own rules: for TLS, the session and utcNowMs().
NivaloClockReading nivaloReadSystemClock();
// Judges, then answers validity now (nivaloReadSystemClock().valid).
bool nivaloSystemClockValid();
// As nivaloReadSystemClock(), but not valid while trust is lost (NivaloSyncQueue::trustLost()): for
// what reports a command's result, whose deadline that loss refuses.
NivaloClockReading nivaloReadTrustedSystemClock();
int64_t nivaloMonotonicUs();
// One observer (the device's executor, for its deadline), called with the clock lock held: it must
// only do arithmetic. NULL removes it.
void nivaloSetClockSampleObserver(NivaloClockSampleObserver observer, void *context);

// The executor's clock lock (NivaloExecutorPlatform::lockClock()), a critical section: hold it only
// for the reading below and arithmetic on the deadline.
void nivaloLockSystemClock();
void nivaloUnlockSystemClock();
// With the lock held: judges what is queued, then reads the time, for a deadline. Not valid while
// trust is lost.
NivaloClockReading nivaloReadSystemClockLocked();

#endif

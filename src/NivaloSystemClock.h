#ifndef NIVALO_SYSTEM_CLOCK_H
#define NIVALO_SYSTEM_CLOCK_H

// The device clock of specs/cloud-mqtt-v1.1.md section 9, one per process. Every SNTP
// synchronisation since boot is observed (the observer is installed before setup()) and judged
// once, so provisioning (claim HTTPS, MQTT identity check), the MQTT session and OTA downloads all
// open TLS under the same validity. A retained wall clock from before a warm restart never counts.
//
// One critical section, the clock lock, covers the clock's trust state and, through the observer,
// the active operation's deadline (NivaloExecutor). Each SNTP sample is stamped and handled
// completely under the lock the moment it arrives, in arrival order (NivaloSampledClock): it
// shortens the deadline at once, trusted or not, and the trust rules judge it. Nothing is queued,
// and a reading taken under the lock comes after every sample stamped before it.

#include <stdint.h>

#include "NivaloClock.h"

// Reads the clock now by its own rules: for TLS, envelopes, the session and utcNowMs().
NivaloClockReading nivaloReadSystemClock();
// nivaloReadSystemClock().valid.
bool nivaloSystemClockValid();
int64_t nivaloMonotonicUs();
// The one observer (the device's executor, for its deadline), called with the clock lock held: it
// must only do arithmetic. Set it only once its owner is fully started.
void nivaloSetClockSampleObserver(NivaloClockSampleObserver observer, void *context);
// Removes the observer if context set it. Its owner calls it before anything the observer reaches
// can go away (a failed start, shutdown, destruction): no sample reaches it afterwards.
void nivaloForgetClockSampleObserver(void *context);

// The executor's clock lock (NivaloExecutorPlatform::lockClock()), a critical section: hold it only
// for the reading below and arithmetic on the deadline.
void nivaloLockSystemClock();
void nivaloUnlockSystemClock();
// With the lock held: the reading owner's deadline is checked against. Not valid unless owner holds
// the observer (NivaloSampledClock::readFor()).
NivaloClockReading nivaloReadSystemClockLocked(const void *owner);

#endif

#ifndef NIVALO_SYSTEM_CLOCK_H
#define NIVALO_SYSTEM_CLOCK_H

// The device clock of specs/cloud-mqtt-v1.1.md section 9, one per process. Every SNTP
// synchronisation since boot is observed (the observer is installed before setup()) and judged
// once, so provisioning (claim HTTPS, MQTT identity check), the MQTT session and OTA downloads all
// open TLS under the same validity. A retained wall clock from before a warm restart never counts.

#include <stddef.h>
#include <stdint.h>

#include "NivaloClock.h"

typedef void (*NivaloTrustedSyncObserver)(void *context, int64_t utcMs, int64_t monotonicUs);

// The shared clock. Fold pending synchronisations with nivaloPumpSystemClock() before reading it.
NivaloClock &nivaloSystemClock();
// Folds queued synchronisations into the clock; each trusted one is passed to the observer.
void nivaloPumpSystemClock();
// Pumps, then answers validity now.
bool nivaloSystemClockValid();
int64_t nivaloMonotonicUs();
// One observer (the device's executor, for its deadline). NULL removes it.
void nivaloSetTrustedSyncObserver(NivaloTrustedSyncObserver observer, void *context);
// While held, nivaloPumpSystemClock() folds nothing: the clock stays as it is, so another task can
// copy it (a handed-off invocation's final check, NivaloHandoff.h); synchronisations stay queued.
// Set and cleared by the task that pumps.
void nivaloHoldSystemClock(bool held);
// Copies of the queued synchronisations (UTC ms, monotonic us), oldest first, without taking them:
// at most capacity; returns how many. Any task may call it.
size_t nivaloPeekSystemClockSyncs(int64_t *utcMs, int64_t *monotonicUs, size_t capacity);

#endif

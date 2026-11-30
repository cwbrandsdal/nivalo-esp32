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
// A handed-off invocation's view of the clock (NivaloHandoff.h), for another task's final check.
// From nivaloBeginClockSnapshot() (on the task that pumps) until nivaloEndClockSnapshot(), the clock
// as it was then is kept, with every synchronisation since: those the pump folds as well as those
// still queued. The clock itself carries on for everything else (TLS, the MQTT session).
static const size_t NivaloClockSnapshotSyncs = 12U;
void nivaloBeginClockSnapshot();
// Ends it, then folds what is queued, so the clock is current before anything is published.
void nivaloEndClockSnapshot();
// Any task: the clock as the snapshot began, and the synchronisations since (UTC ms, monotonic us,
// oldest first, at most NivaloClockSnapshotSyncs; *count of them). False when that history is
// incomplete: more arrived than the queue or the snapshot keeps, so a check on it must refuse.
bool nivaloReadClockSnapshot(NivaloClock *clock, int64_t *utcMs, int64_t *monotonicUs, size_t *count);

#endif

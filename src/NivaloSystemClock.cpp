#include "NivaloSystemClock.h"

#include <Arduino.h>
#include <esp_sntp.h>
#include <esp_timer.h>
#include <string.h>

namespace
{
// Every completed SNTP synchronisation, with the monotonic time it happened at.
struct TimeSync
{
    int64_t utcMs;
    int64_t monotonicUs;
};
portMUX_TYPE syncLock = portMUX_INITIALIZER_UNLOCKED;
TimeSync syncQueue[4];
uint8_t syncCount = 0U;

NivaloClock systemClock;
NivaloTrustedSyncObserver observer = NULL;
void *observerContext = NULL;

// The handoff's snapshot (nivaloBeginClockSnapshot()), under syncLock with the queue.
bool snapshotActive = false;
bool snapshotLost = false;
NivaloClock snapshotClock;
TimeSync snapshotFolded[8];
uint8_t snapshotFoldedCount = 0U;

void onTimeSync(struct timeval *tv)
{
    if (tv == NULL)
    {
        return;
    }
    TimeSync sync;
    sync.monotonicUs = esp_timer_get_time();
    sync.utcMs = (int64_t)tv->tv_sec * 1000LL + (int64_t)tv->tv_usec / 1000LL;
    portENTER_CRITICAL(&syncLock);
    if (syncCount == sizeof(syncQueue) / sizeof(syncQueue[0]))
    {
        memmove(&syncQueue[0], &syncQueue[1], sizeof(TimeSync) * (syncCount - 1U));
        syncCount--;
        // The dropped one may have shortened a handed-off invocation's deadline.
        if (snapshotActive) snapshotLost = true;
    }
    syncQueue[syncCount++] = sync;
    portEXIT_CRITICAL(&syncLock);
}

bool takeTimeSync(TimeSync *sync)
{
    bool taken = false;
    portENTER_CRITICAL(&syncLock);
    if (syncCount > 0U)
    {
        *sync = syncQueue[0];
        memmove(&syncQueue[0], &syncQueue[1], sizeof(TimeSync) * (syncCount - 1U));
        syncCount--;
        taken = true;
        // In the same step, so a snapshot's reader finds every synchronisation in one of the two.
        if (snapshotActive)
        {
            if (snapshotFoldedCount < sizeof(snapshotFolded) / sizeof(snapshotFolded[0]))
                snapshotFolded[snapshotFoldedCount++] = *sync;
            else
                snapshotLost = true;
        }
    }
    portEXIT_CRITICAL(&syncLock);
    return taken;
}

struct TimeSyncObserver
{
    TimeSyncObserver() { sntp_set_time_sync_notification_cb(onTimeSync); }
} timeSyncObserver;
} // namespace

NivaloClock &nivaloSystemClock()
{
    return systemClock;
}

int64_t nivaloMonotonicUs()
{
    return esp_timer_get_time();
}

void nivaloPumpSystemClock()
{
    // Runs on the task that runs provisioning and the device. The queue and a handoff's snapshot
    // are shared with the SNTP callback and the handoff's task, under the queue's lock.
    TimeSync sync;
    while (takeTimeSync(&sync))
    {
        if (systemClock.onSync(sync.utcMs, sync.monotonicUs) && observer != NULL)
        {
            observer(observerContext, sync.utcMs, sync.monotonicUs);
        }
    }
}

bool nivaloSystemClockValid()
{
    nivaloPumpSystemClock();
    return systemClock.valid(esp_timer_get_time());
}

void nivaloBeginClockSnapshot()
{
    portENTER_CRITICAL(&syncLock);
    snapshotClock = systemClock;
    snapshotFoldedCount = 0U;
    snapshotLost = false;
    snapshotActive = true;
    portEXIT_CRITICAL(&syncLock);
}

void nivaloEndClockSnapshot()
{
    portENTER_CRITICAL(&syncLock);
    snapshotActive = false;
    portEXIT_CRITICAL(&syncLock);
    nivaloPumpSystemClock();
}

bool nivaloReadClockSnapshot(NivaloClock *clock, int64_t *utcMs, int64_t *monotonicUs, size_t *count)
{
    size_t taken = 0U;
    portENTER_CRITICAL(&syncLock);
    *clock = snapshotClock;
    for (uint8_t i = 0U; i < snapshotFoldedCount && taken < NivaloClockSnapshotSyncs; ++i, ++taken)
    {
        utcMs[taken] = snapshotFolded[i].utcMs;
        monotonicUs[taken] = snapshotFolded[i].monotonicUs;
    }
    for (uint8_t i = 0U; i < syncCount && taken < NivaloClockSnapshotSyncs; ++i, ++taken)
    {
        utcMs[taken] = syncQueue[i].utcMs;
        monotonicUs[taken] = syncQueue[i].monotonicUs;
    }
    const bool complete = snapshotActive && !snapshotLost;
    portEXIT_CRITICAL(&syncLock);
    *count = taken;
    return complete;
}

void nivaloSetTrustedSyncObserver(NivaloTrustedSyncObserver trustedObserver, void *context)
{
    observer = trustedObserver;
    observerContext = context;
}

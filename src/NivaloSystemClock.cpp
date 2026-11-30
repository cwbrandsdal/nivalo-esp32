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
bool held = false;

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
    // Runs on the task that runs provisioning and the device. While held, another task may copy
    // the clock: nothing changes it then. The queue is shared with the SNTP callback, under its lock.
    if (held)
    {
        return;
    }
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

void nivaloHoldSystemClock(bool hold) { held = hold; }

size_t nivaloPeekSystemClockSyncs(int64_t *utcMs, int64_t *monotonicUs, size_t capacity)
{
    size_t count = 0U;
    portENTER_CRITICAL(&syncLock);
    for (; count < syncCount && count < capacity; ++count)
    {
        utcMs[count] = syncQueue[count].utcMs;
        monotonicUs[count] = syncQueue[count].monotonicUs;
    }
    portEXIT_CRITICAL(&syncLock);
    return count;
}

void nivaloSetTrustedSyncObserver(NivaloTrustedSyncObserver trustedObserver, void *context)
{
    observer = trustedObserver;
    observerContext = context;
}

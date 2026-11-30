#include "NivaloSystemClock.h"

#include <Arduino.h>
#include <esp_sntp.h>
#include <esp_timer.h>

namespace
{
// The clock lock (NivaloSystemClock.h): the clock, the queue and the observer, which reaches the
// executor's deadline.
portMUX_TYPE clockLock = portMUX_INITIALIZER_UNLOCKED;
NivaloSyncQueue syncQueue;
NivaloClock systemClock;
NivaloTrustedSyncObserver observer = NULL;
void *observerContext = NULL;

void onTimeSync(struct timeval *tv)
{
    if (tv == NULL)
    {
        return;
    }
    const int64_t utcMs = (int64_t)tv->tv_sec * 1000LL + (int64_t)tv->tv_usec / 1000LL;
    portENTER_CRITICAL(&clockLock);
    // Stamped under the lock: a reading taken under it has either folded this synchronisation or
    // was taken before it was stamped.
    syncQueue.push(utcMs, esp_timer_get_time());
    portEXIT_CRITICAL(&clockLock);
}

bool foldSync(void *, int64_t utcMs, int64_t monotonicUs)
{
    if (!systemClock.onSync(utcMs, monotonicUs))
    {
        return false;
    }
    if (observer != NULL)
    {
        observer(observerContext, utcMs, monotonicUs);
    }
    return true;
}

// With the lock held: everything queued is folded before the time is read.
NivaloClockReading readLocked(bool forDeadline)
{
    syncQueue.drain(foldSync, NULL);
    NivaloClockReading reading = systemClock.read(esp_timer_get_time());
    if (forDeadline && syncQueue.trustLost())
    {
        reading.valid = false;
    }
    return reading;
}

struct TimeSyncObserver
{
    TimeSyncObserver() { sntp_set_time_sync_notification_cb(onTimeSync); }
} timeSyncObserver;
} // namespace

int64_t nivaloMonotonicUs()
{
    return esp_timer_get_time();
}

void nivaloPumpSystemClock()
{
    portENTER_CRITICAL(&clockLock);
    syncQueue.drain(foldSync, NULL);
    portEXIT_CRITICAL(&clockLock);
}

NivaloClockReading nivaloReadSystemClock()
{
    portENTER_CRITICAL(&clockLock);
    const NivaloClockReading reading = readLocked(false);
    portEXIT_CRITICAL(&clockLock);
    return reading;
}

bool nivaloSystemClockValid()
{
    return nivaloReadSystemClock().valid;
}

void nivaloSetTrustedSyncObserver(NivaloTrustedSyncObserver trustedObserver, void *context)
{
    portENTER_CRITICAL(&clockLock);
    observer = trustedObserver;
    observerContext = context;
    portEXIT_CRITICAL(&clockLock);
}

void nivaloLockSystemClock()
{
    portENTER_CRITICAL(&clockLock);
}

void nivaloUnlockSystemClock()
{
    portEXIT_CRITICAL(&clockLock);
}

NivaloClockReading nivaloReadSystemClockLocked()
{
    return readLocked(true);
}

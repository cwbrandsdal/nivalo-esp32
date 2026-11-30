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
NivaloClockSampleObserver observer = NULL;
void *observerContext = NULL;

void onTimeSync(struct timeval *tv)
{
    if (tv == NULL)
    {
        return;
    }
    const int64_t utcUs = (int64_t)tv->tv_sec * 1000000LL + (int64_t)tv->tv_usec;
    portENTER_CRITICAL(&clockLock);
    // Stamped under the lock: a reading taken under it either comes after this sample, which has
    // then shortened the deadline already, or before it was stamped. The sample reaches the
    // deadline at once, trusted or not, and is queued for the trust rules only.
    syncQueue.arrive(utcUs, esp_timer_get_time(), observer, observerContext);
    portEXIT_CRITICAL(&clockLock);
}

bool foldSync(void *, int64_t utcUs, int64_t monotonicUs)
{
    return systemClock.onSyncUs(utcUs, monotonicUs);
}

// With the lock held: everything queued is judged before the time is read.
NivaloClockReading readLocked(bool trustedForDeadlines)
{
    syncQueue.drain(foldSync, NULL);
    NivaloClockReading reading = systemClock.read(esp_timer_get_time());
    if (trustedForDeadlines && syncQueue.trustLost())
    {
        reading.valid = false;
    }
    return reading;
}

NivaloClockReading readUnderLock(bool trustedForDeadlines)
{
    portENTER_CRITICAL(&clockLock);
    const NivaloClockReading reading = readLocked(trustedForDeadlines);
    portEXIT_CRITICAL(&clockLock);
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
    return readUnderLock(false);
}

bool nivaloSystemClockValid()
{
    return nivaloReadSystemClock().valid;
}

NivaloClockReading nivaloReadTrustedSystemClock()
{
    return readUnderLock(true);
}

void nivaloSetClockSampleObserver(NivaloClockSampleObserver sampleObserver, void *context)
{
    portENTER_CRITICAL(&clockLock);
    observer = sampleObserver;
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

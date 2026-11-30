#include "NivaloSystemClock.h"

#include <Arduino.h>
#include <esp_sntp.h>
#include <esp_timer.h>

namespace
{
// The clock lock (NivaloSystemClock.h): the clock, its trust state and the observer, which reaches
// the executor's deadline.
portMUX_TYPE clockLock = portMUX_INITIALIZER_UNLOCKED;
NivaloSampledClock systemClock;

void onTimeSync(struct timeval *tv)
{
    if (tv == NULL)
    {
        return;
    }
    const int64_t utcUs = (int64_t)tv->tv_sec * 1000000LL + (int64_t)tv->tv_usec;
    portENTER_CRITICAL(&clockLock);
    // Stamped and handled completely under the lock, in arrival order (NivaloSampledClock): a
    // reading taken under it either comes after this sample, which has then shortened the
    // deadline and been judged by the trust rules, or before it was stamped.
    systemClock.arrive(utcUs, esp_timer_get_time());
    portEXIT_CRITICAL(&clockLock);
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

NivaloClockReading nivaloReadSystemClock()
{
    portENTER_CRITICAL(&clockLock);
    const NivaloClockReading reading = systemClock.read(esp_timer_get_time());
    portEXIT_CRITICAL(&clockLock);
    return reading;
}

bool nivaloSystemClockValid()
{
    return nivaloReadSystemClock().valid;
}

void nivaloSetClockSampleObserver(NivaloClockSampleObserver observer, void *context)
{
    portENTER_CRITICAL(&clockLock);
    systemClock.observe(observer, context);
    portEXIT_CRITICAL(&clockLock);
}

void nivaloForgetClockSampleObserver(void *context)
{
    portENTER_CRITICAL(&clockLock);
    systemClock.forget(context);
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

NivaloClockReading nivaloReadSystemClockLocked(const void *owner)
{
    return systemClock.readFor(owner, esp_timer_get_time());
}

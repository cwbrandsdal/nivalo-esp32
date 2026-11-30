#ifndef NIVALO_CLOCK_H
#define NIVALO_CLOCK_H

// Device clock of specs/cloud-mqtt-v1.1.md section 9. UTC is only ever derived from the last
// trusted SNTP synchronisation plus the monotonic timer; the system clock is not trusted.

#include <stddef.h>
#include <stdint.h>

struct NivaloClockReading
{
    bool valid = false;
    // UTC at monotonicUs to the microsecond, and the same rounded down to the millisecond.
    int64_t utcUs = 0;
    int64_t utcMs = 0;
    int64_t monotonicUs = 0;
};

class NivaloClock
{
public:
    static const int64_t MaxSyncAgeUs = 21600LL * 1000000LL; // 6 h
    static const int64_t MaxBackwardStepMs = 2000;

    // A completed SNTP synchronisation that set UTC (utcUs, microseconds) at monotonicUs. Returns
    // true when it is trusted: the first one of this boot, one that steps back by at most 2 s, or
    // one that reaches the last trusted instant again after a larger backward step.
    bool onSyncUs(int64_t utcUs, int64_t monotonicUs);
    bool onSync(int64_t utcMs, int64_t monotonicUs) { return onSyncUs(utcMs * 1000LL, monotonicUs); }
    // UTC from the last trusted synchronisation (the anchor) plus the monotonic time since, to the
    // microsecond.
    NivaloClockReading read(int64_t monotonicUs) const;
    bool valid(int64_t monotonicUs) const;
    bool synced() const { return _synced; }

private:
    bool _synced = false;
    bool _stepped = false;
    int64_t _syncUtcUs = 0;
    int64_t _syncMonotonicUs = 0;
    int64_t _trustedInstantUs = 0;
};

// Monotonic deadline of an active operation (section 9), in microseconds: set at the claim from the
// clock's anchor, then only ever made earlier. Every SNTP sample (trusted or not) and every reading
// is observed: one that puts UTC later than the deadline assumes moves it earlier; none moves it
// later.
class NivaloDeadline
{
public:
    void start(int64_t expiresAtMs, const NivaloClockReading &claim);
    void observe(int64_t utcUs, int64_t monotonicUs);
    // A fresh reading immediately before an effect: false once the clock is invalid, the
    // monotonic timer has reached the deadline or UTC has reached expiresAt.
    bool permits(const NivaloClockReading &reading, bool *clockInvalid);
    bool active() const { return _active; }
    void stop() { _active = false; }
    int64_t deadlineUs() const { return _deadlineUs; }

private:
    bool _active = false;
    int64_t _expiresAtUs = 0;
    int64_t _deadlineUs = 0;
};

// Every SNTP sample as it arrives (UTC in microseconds), with the clock lock held: it reaches the
// active deadline (NivaloDeadline::observe()) and must only do arithmetic.
typedef void (*NivaloClockSampleObserver)(void *context, int64_t utcUs, int64_t monotonicUs);

// The process's clock as its SNTP samples arrive (NivaloSystemClock.cpp holds the one, under the
// clock lock). Each sample is handled completely, in arrival order, the moment it arrives: the
// observer's deadline sees it at once, trusted or not, and the trust rules judge it against the
// state the samples before it left. Nothing waits, so nothing can be dropped. Not locked itself.
class NivaloSampledClock
{
public:
    // The SNTP callback's step, stamped under the lock.
    void arrive(int64_t utcUs, int64_t monotonicUs);
    NivaloClockReading read(int64_t monotonicUs) const { return _clock.read(monotonicUs); }
    // The reading a deadline is checked against: not valid unless owner holds the observer, since
    // only then has every sample reached owner's deadline.
    NivaloClockReading readFor(const void *owner, int64_t monotonicUs) const
    {
        NivaloClockReading reading = _clock.read(monotonicUs);
        if (!observedBy(owner)) reading.valid = false;
        return reading;
    }
    const NivaloClock &clock() const { return _clock; }
    // The one observer. Its owner sets it once it is fully started.
    void observe(NivaloClockSampleObserver observer, void *context);
    // Removes the observer if context set it (a later owner's is kept). Its owner calls it before
    // anything the observer reaches can go away: a failed start, shutdown, destruction.
    void forget(void *context);
    bool observedBy(const void *context) const { return _observer != NULL && _context == context; }

private:
    NivaloClock _clock;
    NivaloClockSampleObserver _observer = NULL;
    void *_context = NULL;
};

#endif

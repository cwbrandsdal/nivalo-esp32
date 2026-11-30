#ifndef NIVALO_CLOCK_H
#define NIVALO_CLOCK_H

// Device clock of specs/cloud-mqtt-v1.1.md section 9. UTC is only ever derived from the last
// trusted SNTP synchronisation plus the monotonic timer; the system clock is not trusted.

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

// The SNTP synchronisations the clock has not judged yet (NivaloSystemClock.cpp), for its trust
// rules only: each one has already shortened the active deadline when it arrived. Not locked
// itself: every call is made under the one clock lock, which also covers the clock and the active
// deadline.
class NivaloSyncQueue
{
public:
    static const uint8_t Capacity = 4U;
    // Judges one synchronisation (NivaloClock::onSyncUs()); true when trusted.
    typedef bool (*Fold)(void *context, int64_t utcUs, int64_t monotonicUs);

    // The SNTP callback's step, stamped under the lock: the sample goes to observer (the active
    // deadline) at once, trusted or not, so no eviction can lose a shortening; then it is queued
    // (push()) for the trust rules.
    void arrive(int64_t utcUs, int64_t monotonicUs, NivaloClockSampleObserver observer, void *context);
    // A completed synchronisation (UTC in microseconds), stamped under the lock. A full queue drops
    // its oldest, which may have untrusted the clock: from then on trustLost(), until a
    // synchronisation queued after the loss is folded and trusted. Nothing else clears it.
    void push(int64_t utcUs, int64_t monotonicUs);
    // Folds every queued synchronisation, oldest first, and empties the queue.
    void drain(Fold fold, void *context);
    // A deadline check must refuse (clock_unsynced) while this holds.
    bool trustLost() const { return _trustLost; }
    uint8_t count() const { return _count; }
    // The monotonic stamp of queued synchronisation index (oldest first).
    int64_t monotonicUsAt(uint8_t index) const { return _syncs[index].monotonicUs; }

private:
    struct Sync
    {
        int64_t utcUs;
        int64_t monotonicUs;
    };
    Sync _syncs[Capacity] = {};
    uint8_t _count = 0U;
    // The oldest _queuedAtLoss of those queued were queued by the time of the loss: folding them
    // does not restore trust.
    uint8_t _queuedAtLoss = 0U;
    bool _trustLost = false;
};

#endif

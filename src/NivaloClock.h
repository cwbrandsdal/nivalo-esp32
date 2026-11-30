#ifndef NIVALO_CLOCK_H
#define NIVALO_CLOCK_H

// Device clock of specs/cloud-mqtt-v1.1.md section 9. UTC is only ever derived from the last
// trusted SNTP synchronisation plus the monotonic timer; the system clock is not trusted.

#include <stdint.h>

struct NivaloClockReading
{
    bool valid = false;
    int64_t utcMs = 0;
    int64_t monotonicUs = 0;
};

class NivaloClock
{
public:
    static const int64_t MaxSyncAgeUs = 21600LL * 1000000LL; // 6 h
    static const int64_t MaxBackwardStepMs = 2000;

    // A completed SNTP synchronisation that set utcMs at monotonicUs. Returns true when it is
    // trusted: the first one of this boot, one that steps back by at most 2 s, or one that reaches
    // the last trusted instant again after a larger backward step.
    bool onSync(int64_t utcMs, int64_t monotonicUs);
    NivaloClockReading read(int64_t monotonicUs) const;
    bool valid(int64_t monotonicUs) const;
    bool synced() const { return _synced; }

private:
    bool _synced = false;
    bool _stepped = false;
    int64_t _syncUtcMs = 0;
    int64_t _syncMonotonicUs = 0;
    int64_t _trustedInstantMs = 0;
};

// Monotonic deadline of an active operation (section 9): set at the claim, then only ever made
// earlier by later trusted readings.
class NivaloDeadline
{
public:
    void start(int64_t expiresAtMs, const NivaloClockReading &claim);
    void observe(int64_t utcMs, int64_t monotonicUs);
    // A fresh reading immediately before an effect: false once the clock is invalid, the
    // monotonic timer has reached the deadline or UTC has reached expiresAt.
    bool permits(const NivaloClockReading &reading, bool *clockInvalid);
    bool active() const { return _active; }
    void stop() { _active = false; }
    int64_t deadlineUs() const { return _deadlineUs; }

private:
    bool _active = false;
    int64_t _expiresAtMs = 0;
    int64_t _deadlineUs = 0;
};

// The SNTP synchronisations the clock has not folded yet (NivaloSystemClock.cpp). Not locked itself:
// every call is made under the one clock lock, which also covers the clock and the active deadline.
class NivaloSyncQueue
{
public:
    static const uint8_t Capacity = 4U;
    // Judges one synchronisation (NivaloClock::onSync()) and passes a trusted one on; true when
    // trusted.
    typedef bool (*Fold)(void *context, int64_t utcMs, int64_t monotonicUs);

    // A completed synchronisation, stamped under the lock. A full queue drops its oldest, which may
    // have shortened a deadline or untrusted the clock: from then on trustLost(), until a
    // synchronisation queued after the loss is folded and trusted. Nothing else clears it.
    void push(int64_t utcMs, int64_t monotonicUs);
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
        int64_t utcMs;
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

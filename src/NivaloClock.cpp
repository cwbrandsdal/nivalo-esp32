#include "NivaloClock.h"

#include <stddef.h>

bool NivaloClock::onSyncUs(int64_t utcUs, int64_t monotonicUs)
{
    if (!_synced)
    {
        _synced = true;
        _stepped = false;
        _syncUtcUs = utcUs;
        _syncMonotonicUs = monotonicUs;
        return true;
    }
    const int64_t projectedUs = _syncUtcUs + (monotonicUs - _syncMonotonicUs);
    if (_stepped)
    {
        if (utcUs < _trustedInstantUs)
        {
            return false;
        }
        _stepped = false;
    }
    else if (utcUs < projectedUs - MaxBackwardStepMs * 1000LL)
    {
        // A backward step of more than 2 s: invalid until a synchronisation reaches the instant
        // the trusted timeline had reached when the step was observed.
        _stepped = true;
        _trustedInstantUs = projectedUs;
        return false;
    }
    _syncUtcUs = utcUs;
    _syncMonotonicUs = monotonicUs;
    return true;
}

bool NivaloClock::valid(int64_t monotonicUs) const
{
    return _synced && !_stepped && monotonicUs >= _syncMonotonicUs && monotonicUs - _syncMonotonicUs <= MaxSyncAgeUs;
}

NivaloClockReading NivaloClock::read(int64_t monotonicUs) const
{
    NivaloClockReading reading;
    reading.monotonicUs = monotonicUs;
    reading.valid = valid(monotonicUs);
    if (_synced)
    {
        reading.utcUs = _syncUtcUs + (monotonicUs - _syncMonotonicUs);
        // Rounded down, also before the epoch.
        reading.utcMs = reading.utcUs / 1000 - (reading.utcUs % 1000 < 0 ? 1 : 0);
    }
    return reading;
}

void NivaloDeadline::start(int64_t expiresAtMs, const NivaloClockReading &claim)
{
    // The claim's UTC is the anchor's plus the monotonic time since, to the microsecond, so this is
    // the instant the anchor puts expiresAt at.
    _active = true;
    _expiresAtUs = expiresAtMs * 1000LL;
    _deadlineUs = claim.monotonicUs + (_expiresAtUs - claim.utcUs);
}

void NivaloDeadline::observe(int64_t utcUs, int64_t monotonicUs)
{
    if (!_active)
    {
        return;
    }
    const int64_t candidate = monotonicUs + (_expiresAtUs - utcUs);
    if (candidate < _deadlineUs)
    {
        _deadlineUs = candidate;
    }
}

bool NivaloDeadline::permits(const NivaloClockReading &reading, bool *clockInvalid)
{
    if (clockInvalid != NULL)
    {
        *clockInvalid = !reading.valid;
    }
    if (!_active || !reading.valid)
    {
        return false;
    }
    observe(reading.utcUs, reading.monotonicUs);
    return reading.monotonicUs < _deadlineUs;
}
void NivaloSyncQueue::arrive(int64_t utcUs, int64_t monotonicUs, NivaloClockSampleObserver observer, void *context)
{
    if (observer != NULL)
    {
        observer(context, utcUs, monotonicUs);
    }
    push(utcUs, monotonicUs);
}

void NivaloSyncQueue::push(int64_t utcUs, int64_t monotonicUs)
{
    const bool full = _count == Capacity;
    if (full)
    {
        for (uint8_t index = 1U; index < _count; ++index)
        {
            _syncs[index - 1U] = _syncs[index];
        }
        _count--;
    }
    _syncs[_count].utcUs = utcUs;
    _syncs[_count].monotonicUs = monotonicUs;
    _count++;
    if (full)
    {
        _trustLost = true;
        // This one arrived with the loss: none of those queued now is fresh.
        _queuedAtLoss = _count;
    }
}

void NivaloSyncQueue::drain(Fold fold, void *context)
{
    for (uint8_t index = 0U; index < _count; ++index)
    {
        const bool fresh = _queuedAtLoss == 0U;
        if (!fresh)
        {
            _queuedAtLoss--;
        }
        if (fold(context, _syncs[index].utcUs, _syncs[index].monotonicUs) && fresh)
        {
            _trustLost = false;
        }
    }
    _count = 0U;
}

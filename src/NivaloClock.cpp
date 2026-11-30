#include "NivaloClock.h"

#include <stddef.h>

bool NivaloClock::onSync(int64_t utcMs, int64_t monotonicUs)
{
    if (!_synced)
    {
        _synced = true;
        _stepped = false;
        _syncUtcMs = utcMs;
        _syncMonotonicUs = monotonicUs;
        return true;
    }
    const int64_t projectedMs = _syncUtcMs + (monotonicUs - _syncMonotonicUs) / 1000;
    if (_stepped)
    {
        if (utcMs < _trustedInstantMs)
        {
            return false;
        }
        _stepped = false;
    }
    else if (utcMs < projectedMs - MaxBackwardStepMs)
    {
        // A backward step of more than 2 s: invalid until a synchronisation reaches the instant
        // the trusted timeline had reached when the step was observed.
        _stepped = true;
        _trustedInstantMs = projectedMs;
        return false;
    }
    _syncUtcMs = utcMs;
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
    reading.utcMs = _synced ? _syncUtcMs + (monotonicUs - _syncMonotonicUs) / 1000 : 0;
    return reading;
}

void NivaloDeadline::start(int64_t expiresAtMs, const NivaloClockReading &claim)
{
    _active = true;
    _expiresAtMs = expiresAtMs;
    _deadlineUs = claim.monotonicUs + (expiresAtMs - claim.utcMs) * 1000;
}

void NivaloDeadline::observe(int64_t utcMs, int64_t monotonicUs)
{
    if (!_active)
    {
        return;
    }
    const int64_t candidate = monotonicUs + (_expiresAtMs - utcMs) * 1000;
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
    observe(reading.utcMs, reading.monotonicUs);
    return reading.monotonicUs < _deadlineUs;
}

void NivaloSyncQueue::push(int64_t utcMs, int64_t monotonicUs)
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
    _syncs[_count].utcMs = utcMs;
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
        if (fold(context, _syncs[index].utcMs, _syncs[index].monotonicUs) && fresh)
        {
            _trustLost = false;
        }
    }
    _count = 0U;
}

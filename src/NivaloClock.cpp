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

void NivaloSampledClock::arrive(int64_t utcUs, int64_t monotonicUs)
{
    // The deadline first, whatever the trust rules make of it: a sample that puts UTC later moves
    // it earlier, and none moves it later.
    if (_observer != NULL)
    {
        _observer(_context, utcUs, monotonicUs);
    }
    (void)_clock.onSyncUs(utcUs, monotonicUs);
}

void NivaloSampledClock::observe(NivaloClockSampleObserver observer, void *context)
{
    _observer = observer;
    _context = context;
}

void NivaloSampledClock::forget(void *context)
{
    if (_context == context)
    {
        _observer = NULL;
        _context = NULL;
    }
}
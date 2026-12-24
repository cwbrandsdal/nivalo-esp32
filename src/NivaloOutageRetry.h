#ifndef NIVALO_OUTAGE_RETRY_H
#define NIVALO_OUTAGE_RETRY_H

#include <stdint.h>

// A commissioned unit's tries of its saved Wi-Fi while it is without it, with the setup Wi-Fi open beside the station
// (NivaloProvisioning's outage portal). A try is a window in which the station looks for the network and joins it.
// While nobody is on the setup Wi-Fi, a try starts every everyMs, so the board is back soon after its router. While
// somebody is, every try's search takes the radio from them, so the next waits as it always has: everyMs after the
// first try, doubling with each try up to maximumMs, counted from the end of the last one. Somebody who comes or goes
// in between changes the next try at once. Arduino-free: NivaloProvisioning drives it.
class NivaloOutageRetry
{
public:
    enum Step
    {
        WAIT = 0,
        // A try starts now; its window runs from here.
        TRY,
        // The try's window passed without a connection.
        TRY_FAILED
    };

    // The outage starts at nowMs (the saved network wasn't found at a start, or was lost): the first try comes everyMs
    // later. An outage that follows another before any connection waits longer, as each try did (back() ends that).
    void open(uint32_t nowMs, uint32_t everyMs, uint32_t maximumMs, uint32_t windowMs)
    {
        _everyMs = everyMs;
        _maximumMs = maximumMs;
        _windowMs = windowMs;
        _waitMs = _waitMs == 0U ? everyMs : grown(_waitMs);
        _trying = false;
        _startedMs = nowMs;
        _endedMs = nowMs;
    }

    // Each pass while the outage lasts: whether a try starts, its window passed, or neither.
    Step next(uint32_t nowMs, bool someoneOnSetup)
    {
        if (_trying)
        {
            if (nowMs - _startedMs < _windowMs) return WAIT;
            _trying = false;
            _endedMs = nowMs;
            _waitMs = grown(_waitMs);
            return TRY_FAILED;
        }
        if (!due(nowMs, someoneOnSetup)) return WAIT;
        _trying = true;
        _startedMs = nowMs;
        return TRY;
    }

    // Between tries: the next one is due.
    bool due(uint32_t nowMs, bool someoneOnSetup) const
    {
        const uint32_t dueMs = someoneOnSetup ? _endedMs + _waitMs : _startedMs + _everyMs;
        return !_trying && (int32_t)(nowMs - dueMs) >= 0;
    }
    bool trying() const { return _trying; }
    // The wait while somebody is on the setup Wi-Fi, for the console.
    uint32_t waitMs() const { return _waitMs; }
    // The saved network is connected again: the next outage starts from everyMs.
    void back()
    {
        _waitMs = 0U;
        _trying = false;
    }

private:
    uint32_t grown(uint32_t waitMs) const { return waitMs >= _maximumMs / 2U ? _maximumMs : waitMs * 2U; }

    uint32_t _everyMs = 0U;
    uint32_t _maximumMs = 0U;
    uint32_t _windowMs = 0U;
    uint32_t _waitMs = 0U;
    uint32_t _startedMs = 0U;
    uint32_t _endedMs = 0U;
    bool _trying = false;
};

#endif

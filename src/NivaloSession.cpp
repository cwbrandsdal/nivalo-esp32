#include "NivaloSession.h"

#include "NivaloDownlink.h"

bool NivaloSessionMonitor::setProbeInterval(uint16_t seconds)
{
    if (seconds != 0U && (seconds < MinimumProbeSeconds || seconds > MaximumProbeSeconds))
    {
        return false;
    }
    _probeIntervalMs = (uint32_t)seconds * 1000U;
    // Only ever shorten the running confirmation; a silence that already ended it stays ended.
    if (_confirmedUntilMs > 0 && _confirmedUntilMs > _lastInboundMs + (int64_t)confirmWindowMs())
    {
        _confirmedUntilMs = _lastInboundMs + (int64_t)confirmWindowMs();
    }
    return true;
}

uint32_t NivaloSessionMonitor::confirmWindowMs() const
{
    return (_probeIntervalMs != 0U ? _probeIntervalMs : KeepaliveMs) + AnswerAllowanceMs;
}

void NivaloSessionMonitor::update(bool connected, uint32_t boot, uint32_t connection, bool utcValid, int64_t utcMs,
                                  int64_t monotonicMs, int64_t lastInboundMs, int64_t subscribedAtMs)
{
    if (!connected)
    {
        _session.established = false;
        return;
    }
    if (!_hasEstablished || boot != _session.boot || connection != _session.connection)
    {
        _hasEstablished = true;
        _session.established = true;
        _session.boot = boot;
        _session.connection = connection;
        // A session established without a valid clock (not possible today: no connection is
        // opened without one) is never later than a command: nothing counts as issued after it.
        _session.establishedAtUtcMs = utcValid ? utcMs : INT64_MAX;
        _session.establishedAtMonotonicMs = monotonicMs;
        // The evidence is this connection's own last packet (its CONNACK), never the time of this
        // pass: without one the session is not confirmed.
        _lastInboundMs = lastInboundMs > 0 ? lastInboundMs : 0;
        _confirmedSinceMs = _lastInboundMs;
        _confirmedUntilMs = _lastInboundMs > 0 ? _lastInboundMs + (int64_t)confirmWindowMs() : 0;
        _session.subscribedAtMonotonicMs = subscribedAtMs > 0 ? subscribedAtMs : 0;
        _lastProbeMs = monotonicMs;
        return;
    }
    // A connection once lost never comes back under the same epoch; a reconnect has a new one.
    noteInbound(lastInboundMs);
    noteSubscribed(subscribedAtMs);
}

bool NivaloSessionMonitor::probeDue(int64_t monotonicMs) const
{
    return _probeIntervalMs != 0U && _session.established && monotonicMs - _lastInboundMs >= (int64_t)_probeIntervalMs &&
           monotonicMs - _lastProbeMs >= (int64_t)_probeIntervalMs;
}

NivaloSession NivaloSessionMonitor::snapshot(int64_t monotonicMs) const
{
    NivaloSession session = _session;
    session.confirmWindowMs = confirmWindowMs();
    session.brokerSilentMs = 0U;
    session.confirmed = false;
    if (session.established)
    {
        // No packet of this connection yet: silent since it was established, and not confirmed.
        const bool heard = _lastInboundMs > 0;
        const int64_t since = heard ? _lastInboundMs : _session.establishedAtMonotonicMs;
        const int64_t silent = monotonicMs > since ? monotonicMs - since : 0;
        session.brokerSilentMs = silent > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)silent;
        session.confirmed = heard && monotonicMs < _confirmedUntilMs;
    }
    session.confirmedSinceMonotonicMs = session.confirmed ? _confirmedSinceMs : 0;
    const int64_t confirmedFor = session.confirmed && monotonicMs > _confirmedSinceMs ? monotonicMs - _confirmedSinceMs : 0;
    session.confirmedForMs = confirmedFor > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)confirmedFor;
    return session;
}

namespace
{
const uint32_t PollRepeatGapsMs[] = {2000U, 5000U, 10000U, 30000U};
}

void NivaloPoller::start(const NivaloEpoch &epoch, uint8_t offered)
{
    *this = NivaloPoller();
    _active = true;
    _epoch = epoch;
    _offered = offered;
    _asked = true;
}

NivaloPoller::Action NivaloPoller::due(int64_t nowMs) const
{
    if (!_active)
    {
        return NOTHING;
    }
    if (_open)
    {
        if (nowMs < _nextAtMs)
        {
            return NOTHING;
        }
        return _welcomed ? REPEAT : REPEAT_WITH_BIRTH;
    }
    if (!_asked)
    {
        return NOTHING;
    }
    return _q == 0xFFFFFFFFUL ? RECONNECT : SEND_NEW;
}

void NivaloPoller::opened(int64_t nowMs)
{
    _q++;
    _open = true;
    _asked = false;
    _repeats = 0U;
    _nextAtMs = nowMs + (int64_t)PollRepeatGapsMs[0];
}

void NivaloPoller::repeated(int64_t nowMs)
{
    const unsigned last = sizeof(PollRepeatGapsMs) / sizeof(PollRepeatGapsMs[0]) - 1U;
    _repeats = _repeats < last ? _repeats + 1U : last;
    _nextAtMs = nowMs + (int64_t)PollRepeatGapsMs[_repeats];
}

bool NivaloPoller::take(const NivaloWelcome &welcome)
{
    if (!_active || !_open || welcome.session != _epoch || welcome.q != _q)
    {
        return false;
    }
    _open = false;
    _welcomed = true;
    _features = welcome.features & _offered;
    _work = welcome.work;
    return true;
}

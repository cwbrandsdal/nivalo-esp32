#include "NivaloSession.h"

bool NivaloSessionMonitor::setProbeInterval(uint16_t seconds)
{
    if (seconds != 0U && (seconds < MinimumProbeSeconds || seconds > MaximumProbeSeconds))
    {
        return false;
    }
    _probeIntervalMs = (uint32_t)seconds * 1000U;
    return true;
}

uint32_t NivaloSessionMonitor::confirmWindowMs() const
{
    return (_probeIntervalMs != 0U ? _probeIntervalMs : KeepaliveMs) + AnswerAllowanceMs;
}

void NivaloSessionMonitor::update(bool connected, uint32_t boot, uint32_t connection, bool utcValid, int64_t utcMs,
                                  int64_t monotonicMs, int64_t lastInboundMs)
{
    if (!connected)
    {
        _session.established = false;
        return;
    }
    if (!_session.established || boot != _session.boot || connection != _session.connection)
    {
        _session.established = true;
        _session.boot = boot;
        _session.connection = connection;
        // A session established without a valid clock (not possible today: no connection is
        // opened without one) is never later than a command: nothing counts as issued after it.
        _session.establishedAtUtcMs = utcValid ? utcMs : INT64_MAX;
        _session.establishedAtMonotonicMs = monotonicMs;
        // The CONNACK that established it came from the broker.
        _lastInboundMs = monotonicMs;
        _lastProbeMs = monotonicMs;
    }
    if (lastInboundMs > _lastInboundMs)
    {
        _lastInboundMs = lastInboundMs;
    }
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
        const int64_t silent = monotonicMs > _lastInboundMs ? monotonicMs - _lastInboundMs : 0;
        session.brokerSilentMs = silent > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)silent;
        session.confirmed = silent < (int64_t)session.confirmWindowMs;
    }
    return session;
}

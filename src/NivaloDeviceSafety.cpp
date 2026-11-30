// Safe actuators: what an application that drives physical outputs can know about the command it
// runs, the MQTT session and OTA progress. Nothing here changes what the device sends, stores or
// decides, except the optional broker probe (probeBroker) and a handler's own ACK message.

#include "NivaloDevice.h"

bool NivaloDevice::functionContext(NivaloFunctionContext *context) const
{
    return _invocation.context(_executor.activeToken(), context);
}

bool NivaloDevice::setFunctionMessage(const char *message)
{
    return _invocation.setMessage(_executor.activeToken(), message);
}

NivaloSession NivaloDevice::session()
{
    if (!(_sessionReady && _connection.connected()))
    {
        _sessionMonitor.markLost();
    }
    _sessionMonitor.noteInbound(_connection.lastInboundMs());
    return _sessionMonitor.snapshot(monotonicUs() / 1000LL);
}

bool NivaloDevice::probeBroker(uint16_t intervalSeconds)
{
    return _sessionMonitor.setProbeInterval(intervalSeconds);
}

bool NivaloDevice::utcNowMs(int64_t *utcMs) const
{
    const NivaloClockReading reading = _clock.read(monotonicUs());
    if (!reading.valid || utcMs == NULL)
    {
        return false;
    }
    *utcMs = reading.utcMs;
    return true;
}

void NivaloDevice::onOta(NivaloOtaHook hook, void *context)
{
    _otaHook = hook;
    _otaHookContext = context;
}

void NivaloDevice::serviceSession()
{
    // After serviceConnection(): a connection that is up here has its birth published, since
    // onConnected() drops it when the birth fails. Downlinks of this pass are handled after it.
    const int64_t now = monotonicUs();
    const NivaloClockReading reading = _clock.read(now);
    const int64_t nowMs = now / 1000LL;
    _sessionMonitor.update(_sessionReady && _connection.connected(), _epoch.boot, _epoch.connection, reading.valid,
                           reading.utcMs, nowMs, _connection.lastInboundMs());
    if (_sessionMonitor.probeDue(nowMs))
    {
        // Counted as sent either way, so a failing write is not retried on every pass.
        feedWatchdog();
        (void)_connection.sendPing();
        _sessionMonitor.probeSent(nowMs);
    }
}

void NivaloDevice::Platform::otaPhase(NivaloOtaPhase phase)
{
    if (_device._otaHook != NULL)
    {
        _device._otaHook(_device._otaHookContext, phase);
    }
}

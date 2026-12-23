// Safe actuators: what an application that drives physical outputs can know about the command it
// runs, the MQTT session and OTA progress. Nothing here changes what the device sends, stores or
// decides, except the optional broker probe (probeBroker) and a handler's own ACK message.

#include "NivaloDevice.h"

bool NivaloDevice::functionContext(NivaloFunctionContext *context) const
{
    return _invocation.context(_executor.activeToken(), context);
}

NivaloSession NivaloDevice::session()
{
    if (!(_sessionReady && _connection.connected()))
    {
        _sessionMonitor.markLost();
    }
    _sessionMonitor.noteInbound(_connection.lastInboundMs());
    _sessionMonitor.noteSubscribed(_connection.subscribedAtMs());
    return _sessionMonitor.snapshot(monotonicUs() / 1000LL);
}

bool NivaloDevice::probeBroker(uint16_t intervalSeconds)
{
    return _sessionMonitor.setProbeInterval(intervalSeconds);
}

bool NivaloDevice::utcNowMs(int64_t *utcMs) const
{
    const NivaloClockReading reading = nivaloReadSystemClock();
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
    const NivaloClockReading reading = nivaloReadSystemClock();
    const int64_t nowMs = reading.monotonicUs / 1000LL;
    _sessionMonitor.update(_sessionReady && _connection.connected(), _epoch.boot, _epoch.connection, reading.valid,
                           reading.utcMs, nowMs, _connection.lastInboundMs(), _connection.subscribedAtMs());
    if (_sessionMonitor.probeDue(nowMs))
    {
        // Counted as sent either way, so a failing write is not retried on every pass.
        feedWatchdog();
        (void)_connection.sendPing();
        _sessionMonitor.probeSent(nowMs);
    }
}

namespace
{
// The service while it waits for the sketch to hear an OTA phase (NivaloHandoff::handOffPhase()):
// inside the executor's OTA step, as during a download.
class OtaPhaseWait : public NivaloHandoffWait
{
public:
    OtaPhaseWait(NivaloExecutor &executor, void (*serve)(void *context, bool session), void *context)
        : _executor(executor), _serve(serve), _context(context)
    {
    }
    bool permitted() override { return _executor.deadlinePermits(); }
    void service(NivaloOtaPhase phase) override
    {
        // STARTING: the session, presence and duplicate answers, as a download keeps them.
        // RESTARTING: only the watchdog, since a reconnect could hold the restart. Then the sketch's
        // task gets the CPU (the C3 and C6 have one core).
        if (millis() - _lastServiceMs >= ServiceIntervalMs)
        {
            _serve(_context, phase == NIVALO_OTA_PHASE_STARTING);
            _lastServiceMs = millis();
        }
        delay(5);
    }
    uint32_t nowMs() override { return millis(); }

private:
    static constexpr unsigned long ServiceIntervalMs = 250UL;
    NivaloExecutor &_executor;
    void (*_serve)(void *context, bool session);
    void *_context;
    unsigned long _lastServiceMs = 0UL;
};
} // namespace

bool NivaloDevice::Platform::otaPhase(NivaloOtaPhase phase)
{
    if (_device._handoff != NULL)
    {
        // The starter API: the sketch's OTA callback runs on its own task, in order
        // (NivaloHandoff::handOffPhase()). The executor is busy with the job for STARTING and
        // RESTARTING, so the wait's service answers duplicates without starting anything; FAILED
        // comes after the job has ended and is not waited for.
        OtaPhaseWait wait(
            _device._executor,
            [](void *context, bool session) {
                NivaloDevice &device = *static_cast<NivaloDevice *>(context);
                if (session)
                    device.serviceWhileBusy();
                else
                    device.feedWatchdog();
            },
            &_device);
        return _device._handoff->handOffPhase(phase, wait);
    }
    if (_device._otaHook != NULL)
    {
        _device._otaHook(_device._otaHookContext, phase);
    }
    return true;
}

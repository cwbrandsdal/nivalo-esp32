#ifndef NIVALO_SERVICE_POLICY_H
#define NIVALO_SERVICE_POLICY_H

// When the Nivalo service task (Nivalo.cpp) starts its device, and when it restarts the board
// instead. Without Arduino, so the host tests run it.
//
// - The device starts once provisioning is ready, and at most once per boot: a running device is
//   never started again.
// - A start that failed for a temporary reason (out of memory, a storage error) is tried again
//   RetryMs after the previous attempt began (wrap-safe). A permanent failure is tried again only
//   after provisioning has left ready, and so changed something, and RetryMs have passed; or after
//   a restart.
// - Once the device runs, provisioning's credentials must keep its MQTT identity. When they stop
//   (USB provisioning stored new credentials), the board restarts at once: the device runs no
//   further pass under credentials that are no longer the stored ones, and nothing queued under
//   them survives. The device cannot begin again under another identity: its journal, boot epoch
//   and OTA floor are loaded by begin(). A Wi-Fi change keeps the identity, and the device keeps
//   running.

#include <stdint.h>

class NivaloServicePolicy
{
public:
    static const uint32_t RetryMs = 30000U;

    enum Action
    {
        WAIT,
        START_DEVICE,
        RESTART_BOARD
    };

    // Once per service pass, after provisioning's loop. sameIdentity: provisioning's credentials
    // hold the identity the device runs with (read only while it runs).
    Action next(bool provisioningReady, bool sameIdentity, uint32_t nowMs)
    {
        if (_running) return sameIdentity ? WAIT : RESTART_BOARD;
        if (!provisioningReady)
        {
            _abandoned = false;
            return WAIT;
        }
        if (_abandoned || (_attempted && static_cast<uint32_t>(nowMs - _attemptedAt) < RetryMs)) return WAIT;
        return START_DEVICE;
    }

    // How the start that next() asked for ended. attemptedAt: when it began.
    void started(bool ok, bool permanent, uint32_t attemptedAt)
    {
        _attempted = true;
        _attemptedAt = attemptedAt;
        _running = ok;
        _abandoned = !ok && permanent;
    }

    bool running() const { return _running; }

private:
    bool _running = false;
    bool _attempted = false;
    bool _abandoned = false;
    uint32_t _attemptedAt = 0U;
};

#endif

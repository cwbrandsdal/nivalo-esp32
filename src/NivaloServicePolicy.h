#ifndef NIVALO_SERVICE_POLICY_H
#define NIVALO_SERVICE_POLICY_H

// When the Nivalo service task (Nivalo.cpp) starts its device, when it restarts the board instead,
// and what counts as the device's identity. Without Arduino, so the host tests run it.
//
// - The device starts once provisioning is ready, and at most once per boot: a running device is
//   never started again.
// - A start that failed for a temporary reason (out of memory, a storage error) is tried again
//   RetryMs after the previous attempt began (wrap-safe). A permanent failure is tried again only
//   once provisioning holds another identity than the failed start used (and RetryMs have
//   passed), or after a restart. A Wi-Fi outage alone changes nothing.
// - Once the device runs, provisioning's credentials must keep its MQTT identity. When they stop,
//   the board restarts at once: the device runs no further pass under credentials that are no
//   longer the stored ones, and nothing queued under them survives. The device cannot begin again
//   under another identity: its journal, boot epoch and OTA floor are loaded by begin(). A Wi-Fi
//   change keeps the identity, and the device keeps running.
// - Once USB provisioning has written the stored credentials, finished or not, the board
//   restarts, running or not: the stored ones may no longer be provisioning's (a transaction that
//   failed after switching them keeps the old ones in RAM), and only a restart reads them back,
//   finishing or retrying an unfinished transaction.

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
    // hold the identity of the last start (the running device's, or the one that failed).
    // storedCredentialsChanged: NivaloProvisioning::storedCredentialsChanged().
    Action next(bool provisioningReady, bool sameIdentity, bool storedCredentialsChanged, uint32_t nowMs)
    {
        if (storedCredentialsChanged) return RESTART_BOARD;
        if (_running) return sameIdentity ? WAIT : RESTART_BOARD;
        if (!provisioningReady || (_abandoned && sameIdentity)) return WAIT;
        if (_attempted && static_cast<uint32_t>(nowMs - _attemptedAt) < RetryMs) return WAIT;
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

    // The MQTT identity a device runs with: device ID, broker, client ID, username, password and
    // CA. A Wi-Fi change keeps it; USB provisioning can replace it. Credentials:
    // NivaloRuntimeCredentials.
    template <typename Credentials>
    static bool sameIdentity(const Credentials &a, const Credentials &b)
    {
        return a.deviceId == b.deviceId && a.mqttHost == b.mqttHost && a.mqttPort == b.mqttPort &&
               a.mqttClientId == b.mqttClientId && a.mqttUsername == b.mqttUsername &&
               a.mqttPassword == b.mqttPassword && a.mqttCaCertificate == b.mqttCaCertificate;
    }

    // to = from's MQTT identity and nothing else (no Wi-Fi, proof key or claim receipt). False
    // when a copy could not be allocated (Arduino leaves that String empty).
    template <typename Credentials>
    static bool copyIdentity(const Credentials &from, Credentials &to)
    {
        to = Credentials();
        to.deviceId = from.deviceId;
        to.mqttHost = from.mqttHost;
        to.mqttPort = from.mqttPort;
        to.mqttClientId = from.mqttClientId;
        to.mqttUsername = from.mqttUsername;
        to.mqttPassword = from.mqttPassword;
        to.mqttCaCertificate = from.mqttCaCertificate;
        return sameIdentity(from, to);
    }

private:
    bool _running = false;
    bool _attempted = false;
    bool _abandoned = false;
    uint32_t _attemptedAt = 0U;
};

#endif

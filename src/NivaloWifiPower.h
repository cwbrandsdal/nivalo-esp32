#ifndef NIVALO_WIFI_POWER_H
#define NIVALO_WIFI_POWER_H

// The station's transmit power (#120); the policy has no Arduino, so the host tests run it.
//
// Some boards can't send at the radio's full power. An Unexpected Maker ProS3 on a network other boards
// joined from the same desk did, at 19.5 dBm, what needs only short, slow frames (probe, authentication,
// association, mostly DHCP and DNS), and then lost the rest: joins that got no address, handshakes that
// timed out, and every TLS handshake with Nivalo. At 17, 15 and 11 dBm all of it worked. So the SDK lowers
// the power a step after a failure that points at it:
// - a join the access point heard and then lost: it associated but got no address, or the network
//   dropped it during or after the handshake (reasons 15, 204 and 39);
// - a connection to Nivalo that failed in the network while the station had an address: the claim's
//   HTTPS, its broker probe, or (ConnectFailuresPerStep in a row) the device's MQTT.
// A join the access point never heard (a network out of range, or down) never lowers it: it goes back to
// the join's base, full power for a claim and the board's own step otherwise, and from a lowered base to
// full power for one try (range comes first), the board's step unchanged.
//
// The steps go round: after the lowest comes full power again, so a step an outage caused is undone by
// later failures. A claim starts at full power, and the step its exchange and broker probe succeeded at
// becomes the board's (kept in NVS). A claimed board starts every boot there; its own failures move it
// for that boot only. No step goes above the radio's maximum before the SDK first lowered it (the
// default, or a sketch's own setting), and the setup access point runs at that maximum.

#include <stddef.h>
#include <stdint.h>

namespace NivaloWifiPower
{
// esp_wifi_set_max_tx_power()'s units (0.25 dBm): 20 dBm (the radio's default maximum), then 15, 11 and
// 8.5 dBm.
static const int8_t StepQuarterDbm[] = {80, 60, 44, 34};
static const char *const StepText[] = {"20", "15", "11", "8.5"};
static const uint8_t Steps = sizeof(StepQuarterDbm) / sizeof(StepQuarterDbm[0]);
// A running device's MQTT connects that fail in the network, in a row, before the next step: one alone
// may be the network's.
static const uint8_t ConnectFailuresPerStep = 2U;

// ESP-IDF 4.4's disconnect reasons that come after the access point heard the board: the 4-way and
// group handshakes that follow the association, and the access point's own timeout.
inline bool lostAfterAssociation(uint8_t reason)
{
    return reason == 15U /* 4WAY_HANDSHAKE_TIMEOUT */ || reason == 204U /* HANDSHAKE_TIMEOUT */ ||
           reason == 39U /* TIMEOUT */;
}

// Whether a join that ended without a connection points at the power: it associated (and got no address),
// or it ended with one of those reasons (0: none).
inline bool joinPointsAtPower(bool associated, uint8_t reason)
{
    return associated || lostAfterAssociation(reason);
}

inline const char *describe(uint8_t step) { return step < Steps ? StepText[step] : "?"; }

class Policy
{
public:
    // stored: the board's step, from NVS (anything else is full power).
    void begin(uint8_t stored)
    {
        _stored = stored < Steps ? stored : 0U;
        _base = _stored;
        _step = _stored;
        _failures = 0U;
    }
    uint8_t step() const { return _step; }
    uint8_t stored() const { return _stored; }
    // A claim's join: full power. A lower step is the claim's to find, for this board on this network.
    void startClaim()
    {
        _base = 0U;
        _step = 0U;
        _failures = 0U;
    }
    // Any other join: the board's own step.
    void startStored()
    {
        _base = _stored;
        _step = _stored;
        _failures = 0U;
    }
    // A failure less power may cure. The step moves after perStep (at least 1) in a row; returns whether
    // it moved.
    bool failed(uint8_t perStep)
    {
        if (++_failures < perStep) return false;
        _failures = 0U;
        _step = (uint8_t)((_step + 1U) % Steps);
        return true;
    }
    // A join the access point never heard: from a lowered step back to the join's base, and from a lowered
    // base to full power for one try (the next goes back to the base). Returns whether the step moved.
    bool unheard()
    {
        _failures = 0U;
        const uint8_t next = _step != _base ? _base : 0U;
        if (next == _step) return false;
        _step = next;
        return true;
    }
    // A connection the network carried (or a refusal it carried), or a failure that says nothing about the
    // power (the station was down): the failures in a row start over.
    void clearStreak() { _failures = 0U; }
    // A claim succeeded at this step: it becomes the board's. Returns whether the stored step changed.
    bool keep()
    {
        _failures = 0U;
        _base = _step;
        if (_step == _stored) return false;
        _stored = _step;
        return true;
    }

private:
    uint8_t _stored = 0U;
    // The current join's base: full power for a claim, the board's step otherwise.
    uint8_t _base = 0U;
    uint8_t _step = 0U;
    uint8_t _failures = 0U;
};
} // namespace NivaloWifiPower

#if defined(ARDUINO)
// The radio's one policy, shared by provisioning and the device, which run on one task.
NivaloWifiPower::Policy &nivaloWifiPower();
// Reads the board's step from NVS, once per boot (later calls do nothing). Call once NVS is up.
void nivaloWifiPowerLoad();
// Sets the radio's maximum transmit power to the policy's step: after every WiFi.begin() and every change of
// step. The first lower step records the radio's maximum then (the default, or a sketch's own), which no
// step exceeds and full power restores; until then nothing is set.
void nivaloWifiPowerApply();
// The radio back at that maximum, the policy's step unchanged (the setup access point, which shares the
// radio, between the station's attempts); the next nivaloWifiPowerApply() sets the step again.
void nivaloWifiPowerFull();
// Writes the policy's stored step to NVS; false when it couldn't.
bool nivaloWifiPowerSave();
#endif

#endif

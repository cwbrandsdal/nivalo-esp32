#ifndef NIVALO_WIFI_POWER_H
#define NIVALO_WIFI_POWER_H

// The station's transmit power (#120); the policy has no Arduino code, so the host tests run it.
//
// Some boards can't send at the radio's full power. An Unexpected Maker ProS3 on a network other boards
// joined from the same desk did, at 19.5 dBm, what needs only short, slow frames (probe, authentication,
// association, mostly DHCP and DNS), and then lost the rest: joins that got no address, handshakes that
// timed out, and every TLS handshake with Nivalo. At 17, 15 and 11 dBm all of it worked. So the SDK
// searches the steps (20, 15, 11 and 8.5 dBm) when connections fail:
// - a failure that points at too much power moves to the next lower step not yet tried: a join the access
//   point heard and then lost (it associated but got no address, or the network dropped it during or
//   after the handshake: reasons 15, 204 and 39), or a connection to Nivalo that got no answer at all
//   while the station had an address (the claim's HTTPS, its broker probe, or ConnectFailuresPerStep of
//   the device's MQTT connects in a row);
// - a join the access point never heard (out of range, or down) moves to the nearest higher step not yet
//   tried, else back to the join's base (full power for a claim, the board's own step otherwise): range comes
//   first, and less power never helps a join that wasn't heard.
// No step is tried twice in a direction before the others there; once none is left, the search starts over
// from where it is. A connection that works ends the search.
//
// A claim starts at full power, and the step its exchange and broker probe succeeded at becomes the
// board's (kept in NVS). A claimed board starts every boot there; its own failures move it for that boot
// only.
//
// The SDK leaves the power alone when something else sets it: the radio's maximum was already below
// SketchCapBelow when the SDK first looked (a sketch's WiFi.setTxPower()), or it changed since the SDK set
// it. Only a provisioning that owns the station's joins adapts it (nivaloWifiPowerLoad()).

#include <stddef.h>
#include <stdint.h>

namespace NivaloWifiPower
{
// esp_wifi_set_max_tx_power()'s units (0.25 dBm): 20 dBm (the radio's default maximum), then 15, 11 and
// 8.5 dBm.
static const int8_t StepQuarterDbm[] = {80, 60, 44, 34};
static const char *const StepText[] = {"20", "15", "11", "8.5"};
static const uint8_t Steps = sizeof(StepQuarterDbm) / sizeof(StepQuarterDbm[0]);
// The radio's default maximum reads 78 or 80; anything below 19 dBm was set by the sketch.
static const int8_t SketchCapBelow = 76;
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

// Whether a join that ended without a connection points at too much power: it associated (and got no
// address), or it ended with one of those reasons (0: none).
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
        start(_stored);
    }
    uint8_t base() const { return _base; }
    uint8_t step() const { return _step; }
    uint8_t stored() const { return _stored; }
    // A claim's join: full power. A lower step is the claim's to find, for this board on this network.
    void startClaim() { start(0U); }
    // Any other join: the board's own step.
    void startStored() { start(_stored); }
    // A failure that points at too much power. After perStep (at least 1) in a row, the next lower step not
    // yet tried (wrapping to full power); returns whether the step moved.
    bool failed(uint8_t perStep)
    {
        if (++_failures < perStep) return false;
        _failures = 0U;
        return moveTo(next(true));
    }
    // A join the access point never heard: the nearest higher step not yet tried, else back to the join's base.
    // Returns whether the step moved.
    bool unheard()
    {
        _failures = 0U;
        return moveTo(next(false));
    }
    // A failure that says nothing about the power (a refusal the network carried, the station down): the
    // failures in a row start over.
    void clearStreak() { _failures = 0U; }
    // A connection worked at this step: the search is over, and the next failure starts a new one here.
    void connected()
    {
        _failures = 0U;
        _tried = stepMask(_step);
    }
    // Whether a lower step is left to try in this search.
    bool lowerUntried() const
    {
        for (uint8_t step = (uint8_t)(_step + 1U); step < Steps; ++step)
            if (untried(step)) return true;
        return false;
    }
    // A claim succeeded at this step: it becomes the board's. Returns whether the stored step changed.
    bool keep()
    {
        connected();
        _base = _step;
        if (_step == _stored) return false;
        _stored = _step;
        return true;
    }

private:
    static uint8_t stepMask(uint8_t step) { return (uint8_t)(1U << step); }
    void start(uint8_t step)
    {
        _base = step;
        _step = step;
        _failures = 0U;
        _tried = stepMask(step);
    }
    bool untried(uint8_t step) const { return (_tried & stepMask(step)) == 0U; }
    // Lower: the next lower step not yet tried, wrapping to full power. Higher: the nearest higher step not yet
    // tried, else the join's base (it may have failed only while the access point was down); never below it,
    // since less power doesn't help a join that wasn't heard. Nothing left: a new search from here.
    uint8_t next(bool lower)
    {
        for (uint8_t round = 0U; round < 2U; ++round)
        {
            if (lower)
            {
                for (uint8_t offset = 1U; offset < Steps; ++offset)
                {
                    const uint8_t step = (uint8_t)((_step + offset) % Steps);
                    if (untried(step)) return step;
                }
            }
            else
            {
                for (uint8_t step = _step; step-- > 0U;)
                    if (untried(step)) return step;
                if (_base != _step) return _base;
            }
            _tried = stepMask(_step);
        }
        return _step;
    }
    bool moveTo(uint8_t step)
    {
        if (step == _step) return false;
        _step = step;
        _tried = (uint8_t)(_tried | stepMask(step));
        return true;
    }

    uint8_t _stored = 0U;
    // The current join's base: full power for a claim, the board's step otherwise.
    uint8_t _base = 0U;
    uint8_t _step = 0U;
    uint8_t _failures = 0U;
    // The steps this search has tried (bit n: step n).
    uint8_t _tried = 1U;
};
} // namespace NivaloWifiPower

#if defined(ARDUINO)
// The radio's one policy, shared by provisioning and the device, which run on one task.
NivaloWifiPower::Policy &nivaloWifiPower();
// Reads the board's step from NVS, once per boot (later calls do nothing). Provisioning calls it once NVS
// is up: from then on it owns the station's joins, and the power adapts.
void nivaloWifiPowerLoad();
// Whether the power adapts: provisioning owns the station, and nothing else set the radio's maximum (reads
// the radio once it has started).
bool nivaloWifiPowerManaged();
// Sets the radio's maximum transmit power to the policy's step: after every WiFi.begin() and every change of
// step. The first change records the radio's maximum then, which full power restores; until then nothing is
// set.
void nivaloWifiPowerApply();
// The radio back at that maximum, the policy's step unchanged (the setup access point, which shares the
// radio, between the station's attempts); the next nivaloWifiPowerApply() sets the step again.
void nivaloWifiPowerFull();
// Writes the policy's stored step to NVS; false when it couldn't.
bool nivaloWifiPowerSave();
#endif

#endif

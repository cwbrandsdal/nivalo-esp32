#ifndef NIVALO_CLAIM_WIFI_H
#define NIVALO_CLAIM_WIFI_H

// How a claim joins Wi-Fi (#115), without Arduino so the host tests run it. One WiFi.begin() decided
// a claim before: a single failed association (a 4-way handshake timeout) refused it although the
// network and password were right.
//
// - The SDK owns the claim's retries: Arduino's auto-reconnect is off while a claim joins, so only
//   the core's one retry per boot (its first disconnect, whatever the reason) runs beside them.
// - A claim gets a window (WindowMs) of attempts. An attempt ends:
//   - SettleMs after a disconnect the SDK didn't cause, unless the station associated again meanwhile
//     (the core's own retry);
//   - DhcpMs after an association that got no address (Arduino reports "connected" only with one);
//   - after AttemptMs without either; or as soon as the window has passed.
//   The next one starts at once (NivaloProvisioning: WiFi.disconnect() and WiFi.begin() with the
//   claim's own network and password).
// - Each ended attempt is classified by the ESP-IDF disconnect reason it ended with (classify()).
// - The claim gives up early when the reasons agree: NotFoundInARow attempts in a row that didn't see
//   the network, or RefusedInARow that the network refused (a wrong password reads as a 4-way or
//   handshake timeout, or an authentication failure). A single refusal never decides: a transient
//   handshake timeout happens with the right password too.
// - Once the window has passed, the last attempt's outcome is the reason.
// - An attempt the access point heard and then lost (it associated, or a handshake timed out) is followed
//   by one at a lower transmit power, and one it never heard by a higher one (NivaloWifiPower.h).

#include <stdint.h>

#include "NivaloCliReply.h"

namespace NivaloClaimWifi
{
static const uint32_t WindowMs = 45000UL;
static const uint32_t AttemptMs = 15000UL;
static const uint32_t SettleMs = 3000UL;
static const uint32_t DhcpMs = 10000UL;
static const uint8_t NotFoundInARow = 2U;
// A third handshake timeout with a lower transmit power still to try (NivaloWifiPower.h) gets one more attempt
// there first, once per join: the board may be losing its own frames. The refusal stands unless that attempt
// associates.
static const uint8_t RefusedInARow = 3U;

enum Outcome
{
    // The attempt ended without a reason (it timed out), or with one that says nothing more.
    FAILED,
    // The station saw no network of that name (WIFI_REASON_NO_AP_FOUND).
    NOT_FOUND,
    // The network refused the station: mostly a wrong password.
    REFUSED
};

// ESP-IDF 4.4's wifi_err_reason_t values this needs.
static const uint8_t ReasonAssocLeave = 8U;        // the station left: the SDK's or the core's own WiFi.disconnect()
static const uint8_t ReasonMicFailure = 14U;
static const uint8_t ReasonFourWayHandshakeTimeout = 15U;
static const uint8_t ReasonIeee8021xAuthFailed = 23U;
static const uint8_t ReasonNoApFound = 201U;
static const uint8_t ReasonAuthFail = 202U;
static const uint8_t ReasonHandshakeTimeout = 204U;

// A disconnect the station caused itself, which ends no attempt.
inline bool ownDisconnect(uint8_t reason) { return reason == ReasonAssocLeave; }

// What an attempt that ended with reason says (0: no reason, the attempt timed out).
inline Outcome classify(uint8_t reason)
{
    switch (reason)
    {
    case ReasonNoApFound:
        return NOT_FOUND;
    case ReasonMicFailure:
    case ReasonFourWayHandshakeTimeout:
    case ReasonIeee8021xAuthFailed:
    case ReasonAuthFail:
    case ReasonHandshakeTimeout:
        return REFUSED;
    default:
        return FAILED;
    }
}

// The claim failure an outcome means.
inline const char *failureFor(Outcome outcome)
{
    return outcome == NOT_FOUND ? NivaloClaimFailureWifiNotFound
           : outcome == REFUSED ? NivaloClaimFailureWifiRefused
                                : NivaloClaimFailureWifiFailed;
}

// The attempts of one claim's join, as they end.
class Attempts
{
public:
    void reset()
    {
        _last = FAILED;
        _inARow = 0U;
        _ended = 0U;
        _extraTry = false;
        _extended = false;
    }
    // An attempt ended with outcome. Returns the claim failure to give up with (a NivaloClaimFailure
    // reason), or NULL to start the next attempt. windowPassed: the claim's Wi-Fi window is over.
    // powerLeft: it ended with a handshake timeout, and a lower transmit power is still to try.
    // associated: it associated (the network took the password).
    const char *ended(Outcome outcome, bool windowPassed, bool powerLeft = false, bool associated = false)
    {
        _inARow = _ended > 0U && outcome == _last ? (uint8_t)(_inARow < 255U ? _inARow + 1U : 255U) : 1U;
        _last = outcome;
        if (_ended < 255U) ++_ended;
        // The extra try at a lower power just ended: the refusal stands unless the network took the password
        // this time (however it ended otherwise, the window cutting it short included).
        if (_extraTry)
        {
            _extraTry = false;
            if (!associated) return NivaloClaimFailureWifiRefused;
        }
        if (outcome == NOT_FOUND && _inARow >= NotFoundInARow) return NivaloClaimFailureWifiNotFound;
        if (outcome == REFUSED && _inARow >= RefusedInARow)
        {
            // One extra try at a lower power per join: a second streak, or none left, is the refusal.
            if (_extended || !powerLeft || windowPassed) return NivaloClaimFailureWifiRefused;
            _extended = true;
            _extraTry = true;
        }
        return windowPassed ? failureFor(outcome) : NULL;
    }
    uint8_t endedCount() const { return _ended; }

private:
    Outcome _last = FAILED;
    uint8_t _inARow = 0U;
    uint8_t _ended = 0U;
    // This join's refusal streak got its extra try (_extended); the next attempt to end is that try (_extraTry).
    bool _extraTry = false;
    bool _extended = false;
};

// What one attempt has seen since it began (all times millis()).
struct Attempt
{
    uint32_t begunAtMs = 0U;
    // The last disconnect the SDK didn't cause, and its reason.
    bool disconnected = false;
    uint32_t disconnectAtMs = 0U;
    uint8_t reason = 0U;
    // An association after the last disconnect (the station waits for an address).
    bool associated = false;
    uint32_t associatedAtMs = 0U;
    // Any association in this attempt, whatever followed (NivaloWifiPower.h: the access point heard the board).
    bool associatedOnce = false;

    void begin(uint32_t nowMs)
    {
        *this = Attempt();
        begunAtMs = nowMs;
    }
    void disconnect(uint32_t nowMs, uint8_t why)
    {
        if (ownDisconnect(why)) return;
        disconnected = true;
        disconnectAtMs = nowMs;
        reason = why;
        associated = false;
    }
    void associate(uint32_t nowMs)
    {
        associated = true;
        associatedOnce = true;
        associatedAtMs = nowMs;
    }
    // Whether the attempt has ended at nowMs (the station isn't connected with an address).
    bool ended(uint32_t nowMs) const
    {
        if (associated) return (uint32_t)(nowMs - associatedAtMs) >= DhcpMs;
        if (disconnected) return (uint32_t)(nowMs - disconnectAtMs) >= SettleMs;
        return (uint32_t)(nowMs - begunAtMs) >= AttemptMs;
    }
    // How it ended: by its last disconnect's reason, or a timeout (an association without an address too).
    Outcome outcome() const { return associated || !disconnected ? FAILED : classify(reason); }
};
} // namespace NivaloClaimWifi

#endif

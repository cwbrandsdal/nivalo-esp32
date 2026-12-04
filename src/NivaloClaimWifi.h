#ifndef NIVALO_CLAIM_WIFI_H
#define NIVALO_CLAIM_WIFI_H

// How a claim joins Wi-Fi (#115), without Arduino so the host tests run it. One WiFi.begin() decided
// a claim before: a single failed association (a 4-way handshake timeout, which Arduino-ESP32 2.0.17
// doesn't retry by itself) refused it although the network and password were right.
//
// - A claim gets a window (WindowMs) of attempts. An attempt ends when the station reported a
//   disconnect and hasn't connected SettleMs later, or after AttemptMs without a connection; the
//   next one starts at once (NivaloProvisioning does WiFi.disconnect() and WiFi.begin()).
// - Each ended attempt is classified by the ESP-IDF disconnect reason it ended with (classify()).
// - The claim gives up early when the reasons agree: NotFoundInARow attempts in a row that didn't see
//   the network, or RefusedInARow that the network refused (a wrong password reads as a 4-way or
//   handshake timeout, or an authentication failure). A single refusal never decides: a transient
//   handshake timeout happens with the right password too.
// - Once the window has passed, the last attempt's outcome is the reason.

#include <stdint.h>

#include "NivaloCliReply.h"

namespace NivaloClaimWifi
{
// The window of attempts, one attempt's limit, and how long after a disconnect an attempt counts as
// ended (Arduino's own reconnect may still be running for a moment).
static const uint32_t WindowMs = 45000UL;
static const uint32_t AttemptMs = 15000UL;
static const uint32_t SettleMs = 2000UL;
static const uint8_t NotFoundInARow = 2U;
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
static const uint8_t ReasonAssocLeave = 8U;        // the station left: the SDK's own WiFi.disconnect()
static const uint8_t ReasonMicFailure = 14U;
static const uint8_t ReasonFourWayHandshakeTimeout = 15U;
static const uint8_t ReasonIeee8021xAuthFailed = 23U;
static const uint8_t ReasonNoApFound = 201U;
static const uint8_t ReasonAuthFail = 202U;
static const uint8_t ReasonHandshakeTimeout = 204U;

// A disconnect the SDK caused itself, which ends no attempt.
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
    }
    // An attempt ended with outcome. Returns the claim failure to give up with (a NivaloClaimFailure
    // reason), or NULL to start the next attempt. windowPassed: the claim's Wi-Fi window is over.
    const char *ended(Outcome outcome, bool windowPassed)
    {
        _inARow = _ended > 0U && outcome == _last ? (uint8_t)(_inARow < 255U ? _inARow + 1U : 255U) : 1U;
        _last = outcome;
        if (_ended < 255U) ++_ended;
        if (outcome == NOT_FOUND && _inARow >= NotFoundInARow) return NivaloClaimFailureWifiNotFound;
        if (outcome == REFUSED && _inARow >= RefusedInARow) return NivaloClaimFailureWifiRefused;
        return windowPassed ? failureFor(outcome) : NULL;
    }
    uint8_t endedCount() const { return _ended; }

private:
    Outcome _last = FAILED;
    uint8_t _inARow = 0U;
    uint8_t _ended = 0U;
};

// Whether the attempt that began at begunAtMs has ended at nowMs: the station reported a disconnect
// (disconnectAtMs, with a reason that isn't the SDK's own) and hasn't connected SettleMs later, or
// AttemptMs passed. disconnected: such a disconnect arrived since the attempt began.
inline bool attemptEnded(uint32_t nowMs, uint32_t begunAtMs, bool disconnected, uint32_t disconnectAtMs)
{
    if (disconnected && (uint32_t)(nowMs - disconnectAtMs) >= SettleMs) return true;
    return (uint32_t)(nowMs - begunAtMs) >= AttemptMs;
}
} // namespace NivaloClaimWifi

#endif

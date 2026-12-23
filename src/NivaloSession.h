#ifndef NIVALO_SESSION_H
#define NIVALO_SESSION_H

// The MQTT session as the broker confirmed it, for applications that must know whether they can
// still be controlled (NivaloDevice::session()). Arduino-free; the host tests drive it directly.

#include <stddef.h>
#include <stdint.h>

#include "NivaloWire.h"

struct NivaloSession
{
    // This connection's CONNACK arrived, both downlink subscriptions were written and the birth
    // was published.
    bool established = false;
    // Established, and a complete packet from the broker (the CONNACK, a downlink, a PINGRESP)
    // arrived within confirmWindowMs.
    bool confirmed = false;
    // Session epoch (section 8.1) of the current session, or of the last one once it is lost.
    uint32_t boot = 0U;
    uint32_t connection = 0U;
    // When this session was established: trusted UTC (Unix ms, the clock of section 9; INT64_MAX
    // if that clock was not valid then) and the monotonic timer (ms since boot). 0 before the
    // first session.
    int64_t establishedAtUtcMs = 0;
    int64_t establishedAtMonotonicMs = 0;
    // Since the last complete packet from the broker; 0 while not established.
    uint32_t brokerSilentMs = 0U;
    // Silence beyond this ends confirmed: the broker probe interval plus the answer allowance, or
    // without probing PubSubClient's own keepalive ping (60 s) plus the allowance.
    uint32_t confirmWindowMs = 0U;
    // While confirmed: since when (monotonic ms) the broker has been heard without a gap of
    // confirmWindowMs or more (the CONNACK, or the first packet after such a gap), and for how
    // long. 0 while not confirmed. A re-arm delay counts from here (README, "Safe actuators").
    int64_t confirmedSinceMonotonicMs = 0;
    uint32_t confirmedForMs = 0U;
    // When the broker acknowledged both subscriptions of this session (its second SUBACK,
    // monotonic ms); 0 before. No command published before this can reach this session.
    int64_t subscribedAtMonotonicMs = 0;
};

class NivaloSessionMonitor
{
public:
    static constexpr uint32_t KeepaliveMs = 60000U;
    // Time allowed for the broker to answer a ping over TLS.
    static constexpr uint32_t AnswerAllowanceMs = 10000U;
    static constexpr uint16_t MinimumProbeSeconds = 5U;
    static constexpr uint16_t MaximumProbeSeconds = 55U;

    // 0 turns probing off; otherwise MinimumProbeSeconds-MaximumProbeSeconds. False (and nothing
    // changes) for anything else. A change never extends the current confirmation: a longer window
    // applies from the next packet, a shorter one at once.
    bool setProbeInterval(uint16_t seconds);
    uint32_t probeIntervalMs() const { return _probeIntervalMs; }
    uint32_t confirmWindowMs() const;

    // Every pass, after the connection was serviced. connected is the transport's MQTT state; a
    // session is established once connected is seen with an epoch it has not established yet
    // (the birth is published before this runs). utcMs is the trusted clock (section 9) when
    // utcValid; lastInboundMs is the monotonic time of the last complete packet from the broker
    // on this connection (its CONNACK at first), 0 before any.
    // subscribedAtMs is when both SUBACKs of this connection arrived, 0 before.
    void update(bool connected, uint32_t boot, uint32_t connection, bool utcValid, int64_t utcMs, int64_t monotonicMs,
                int64_t lastInboundMs, int64_t subscribedAtMs);
    // A disconnect or shutdown known before the next update(): not established from now on.
    void markLost() { _session.established = false; }
    // A later complete packet of the established session. Each packet confirms the session until
    // its time plus the window then in force; a packet that arrives after that deadline starts the
    // confirmation (and the unbroken contact a re-arm delay counts from) again. Nothing else ever
    // restores it.
    void noteInbound(int64_t lastInboundMs)
    {
        if (!_session.established || lastInboundMs <= _lastInboundMs)
        {
            return;
        }
        if (_confirmedUntilMs <= 0 || lastInboundMs >= _confirmedUntilMs)
        {
            _confirmedSinceMs = lastInboundMs;
        }
        _lastInboundMs = lastInboundMs;
        _confirmedUntilMs = lastInboundMs + (int64_t)confirmWindowMs();
    }
    // Both subscriptions of the established session were granted (SUBACK return codes below 0x80).
    void noteSubscribed(int64_t subscribedAtMs)
    {
        if (_session.established && _session.subscribedAtMonotonicMs == 0 && subscribedAtMs > 0)
        {
            _session.subscribedAtMonotonicMs = subscribedAtMs;
        }
    }
    // A PINGREQ is due: probing is on, the session is established, the broker has been silent for
    // the probe interval and no probe was sent within it.
    bool probeDue(int64_t monotonicMs) const;
    void probeSent(int64_t monotonicMs) { _lastProbeMs = monotonicMs; }

    NivaloSession snapshot(int64_t monotonicMs) const;

private:
    NivaloSession _session;
    int64_t _lastInboundMs = 0;
    int64_t _confirmedSinceMs = 0;
    // Confirmed while the monotonic time is below this; 0 before any packet of this session.
    int64_t _confirmedUntilMs = 0;
    int64_t _lastProbeMs = 0;
    bool _hasEstablished = false;
    uint32_t _probeIntervalMs = 0U;
};

// The poll and the welcome of one connection (specs/cloud-mqtt-v1.1.md section 18.2, v1.2). The welcome is
// the proof that the server accepted this connection: until one arrives the device uses no feature, and
// every repeat of the poll comes after the same birth again. Arduino-free; the host tests drive it.
struct NivaloWelcome;
class NivaloPoller
{
public:
    // A poll goes again, the same bytes, 2 s after it was sent, then 5 s, 10 s and every 30 s after that.
    enum Action
    {
        NOTHING = 0,
        // Open poll nextQ(): build it, send it, then opened().
        SEND_NEW,
        // The open poll again, then repeated(); while the connection has had no welcome, its birth first.
        REPEAT,
        REPEAT_WITH_BIRTH,
        // q would pass 4294967295: the device starts a new connection.
        RECONNECT
    };

    // A connection whose birth went out with offered (NivaloFeature bits): its polls number from 1, and
    // nothing agreed in an earlier connection counts. Its first poll is due at once.
    void start(const NivaloEpoch &epoch, uint8_t offered);
    // The connection ended: nothing is due and no welcome counts until the next start().
    void stop() { _active = false; }
    bool active() const { return _active; }
    const NivaloEpoch &epoch() const { return _epoch; }

    // A reason to poll again (section 18.2 step 4): at once when no poll is open, else after its answer.
    void ask() { _asked = true; }
    Action due(int64_t nowMs) const;
    uint32_t nextQ() const { return _q + 1U; }
    // The poll nextQ() was sent (or its send attempted) at nowMs: it is the open poll now.
    void opened(int64_t nowMs);
    void repeated(int64_t nowMs);

    // Counts welcome only for this connection's session and the open poll's q; it closes that poll and
    // says which features the connection uses (those the birth offered) and what work waits.
    bool take(const NivaloWelcome &welcome);
    bool open() const { return _open; }
    uint32_t q() const { return _q; }
    bool welcomed() const { return _active && _welcomed; }
    uint8_t features() const { return welcomed() ? _features : 0U; }
    uint8_t work() const { return _work; }

private:
    bool _active = false;
    NivaloEpoch _epoch;
    uint8_t _offered = 0U;
    uint32_t _q = 0U;
    bool _open = false;
    bool _asked = false;
    bool _welcomed = false;
    uint8_t _features = 0U;
    uint8_t _work = 0U;
    unsigned _repeats = 0U;
    int64_t _nextAtMs = 0;
};

#endif

#ifndef NIVALO_CONNECTION_H
#define NIVALO_CONNECTION_H

#include <Arduino.h>
#include <PubSubClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>

#include "NivaloActivityClient.h"
#include "NivaloMemory.h"
#include "NivaloReconnectPolicy.h"
#include "NivaloSessionEnvironment.h"

// Builds the Last Will for the CONNECT attempt about to be made (a fresh envelope with that
// attempt's session epoch) in a buffer the builder owns, valid until the attempt returns. NULL
// skips the attempt.
typedef const char *(*NivaloWillBuilder)(void *context);

// Bounds on one blocking connect, so it stays inside the loop's watchdog budget. DNS adds up to
// 15 s that the Arduino core does not let us shorten. The TLS handshake verifies Let's Encrypt's
// ECDSA chain (three P-384 signatures) in software: about 6 s on a C3 and 11 s on an ESP32-S2,
// whose 8 KB instruction cache keeps the maths slow (#112). 30 s at most; a watchdog shorter than
// that plus the rest of a connect gets less (nivaloTlsHandshakeTimeoutS()). The TCP connect, and each socket
// write and read after it, is the transports' connection timeout (setConnectionTimeout(), in milliseconds); a
// stream's own read timeout (Stream::setTimeout()) is another, left at its default.
static const uint32_t NivaloTcpConnectTimeoutMs = 5000U;
static const uint32_t NivaloTlsHandshakeTimeoutS = 30U;
static const uint16_t NivaloMqttSocketTimeoutS = 5U;
// What one connect or OTA request can block for besides its TLS handshake, estimated: DNS 15 s,
// TCP 5 s, an MQTT or HTTP answer 5-8 s, a request write 5 s, and some slack.
static const uint32_t NivaloConnectBesidesTlsS = 35U;

// The TLS handshake bound under a task watchdog of watchdogSeconds (0: none watches): what the
// watchdog leaves after the rest of a connect, up to NivaloTlsHandshakeTimeoutS. 15 s at the
// device's minimum watchdog (50 s), 25 s at its default (60 s), 30 s from 65 s on.
inline uint32_t nivaloTlsHandshakeTimeoutS(uint32_t watchdogSeconds)
{
    if (watchdogSeconds == 0U || watchdogSeconds >= NivaloConnectBesidesTlsS + NivaloTlsHandshakeTimeoutS)
        return NivaloTlsHandshakeTimeoutS;
    return watchdogSeconds > NivaloConnectBesidesTlsS + 1U ? watchdogSeconds - NivaloConnectBesidesTlsS : 1U;
}

class NivaloConnection
{
public:
    NivaloConnection();
    static const char *defaultCaCertificate();
    // handshakeTimeoutS: nivaloTlsHandshakeTimeoutS() of the loop's watchdog.
    void useTls(const char *caCertificate, uint32_t handshakeTimeoutS = NivaloTlsHandshakeTimeoutS);
    void usePlaintext();
    // The packet buffer, allocated before any state changes; false when it cannot be.
    bool reserve(uint16_t bufferBytes);
    // MQTT 3.1.1, clean session, keepalive 60 s, Last Will on availability (QoS 1, retained).
    // The downlink filters are subscribed at QoS 1 after CONNECT: commands, OTA and, when xDownTopic
    // isn't NULL, v1.2's x/down. False when a copy of the
    // settings could not be made, or when a staging or production build is given a broker that is
    // not its environment's exact endpoint (endpointRefused(); NivaloSessionEnvironment.h): this is
    // the one place every path to a broker goes through. A refused configure() leaves the
    // connection unconfigured, so service() connects nowhere.
    bool configure(const char *host, uint16_t port, const char *clientId,
                   const char *username, const char *password,
                   const char *commandsFilter, const char *otaFilter, const char *availabilityTopic,
                   NivaloWillBuilder willBuilder, void *willContext, const char *xDownTopic = NULL);
    // Keeps a connection up, or tries one when the retry policy says it is due. stationUp: the station can reach the
    // network (nivaloStationUp()). Without that nothing is tried, no name lookup either, and the back-off doesn't
    // grow. When the address comes back, the pause starts over (NivaloReconnectPolicy::restart()): the next try
    // goes out within a second.
    void service(unsigned long now, bool stationUp = true);
    // Whether service(now, stationUp) would try a connection now (after connected() was asked this pass). Only reads.
    bool attemptDue(unsigned long now, bool stationUp);
    // The station was without its network before the first service() (an outage at the start): that service counts as
    // the address coming back, so the first try waits restart()'s random delay, as after any outage. Boards a power cut
    // restarted together then don't all connect at once; a start without an outage still tries at once.
    void afterOutage() { _stationUp = false; }
    // The last configure() was refused because of its broker endpoint.
    bool endpointRefused() const { return _endpointRefused; }
    bool connected();
    bool publish(const char *topic, const char *payload, bool retained = false);
    // SUBSCRIBE to x/down again (QoS 1), for a connection that has had no welcome yet: a refusal of the
    // first one then doesn't last the connection. False when nothing was written.
    bool subscribeXDown();
    // Graceful: DISCONNECT, so the broker discards the Will.
    void disconnect();
    // Held: no new connection is made (an update's download, NivaloOtaDownload.h) until it is released, and the
    // packet buffer, which only a connection needs, is given back; the next connect makes it again first (an
    // attempt that can't fails, and the next one tries again).
    void hold(bool held);
    bool held() const { return _held; }
    // Closes the transport without DISCONNECT, so the broker publishes the Will.
    void drop();
    PubSubClient &client();
    // Monotonic ms since boot of the last complete packet from the broker on this connection
    // (CONNACK, downlinks, PINGRESP); 0 before its first.
    int64_t lastInboundMs() const { return _activity.lastPacketMs(); }
    // When the broker acknowledged both subscriptions of this connection (monotonic ms); 0 before.
    int64_t subscribedAtMs() const { return _activity.subscribedAtMs(); }
    // Writes an MQTT PINGREQ while connected (MQTT 3.1.1 lets a client ping at any time); the
    // broker's PINGRESP shows it is still there. False when nothing was written. A write that
    // sent only part of the packet would break the framing, so it closes the connection.
    bool sendPing();
    // True once after a CONNECT whose SUBSCRIBE packets were all written. PubSubClient cannot
    // observe SUBACK, so this is the profile's point for the birth (section 8.1).
    bool takeJustConnected();
    unsigned long nextAttemptAt() const;
    unsigned long currentBackoffMs() const;
    // Failed connect attempts so far (it changes once per failure), and why the last one failed:
    // a PubSubClient state, or one of the NivaloConnection* codes below.
    uint32_t failures() const { return _failures; }
    int lastFailure() const { return _lastFailure; }
    // The last failed connect's TLS error: an mbedTLS code (below -1) when TLS itself failed, else -1 or 0 (0 also
    // when the broker's name wasn't found: TLS wasn't tried).
    int lastTlsError() const { return _lastTlsError; }
    // The last failed connect ran out of memory in TLS (nivaloTlsShortOfMemory()), and what was free before it.
    bool lastFailedForMemory() const { return _lastFailedForMemory; }
    uint32_t freeBeforeLastTry() const { return _memoryWatch.freeBytes(); }
    // Plain words for a PubSubClient state or a NivaloConnection* code, for the serial console.
    static const char *describeState(int state);
    enum LocalFailure
    {
        // No Last Will could be built (no valid clock, or the boot counter could not advance).
        NoSessionMessage = 100,
        ConnectTooLarge = 101,
        SubscribeFailed = 102,
        NoBufferMemory = 103
    };

private:
    // tried: the connect itself was tried, so the TLS client's error is this try's.
    void fail(uint32_t now, int reason, bool tried = false);

    WiFiClient _plainClient;
    WiFiClientSecure _secureClient;
    PubSubClient _mqtt;
    NivaloReconnectPolicy _retryPolicy;
    String _host, _clientId, _username, _password, _commandsFilter, _otaFilter, _availabilityTopic, _xDownTopic;
    // The transport PubSubClient reads and writes through: the TLS or plain client, unchanged,
    // with the time of the last inbound byte.
    NivaloActivityClient _activity;
    NivaloWillBuilder _willBuilder = NULL;
    void *_willContext = NULL;
    uint16_t _port = 8883;
    // The packet buffer reserve() made, made again before a connect after a hold, and its size while held.
    uint16_t _bufferBytes = 0U;
    static const uint16_t HeldBufferBytes = 16U;
    bool _plaintext = false;
    bool _justConnected = false;
    bool _endpointRefused = false;
    bool _held = false;
    // The station had an address at the last service(); a start counts as one, so its first try goes at once.
    bool _stationUp = true;
    uint32_t _failures = 0U;
    int _lastFailure = 0;
    int _lastTlsError = 0;
    bool _lastFailedForMemory = false;
    NivaloMemoryWatch _memoryWatch;
};

#endif

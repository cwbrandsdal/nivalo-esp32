#ifndef NIVALO_ACTIVITY_CLIENT_H
#define NIVALO_ACTIVITY_CLIENT_H

#include <Arduino.h>
#include <Client.h>
#include <esp_timer.h>

#include "NivaloMqttFramer.h"

// Passes everything through to the transport PubSubClient would use directly and records when the
// last complete MQTT packet arrived from the broker, so the session state can tell a silent broker
// from an idle one (NivaloSession). It adds no bytes and changes no behaviour of the transport.
class NivaloActivityClient : public Client
{
public:
    void attach(Client *inner)
    {
        _inner = inner;
        restart();
    }
    // Monotonic milliseconds since boot when the last complete packet of this connection arrived;
    // 0 before its first (the CONNACK).
    int64_t lastPacketMs() const { return _lastPacketMs; }
    // When the broker had granted both the commands and the OTA subscription (the connection's first two
    // SUBACKs, which come in the order of the SUBSCRIBEs); 0 before. A refused subscription never counts,
    // nor does a later one (v1.2's x/down).
    int64_t subscribedAtMs() const { return _subscribedAtMs; }

    int connect(IPAddress ip, uint16_t port) override
    {
        restart();
        return _inner != NULL ? _inner->connect(ip, port) : 0;
    }
    int connect(const char *host, uint16_t port) override
    {
        restart();
        return _inner != NULL ? _inner->connect(host, port) : 0;
    }
    size_t write(uint8_t byte) override { return _inner != NULL ? _inner->write(byte) : 0U; }
    size_t write(const uint8_t *buffer, size_t size) override { return _inner != NULL ? _inner->write(buffer, size) : 0U; }
    int available() override { return _inner != NULL ? _inner->available() : 0; }
    int read() override
    {
        const int value = _inner != NULL ? _inner->read() : -1;
        if (value >= 0)
        {
            follow((uint8_t)value);
        }
        return value;
    }
    int read(uint8_t *buffer, size_t size) override
    {
        const int count = _inner != NULL ? _inner->read(buffer, size) : -1;
        for (int i = 0; i < count; i++)
        {
            follow(buffer[i]);
        }
        return count;
    }
    int peek() override { return _inner != NULL ? _inner->peek() : -1; }
    void flush() override
    {
        if (_inner != NULL)
        {
            _inner->flush();
        }
    }
    void stop() override
    {
        restart();
        if (_inner != NULL)
        {
            _inner->stop();
        }
    }
    uint8_t connected() override { return _inner != NULL ? _inner->connected() : 0U; }
    operator bool() override { return _inner != NULL && (bool)*_inner; }

    // Forget the connection's packets: a new connection, or one that is closed.
    void restart()
    {
        _framer.reset();
        _lastPacketMs = 0;
        _subscribedAtMs = 0;
        _subacks = 0U;
        _granted = 0U;
    }

private:
    void follow(uint8_t byte)
    {
        const uint8_t type = _framer.feed(byte);
        if (type == 0U)
        {
            return;
        }
        _lastPacketMs = esp_timer_get_time() / 1000LL;
        // The device subscribes to commands and OTA first, then (v1.2) to x/down, again at each poll repeat
        // before a welcome: only the connection's first two SUBACKs count, refusals included, and the count
        // stops there (it never wraps).
        if (type == NivaloMqttFramer::Suback && _subacks < 2U)
        {
            _subacks++;
            if (_framer.subackGranted() && ++_granted == 2U)
            {
                _subscribedAtMs = _lastPacketMs;
            }
        }
    }

    Client *_inner = NULL;
    NivaloMqttFramer _framer;
    int64_t _lastPacketMs = 0;
    int64_t _subscribedAtMs = 0;
    uint8_t _subacks = 0U;
    uint8_t _granted = 0U;
};

#endif

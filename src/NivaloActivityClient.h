#ifndef NIVALO_ACTIVITY_CLIENT_H
#define NIVALO_ACTIVITY_CLIENT_H

#include <Arduino.h>
#include <Client.h>
#include <esp_timer.h>

// Passes everything through to the transport PubSubClient would use directly and records when a
// byte last arrived from the broker, so the session state can tell a silent broker from an idle
// one (NivaloSession). It adds no bytes and changes no behaviour of the transport.
class NivaloActivityClient : public Client
{
public:
    void attach(Client *inner) { _inner = inner; }
    // Monotonic milliseconds since boot of the last byte read; 0 before any.
    int64_t lastInboundMs() const { return _lastInboundMs; }

    int connect(IPAddress ip, uint16_t port) override { return _inner != NULL ? _inner->connect(ip, port) : 0; }
    int connect(const char *host, uint16_t port) override { return _inner != NULL ? _inner->connect(host, port) : 0; }
    size_t write(uint8_t byte) override { return _inner != NULL ? _inner->write(byte) : 0U; }
    size_t write(const uint8_t *buffer, size_t size) override { return _inner != NULL ? _inner->write(buffer, size) : 0U; }
    int available() override { return _inner != NULL ? _inner->available() : 0; }
    int read() override
    {
        const int value = _inner != NULL ? _inner->read() : -1;
        if (value >= 0)
        {
            stamp();
        }
        return value;
    }
    int read(uint8_t *buffer, size_t size) override
    {
        const int count = _inner != NULL ? _inner->read(buffer, size) : -1;
        if (count > 0)
        {
            stamp();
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
        if (_inner != NULL)
        {
            _inner->stop();
        }
    }
    uint8_t connected() override { return _inner != NULL ? _inner->connected() : 0U; }
    operator bool() override { return _inner != NULL && (bool)*_inner; }

private:
    void stamp() { _lastInboundMs = esp_timer_get_time() / 1000LL; }

    Client *_inner = NULL;
    int64_t _lastInboundMs = 0;
};

#endif

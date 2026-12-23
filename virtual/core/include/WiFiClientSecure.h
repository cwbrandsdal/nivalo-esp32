// The broker connection on the virtual board: a stream over the run's MQTT relay (a Unix socket the run
// supervisor serves; NIVALO_VIRTUAL_MQTT_SOCKET, on Nivalo Build /run/nivalo/mqtt.sock). The relay holds the
// TLS session to the environment's broker, so this client speaks plain MQTT to it and accepts setCACert()
// without using it. It connects only to the device credential's broker host and port; anything else, and
// any use before the relay exists, fails and says why.
#ifndef WiFiClientSecure_h
#define WiFiClientSecure_h

#include "WiFiClient.h"

class WiFiClientSecure : public WiFiClient
{
public:
    WiFiClientSecure();
    ~WiFiClientSecure() override;
    WiFiClientSecure(const WiFiClientSecure &) = delete;
    WiFiClientSecure &operator=(const WiFiClientSecure &) = delete;

    int connect(IPAddress ip, uint16_t port) override;
    int connect(const char *host, uint16_t port) override;
    size_t write(uint8_t c) override { return write(&c, 1); }
    size_t write(const uint8_t *buf, size_t size) override;
    using Print::write;
    int available() override;
    int read() override;
    int read(uint8_t *buf, size_t size) override;
    int peek() override;
    void flush() override {}
    void stop() override;
    uint8_t connected() override;
    operator bool() override { return connected() != 0; }

    void setCACert(const char *) {}
    void setInsecure() {}
    void setHandshakeTimeout(unsigned long) {}
    int lastError(char *buf, const size_t size);

    // The socket of an open connection, or -1: the service's idle wait watches it (NivaloVirtualBoard.h).
    int nativeSocket() const { return _socket; }

private:
    bool fill(int timeoutMs);
    // In check mode the connection is check mode's stand-in for Nivalo (virtual/check/CheckNivalo.h): no socket.
    bool _check = false;
    int _socket = -1;
    uint8_t _buffer[1024];
    size_t _start = 0U;
    size_t _end = 0U;
    char _lastError[96] = {0};
};

#endif

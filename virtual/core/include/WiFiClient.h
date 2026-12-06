// A plain TCP client on the virtual board: refused. The sandbox has no network; the only way out is the
// SDK's broker connection (WiFiClientSecure). A sketch that connects gets one serial line saying so.
#ifndef _WIFICLIENT_H_
#define _WIFICLIENT_H_

#include "Client.h"

class WiFiClient : public Client
{
public:
    WiFiClient() {}
    virtual ~WiFiClient() {}
    int connect(IPAddress ip, uint16_t port) override;
    int connect(const char *host, uint16_t port) override;
    int connect(IPAddress ip, uint16_t port, int32_t) { return connect(ip, port); }
    int connect(const char *host, uint16_t port, int32_t) { return connect(host, port); }
    size_t write(uint8_t) override { return 0U; }
    size_t write(const uint8_t *, size_t) override { return 0U; }
    using Print::write;
    int available() override { return 0; }
    int read() override { return -1; }
    int read(uint8_t *, size_t) override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
    void stop() override {}
    uint8_t connected() override { return 0; }
    operator bool() override { return false; }
    void setTimeout(uint32_t seconds) { Stream::setTimeout(seconds * 1000UL); }
    int setNoDelay(bool) { return 0; }
};

#endif

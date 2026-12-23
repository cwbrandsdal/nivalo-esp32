// Host stand-in for Arduino-ESP32's <WiFiClient.h>: a transport that never connects.
#ifndef NIVALO_HOST_FAKE_WIFI_CLIENT_H
#define NIVALO_HOST_FAKE_WIFI_CLIENT_H

#include "Client.h"

class WiFiClient : public Client
{
public:
    int connect(IPAddress, uint16_t) override { return 0; }
    int connect(const char *, uint16_t) override { return 0; }
    size_t write(uint8_t) override { return 0U; }
    size_t write(const uint8_t *, size_t) override { return 0U; }
    int available() override { return 0; }
    int read() override { return -1; }
    int read(uint8_t *, size_t) override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
    void stop() override {}
    uint8_t connected() override { return 0U; }
    operator bool() override { return false; }
    void setConnectionTimeout(uint32_t) {}
};

#endif

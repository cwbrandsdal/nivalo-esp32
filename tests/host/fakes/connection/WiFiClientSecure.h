// Host stand-in for Arduino-ESP32's <WiFiClientSecure.h>.
#ifndef NIVALO_HOST_FAKE_WIFI_CLIENT_SECURE_H
#define NIVALO_HOST_FAKE_WIFI_CLIENT_SECURE_H

#include "WiFiClient.h"

class WiFiClientSecure : public WiFiClient
{
public:
    void setCACert(const char *) {}
    void setHandshakeTimeout(unsigned long) {}
    int lastError(char *, const size_t) { return 0; }
};

#endif

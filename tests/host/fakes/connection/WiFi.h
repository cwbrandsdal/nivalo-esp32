// Host stand-in for Arduino-ESP32's <WiFi.h>: the name lookup NivaloConnection makes before a TLS connect, found or
// not as a test sets it (connection_fakes.cpp).
#ifndef NIVALO_HOST_FAKE_WIFI_H
#define NIVALO_HOST_FAKE_WIFI_H

#include "Client.h"

class WiFiClass
{
public:
    int hostByName(const char *, IPAddress &)
    {
        ++lookups;
        return found ? 1 : 0;
    }

    bool found = true;
    unsigned lookups = 0U;
};

extern WiFiClass WiFi;

#endif

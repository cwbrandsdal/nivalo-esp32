// Host stand-in for Arduino-ESP32's <WiFiClientSecure.h>.
#ifndef NIVALO_HOST_FAKE_WIFI_CLIENT_SECURE_H
#define NIVALO_HOST_FAKE_WIFI_CLIENT_SECURE_H

#include "WiFiClient.h"

// What every client's lastError() gives, as a test sets it: like the core's, it stays what it was until a connect that
// gets past its name lookup changes it.
inline int &fakeTlsLastError()
{
    static int value = 0;
    return value;
}

class WiFiClientSecure : public WiFiClient
{
public:
    void setCACert(const char *) {}
    void setHandshakeTimeout(unsigned long) {}
    int lastError(char *, const size_t) { return fakeTlsLastError(); }
};

#endif

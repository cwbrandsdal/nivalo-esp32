// A DNS server on the virtual board: refused (the sandbox has no network). Declared for the SDK's provisioning
// header, which a virtual device never runs.
#ifndef DNSServer_h
#define DNSServer_h

#include <Arduino.h>

class DNSServer
{
public:
    DNSServer() {}
    bool start(const uint16_t &, const String &, const IPAddress &);
    void stop() {}
    void processNextRequest() {}
    void setTTL(const uint32_t &) {}
};

#endif

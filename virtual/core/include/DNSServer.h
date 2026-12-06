// A DNS server isn't available on the virtual board (the sandbox has no network). Only the SDK's provisioning
// header includes this one, which a virtual device never runs, with NIVALO_VIRTUAL_SDK_INTERNAL_SERVERS set for
// that include; any other include gets this error, as WebServer.h's.
#if !defined(NIVALO_VIRTUAL_SDK_INTERNAL_SERVERS)
#error "DNSServer isn't available on the virtual device; the board build still uses it"
#endif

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

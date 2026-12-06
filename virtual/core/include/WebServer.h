// A web server isn't available on the virtual board (the sandbox has no network). Only the SDK's provisioning
// header includes this one, for the setup access point a virtual device never opens, with
// NIVALO_VIRTUAL_SDK_INTERNAL_SERVERS set for that include. Any other include gets this error at its line, before
// the include guard, so a sketch's own include is refused wherever it stands.
#if !defined(NIVALO_VIRTUAL_SDK_INTERNAL_SERVERS)
#error "WebServer isn't available on the virtual device; the board build still uses it"
#endif

#ifndef WEBSERVER_H
#define WEBSERVER_H

#include <Arduino.h>

#include <functional>

typedef enum
{
    HTTP_ANY,
    HTTP_GET,
    HTTP_HEAD,
    HTTP_POST,
    HTTP_PUT,
    HTTP_PATCH,
    HTTP_DELETE,
    HTTP_OPTIONS
} HTTPMethod;

class WebServer
{
public:
    typedef std::function<void(void)> THandlerFunction;
    explicit WebServer(int port = 80) : _port(port) {}
    void begin();
    void begin(uint16_t) { begin(); }
    void close() {}
    void stop() {}
    void handleClient() {}
    void on(const String &, THandlerFunction) {}
    void on(const String &, HTTPMethod, THandlerFunction) {}
    void onNotFound(THandlerFunction) {}
    String arg(const String &) { return String(); }
    bool hasArg(const String &) { return false; }
    void send(int, const char * = nullptr, const String & = String()) {}
    void sendHeader(const String &, const String &, bool = false) {}

private:
    int _port;
};

#endif

// A web server on the virtual board: refused (the sandbox has no network). The SDK's provisioning header
// declares one for the board's setup access point, which a virtual device never opens; a sketch's begin()
// gets one serial line saying the server isn't available.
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

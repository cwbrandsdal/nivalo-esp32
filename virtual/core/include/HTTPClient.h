// HTTP on the virtual board: refused (the sandbox has no network). Every request fails with
// HTTPC_ERROR_CONNECTION_REFUSED and one serial line, so the SDK's own download path (over-the-air updates,
// which the virtual device never takes) and a sketch's both fail cleanly.
#ifndef HTTPClient_H_
#define HTTPClient_H_

#include <Arduino.h>

#include "WiFiClient.h"

#define HTTPC_ERROR_CONNECTION_REFUSED (-1)
#define HTTPC_ERROR_SEND_HEADER_FAILED (-2)
#define HTTPC_ERROR_CONNECTION_LOST (-5)
#define HTTPC_ERROR_NOT_CONNECTED (-4)
#define HTTPC_ERROR_READ_TIMEOUT (-11)

#define HTTP_CODE_OK 200

typedef enum
{
    HTTPC_DISABLE_FOLLOW_REDIRECTS,
    HTTPC_STRICT_FOLLOW_REDIRECTS,
    HTTPC_FORCE_FOLLOW_REDIRECTS
} followRedirects_t;

class HTTPClient
{
public:
    bool begin(WiFiClient &client, const String &url);
    bool begin(const String &url);
    void end() {}
    bool connected() { return false; }
    void setReuse(bool) {}
    void setFollowRedirects(followRedirects_t) {}
    void setConnectTimeout(int32_t) {}
    void setTimeout(uint16_t) {}
    void addHeader(const String &, const String &) {}
    int GET();
    int POST(const String &);
    int sendRequest(const char *, const String & = String());
    int getSize() { return -1; }
    String getString() { return String(); }
    WiFiClient *getStreamPtr() { return nullptr; }
    WiFiClient &getStream() { return _client; }
    static String errorToString(int error);

private:
    WiFiClient _client;
};

#endif

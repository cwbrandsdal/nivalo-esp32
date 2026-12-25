// Host stand-in for <PubSubClient.h> 2.8: records where NivaloConnection points it and every
// CONNECT it would send (host, port, username, password), and never connects.
#ifndef NIVALO_HOST_FAKE_PUBSUBCLIENT_H
#define NIVALO_HOST_FAKE_PUBSUBCLIENT_H

#include <stdint.h>

#include <string>
#include <vector>

#include "Client.h"

#define MQTT_CONNECTION_TIMEOUT -4
#define MQTT_CONNECTION_LOST -3
#define MQTT_CONNECT_FAILED -2
#define MQTT_DISCONNECTED -1
#define MQTT_CONNECTED 0
#define MQTT_CONNECT_BAD_PROTOCOL 1
#define MQTT_CONNECT_BAD_CLIENT_ID 2
#define MQTT_CONNECT_UNAVAILABLE 3
#define MQTT_CONNECT_BAD_CREDENTIALS 4
#define MQTT_CONNECT_UNAUTHORIZED 5

// Called inside every CONNECT, when set: what happens while the transport connects (the heap's lowest free falls, say).
inline void (*&fakeDuringConnect())()
{
    static void (*hook)() = nullptr;
    return hook;
}

class PubSubClient
{
public:
    struct Connect
    {
        std::string host;
        uint16_t port;
        std::string username, password;
    };

    PubSubClient &setClient(Client &) { return *this; }
    PubSubClient &setServer(const char *host, uint16_t port)
    {
        _host = host == nullptr ? "" : host;
        _port = port;
        return *this;
    }
    PubSubClient &setKeepAlive(uint16_t) { return *this; }
    PubSubClient &setSocketTimeout(uint16_t) { return *this; }
    bool setBufferSize(uint16_t size)
    {
        _size = size;
        return true;
    }
    uint16_t getBufferSize() { return _size; }
    bool connect(const char *, const char *username, const char *password, const char *, uint8_t, bool, const char *, bool)
    {
        connects.push_back(Connect{_host, _port, username, password});
        if (fakeDuringConnect() != nullptr) fakeDuringConnect()();
        return false;
    }
    bool connected() { return false; }
    bool loop() { return false; }
    int state() { return MQTT_CONNECT_FAILED; }
    bool publish(const char *, const char *, bool) { return false; }
    bool subscribe(const char *, uint8_t) { return false; }
    void disconnect() {}

    // Every CONNECT, with the endpoint it would have gone to.
    std::vector<Connect> connects;

private:
    std::string _host;
    uint16_t _port = 0U;
    uint16_t _size = 1024U;
};

#endif

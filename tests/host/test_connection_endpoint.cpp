// NivaloConnection::configure() is the one place every path to a broker goes through (NivaloDevice,
// or a sketch calling it directly): a staging or production build must never send its username and
// password to a broker that is not its environment's exact endpoint. Compiled twice: as a production
// build (NIVALO_ENVIRONMENT_PRODUCTION) and as a developer build (no environment flag), which stays
// unrestricted. The fake PubSubClient records every CONNECT it would send.

#include "NivaloConnection.h"

#include <cstdio>
#include <string>

namespace
{
int failures = 0;

void check(bool condition, const char *what)
{
    if (condition) return;
    std::fprintf(stderr, "%s\n", what);
    ++failures;
}

const char *will(void *) { return "{\"state\":\"offline\"}"; }

// Configures a fresh connection for (host, port), then services it once; returns whether configure()
// succeeded and fills the CONNECT attempts it led to.
bool attempt(const char *host, uint16_t port, std::vector<PubSubClient::Connect> &connects, bool &refused)
{
    NivaloConnection connection;
    const bool configured = connection.configure(host, port, "client", "device-user", "device-secret", "c/#", "o/#",
                                                 "availability", &will, nullptr);
    refused = connection.endpointRefused();
    connection.service(1000UL);
    connects = connection.client().connects;
    return configured;
}
} // namespace

int main()
{
    // #112: the TLS handshake gets what the task watchdog leaves after the rest of a connect (35 s),
    // up to 30 s, so a slow chip's handshake (11 s on an S2) never outlasts the watchdog that the
    // device was given (50 s at least).
    check(nivaloTlsHandshakeTimeoutS(0U) == 30U, "no watchdog: the handshake bound is not 30 s");
    check(nivaloTlsHandshakeTimeoutS(120U) == 30U, "the starter's watchdog: the handshake bound is not 30 s");
    check(nivaloTlsHandshakeTimeoutS(65U) == 30U, "a 65 s watchdog: the handshake bound is not 30 s");
    check(nivaloTlsHandshakeTimeoutS(64U) == 29U, "a 64 s watchdog: the handshake bound is not 29 s");
    check(nivaloTlsHandshakeTimeoutS(60U) == 25U, "the default watchdog: the handshake bound is not 25 s");
    check(nivaloTlsHandshakeTimeoutS(50U) == 15U, "the minimum watchdog: the handshake bound is not 15 s");
    check(nivaloTlsHandshakeTimeoutS(36U) == 1U && nivaloTlsHandshakeTimeoutS(1U) == 1U,
          "a watchdog below the rest of a connect: the handshake bound is not 1 s");

    std::vector<PubSubClient::Connect> connects;
    bool refused = false;
#if NIVALO_BUILD_RELEASE_PROFILE
    // Production: its own endpoint is configured and connected to, with the credentials.
    check(attempt("mqtt.nivalo.io", 8883U, connects, refused) && !refused, "production's own endpoint was refused");
    check(connects.size() == 1U && connects[0].host == "mqtt.nivalo.io" && connects[0].port == 8883U &&
              connects[0].username == "device-user",
          "production's own endpoint was not connected to");

    // Anything else is refused before anything is stored, and no CONNECT carries the credentials.
    const struct
    {
        const char *host;
        uint16_t port;
    } others[] = {
        {"mqtt-staging.nivalo.io", 8884U}, // the other environment's endpoint
        {"mqtt.nivalo.io", 8884U},         // the right host on the wrong port
        {"broker.example.com", 8883U},     // an unrelated broker
        {"203.0.113.7", 8883U},            // an IP literal
    };
    for (const auto &other : others)
    {
        check(!attempt(other.host, other.port, connects, refused) && refused, "a foreign endpoint was configured");
        check(connects.empty(), "a refused endpoint was sent a CONNECT");
    }

    // A refused configure() after an accepted one leaves nothing to connect to.
    NivaloConnection connection;
    check(connection.configure("mqtt.nivalo.io", 8883U, "client", "device-user", "device-secret", "c/#", "o/#",
                               "availability", &will, nullptr),
          "production's own endpoint was refused");
    check(!connection.configure("mqtt-staging.nivalo.io", 8884U, "client", "device-user", "device-secret", "c/#", "o/#",
                                "availability", &will, nullptr) &&
              connection.endpointRefused(),
          "the other environment's endpoint was configured");
    connection.service(1000UL);
    check(connection.client().connects.empty(), "a connection reconfigured with a refused endpoint still connected");
#else
    // A developer build connects anywhere, as before.
    check(attempt("broker.example.com", 1883U, connects, refused) && !refused, "a developer build was restricted");
    check(connects.size() == 1U && connects[0].host == "broker.example.com" && connects[0].port == 1883U,
          "a developer build did not connect");
#endif
    return failures == 0 ? 0 : 1;
}

#ifndef NIVALO_SESSION_ENVIRONMENT_H
#define NIVALO_SESSION_ENVIRONMENT_H

// Which MQTT broker a staging or production build may use (README, "Switching environments"). A
// board keeps its broker, credentials and claim receipt in NVS across uploads, so an image built
// for production can find a session claimed on staging, or the reverse; a misconfigured claim or
// USB provision could also name another broker. A release build connects to, probes and stores
// only its own environment's broker endpoint, an exact (host, port) of the platform, and never
// uses or acknowledges a session saved for anything else. A developer build (no environment flag,
// its origin may be its own) is not restricted.
//
// Arduino-free: the host tests run it.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "NivaloBuildConfig.h"

namespace NivaloSessionEnvironment
{
enum Environment
{
    UNKNOWN = 0,
    STAGING,
    PRODUCTION
};

enum Decision
{
    // The session's broker is this build's environment's endpoint (or this is a developer build).
    USE = 0,
    // The session names the other environment: its recorded environment or its broker endpoint.
    REFUSE_OTHER_ENVIRONMENT,
    // The broker is no environment's endpoint: another host, another port, an address or not a
    // host name at all.
    REFUSE_UNKNOWN_ENVIRONMENT
};

struct Endpoint
{
    const char *host;
    uint16_t port;
    Environment environment;
};

// The platform's MQTT broker endpoints, one per environment (nivalo-platform
// infrastructure/nivalo-vm/stack/env/{prod,staging}.conf: MQTT_HOST and MQTT_PORT, which the claim
// service hands out). Moving a broker means a new SDK release.
static const Endpoint Brokers[] = {
    {"mqtt.nivalo.io", 8883U, PRODUCTION},
    {"mqtt-staging.nivalo.io", 8884U, STAGING},
};

// This build's environment, "staging" or "production"; NULL for a developer build.
inline const char *buildEnvironment()
{
#if NIVALO_BUILD_RELEASE_PROFILE
    return NIVALO_BUILD_ENVIRONMENT;
#else
    return NULL;
#endif
}

// "staging" or "production", as a record or a build names it; anything else is UNKNOWN.
inline Environment named(const char *name)
{
    if (name == NULL) return UNKNOWN;
    if (strcmp(name, "production") == 0) return PRODUCTION;
    if (strcmp(name, "staging") == 0) return STAGING;
    return UNKNOWN;
}

inline const char *name(Environment environment)
{
    return environment == PRODUCTION ? "production" : environment == STAGING ? "staging" : "unknown";
}

// host as a bare DNS name: lower-cased and without one trailing dot, into out. False for anything
// else: an IP address, user information, a scheme, port or path, an empty label, or a character a
// host name never has.
inline bool normalizedHost(const char *host, char *out, size_t capacity)
{
    if (host == NULL || out == NULL || capacity == 0U) return false;
    size_t length = strlen(host);
    if (length > 0U && host[length - 1U] == '.') --length;
    if (length == 0U || length > 253U || length >= capacity) return false;
    bool letter = false;
    for (size_t index = 0U; index < length; ++index)
    {
        char character = host[index];
        if (character >= 'A' && character <= 'Z') character = (char)(character - 'A' + 'a');
        const bool lower = character >= 'a' && character <= 'z';
        if (!lower && !(character >= '0' && character <= '9') && character != '-' && character != '.') return false;
        if (character == '.' && (index == 0U || out[index - 1U] == '.')) return false;
        letter = letter || lower;
        out[index] = character;
    }
    out[length] = '\0';
    // Digits and dots only is an IPv4 address; an IPv6 one never passes the characters above.
    return letter && out[length - 1U] != '.';
}

// The environment whose endpoint (host, port) is exactly; UNKNOWN for any other.
inline Environment ofBroker(const char *host, uint32_t port)
{
    char normalized[254];
    if (!normalizedHost(host, normalized, sizeof(normalized))) return UNKNOWN;
    for (size_t index = 0U; index < sizeof(Brokers) / sizeof(Brokers[0]); ++index)
        if (port == Brokers[index].port && strcmp(normalized, Brokers[index].host) == 0) return Brokers[index].environment;
    return UNKNOWN;
}

// May a build of buildEnvironment ("staging", "production", NULL for a developer build) connect to,
// probe or store (host, port)? A release build only its own environment's endpoint.
inline bool brokerAllowed(const char *buildEnvironment, const char *host, uint32_t port)
{
    if (buildEnvironment == NULL) return true;
    const Environment build = named(buildEnvironment);
    return build != UNKNOWN && ofBroker(host, port) == build;
}

// A saved session: recorded is its record's environment ("" in a record from older firmware),
// (host, port) its broker. A release build uses it only when the broker is the build's own endpoint
// and the record, when it has one, names the build's environment too.
inline Decision decide(const char *buildEnvironment, const char *recorded, const char *host, uint32_t port)
{
    if (buildEnvironment == NULL) return USE;
    const Environment build = named(buildEnvironment);
    const Environment record = named(recorded);
    const Environment broker = ofBroker(host, port);
    if (build == UNKNOWN) return REFUSE_UNKNOWN_ENVIRONMENT;
    if ((record != UNKNOWN && record != build) || (broker != UNKNOWN && broker != build)) return REFUSE_OTHER_ENVIRONMENT;
    return broker == build ? USE : REFUSE_UNKNOWN_ENVIRONMENT;
}

// The other environment a REFUSE_OTHER_ENVIRONMENT session names, for the console.
inline Environment otherEnvironment(const char *buildEnvironment, const char *recorded, const char *host, uint32_t port)
{
    const Environment build = named(buildEnvironment);
    const Environment record = named(recorded);
    return record != UNKNOWN && record != build ? record : ofBroker(host, port);
}

// The local developer fixture (compiled-in credentials) is a developer-build feature: a staging or
// production build refuses it.
inline bool developerFixtureAllowed(const char *buildEnvironment, bool fixture)
{
    return !fixture || buildEnvironment == NULL;
}
} // namespace NivaloSessionEnvironment

#endif

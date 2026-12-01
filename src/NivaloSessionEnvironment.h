#ifndef NIVALO_SESSION_ENVIRONMENT_H
#define NIVALO_SESSION_ENVIRONMENT_H

// Whether a release image may use the session it finds stored (README, "Switching environments").
// A board keeps its broker, credentials and claim receipt in NVS across uploads, so an image built
// for production can find a session claimed on staging, or the reverse. A staging or production
// build uses a stored session only when it belongs to the build's own environment; it never sends
// that session's credentials, or acknowledges its claim receipt, anywhere else. A developer build
// (no environment flag, its origin may be its own) uses whatever it finds, as before.
//
// Arduino-free: the host tests run it.

#include <stddef.h>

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
    // The session belongs to this build's environment (or this is a developer build).
    USE = 0,
    // The session names the other environment: its recorded environment or its broker.
    REFUSE_OTHER_ENVIRONMENT,
    // Nothing says which environment the session belongs to (a record from older firmware
    // whose broker is neither environment's).
    REFUSE_UNKNOWN_ENVIRONMENT
};

// The platform's MQTT brokers, one per environment.
static const char ProductionBroker[] = "mqtt.nivalo.io";
static const char StagingBroker[] = "mqtt-staging.nivalo.io";

inline bool equalIgnoringCase(const char *a, const char *b)
{
    if (a == NULL || b == NULL) return false;
    for (; *a != '\0' && *b != '\0'; ++a, ++b)
    {
        const char x = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
        const char y = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
        if (x != y) return false;
    }
    return *a == *b;
}

// "staging" or "production", as a record or a build names it; anything else is UNKNOWN.
inline Environment named(const char *name)
{
    if (name == NULL) return UNKNOWN;
    if (equalIgnoringCase(name, "production")) return PRODUCTION;
    if (equalIgnoringCase(name, "staging")) return STAGING;
    return UNKNOWN;
}

// The environment whose broker mqttHost is; UNKNOWN for any other host.
inline Environment ofBroker(const char *mqttHost)
{
    if (equalIgnoringCase(mqttHost, ProductionBroker)) return PRODUCTION;
    if (equalIgnoringCase(mqttHost, StagingBroker)) return STAGING;
    return UNKNOWN;
}

inline const char *name(Environment environment)
{
    return environment == PRODUCTION ? "production" : environment == STAGING ? "staging" : "unknown";
}

// The environment a stored session belongs to: the one its record names (written since this
// check), else, for a record from older firmware, the one its broker names; UNKNOWN when neither
// says, or when they disagree.
inline Environment of(const char *recorded, const char *mqttHost)
{
    const Environment record = named(recorded);
    const Environment broker = ofBroker(mqttHost);
    if (record != UNKNOWN && broker != UNKNOWN && record != broker) return UNKNOWN;
    return record != UNKNOWN ? record : broker;
}

// buildEnvironment: "staging" or "production" for a release build, NULL for a developer build.
// recorded: the session record's environment ("" in a record from older firmware); mqttHost: its
// broker. A release build uses the session only when everything known about it names the build's
// environment: its record (when it has one) and its broker (when it is either environment's).
inline Decision decide(const char *buildEnvironment, const char *recorded, const char *mqttHost)
{
    if (buildEnvironment == NULL) return USE;
    const Environment build = named(buildEnvironment);
    const Environment record = named(recorded);
    const Environment broker = ofBroker(mqttHost);
    if ((record != UNKNOWN && record != build) || (broker != UNKNOWN && broker != build))
        return REFUSE_OTHER_ENVIRONMENT;
    if (build == UNKNOWN || (record == UNKNOWN && broker == UNKNOWN)) return REFUSE_UNKNOWN_ENVIRONMENT;
    return USE;
}
} // namespace NivaloSessionEnvironment

#endif

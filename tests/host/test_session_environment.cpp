// Which broker a build may use (NivaloSessionEnvironment.h): a release image must never connect to,
// probe or store another environment's or an unrelated broker, and never use a saved session of
// another environment.

#include "NivaloSessionEnvironment.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace
{
using namespace NivaloSessionEnvironment;

const char Production[] = "mqtt.nivalo.io";
const char Staging[] = "mqtt-staging.nivalo.io";

int failures = 0;

void expect(const char *build, const char *recorded, const char *host, uint32_t port, Decision expected)
{
    const Decision decided = decide(build, recorded, host, port);
    if (decided == expected) return;
    std::fprintf(stderr, "build %s, recorded \"%s\", broker %s:%u: decided %d, expected %d\n", build ? build : "(developer)",
                 recorded, host, (unsigned)port, (int)decided, (int)expected);
    ++failures;
}

void check(bool condition, const char *what)
{
    if (condition) return;
    std::fprintf(stderr, "%s\n", what);
    ++failures;
}
} // namespace

int main()
{
    // The owner's production device after a rebuild: claimed on production before this check, so
    // its record has no environment, and its broker is production's endpoint.
    expect("production", "", Production, 8883U, USE);

    // Match: each environment's exact endpoint, recorded or not.
    expect("production", "production", Production, 8883U, USE);
    expect("staging", "staging", Staging, 8884U, USE);
    expect("staging", "", Staging, 8884U, USE);
    // A host name in any letter case and with its trailing dot is the same host.
    expect("production", "", "MQTT.Nivalo.IO", 8883U, USE);
    expect("production", "", "mqtt.nivalo.io.", 8883U, USE);

    // The other environment's endpoint or record, both ways.
    expect("production", "", Staging, 8884U, REFUSE_OTHER_ENVIRONMENT);
    expect("staging", "", Production, 8883U, REFUSE_OTHER_ENVIRONMENT);
    expect("production", "staging", Production, 8883U, REFUSE_OTHER_ENVIRONMENT);
    expect("staging", "production", Staging, 8884U, REFUSE_OTHER_ENVIRONMENT);
    expect("production", "production", Staging, 8884U, REFUSE_OTHER_ENVIRONMENT);

    // A wrong host: refused even with this environment's record (a misconfigured claim or USB
    // provision naming an unrelated broker with a valid certificate).
    expect("production", "production", "broker.example.com", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("staging", "staging", "broker.example.com", 8884U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("production", "", "mqtt.nivalo.io.example.com", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("production", "", "xmqtt.nivalo.io", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    // The right host on the wrong port, both ways.
    expect("production", "production", Production, 8884U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("staging", "staging", Staging, 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("staging", "staging", Production, 8884U, REFUSE_UNKNOWN_ENVIRONMENT);
    // IP literals, even of the broker's own address.
    expect("production", "production", "203.0.113.7", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("production", "production", "::1", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("production", "production", "[2001:db8::1]", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    // A legacy record whose "host" is a URL, user information included: never classified.
    expect("production", "", "mqtts://user:secret@mqtt.nivalo.io", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("production", "", "user:secret@mqtt.nivalo.io", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("production", "", "mqtt.nivalo.io:8883", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("production", "", "mqtt.nivalo.io/x", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("production", "", "mqtt..nivalo.io", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("production", "", "", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);
    // A recorded value that is neither environment counts as none.
    expect("production", "developer", Production, 8883U, USE);
    expect("production", "Production", "broker.example.com", 8883U, REFUSE_UNKNOWN_ENVIRONMENT);

    // A developer build (no environment flag) uses and connects to anything, as before.
    expect(NULL, "", "broker.example.com", 1883U, USE);
    expect(NULL, "staging", Production, 8883U, USE);
    check(brokerAllowed(NULL, "192.168.1.10", 1883U), "a developer build is restricted");

    // Connecting and storing: only the build's own endpoint.
    check(brokerAllowed("production", Production, 8883U) && brokerAllowed("staging", Staging, 8884U),
          "an environment's own endpoint is refused");
    check(!brokerAllowed("production", Staging, 8884U) && !brokerAllowed("staging", Production, 8883U) &&
              !brokerAllowed("production", Production, 8884U) && !brokerAllowed("production", "203.0.113.7", 8883U) &&
              !brokerAllowed("production", "broker.example.com", 8883U),
          "a release build may connect to a broker that is not its environment's");

    // The console names the other environment of a refused session.
    check(otherEnvironment("production", "", Staging, 8884U) == STAGING &&
              otherEnvironment("production", "staging", Production, 8883U) == STAGING,
          "otherEnvironment() names the wrong environment");

    // The local developer fixture: a developer build only.
    check(developerFixtureAllowed(NULL, true) && developerFixtureAllowed("production", false) &&
              !developerFixtureAllowed("production", true) && !developerFixtureAllowed("staging", true),
          "a release build accepts the local developer fixture");

    // Host names are normalized, and nothing else passes.
    char out[254];
    check(normalizedHost("MQTT.Nivalo.IO.", out, sizeof(out)) && std::string(out) == "mqtt.nivalo.io",
          "a host name is not normalized");
    check(!normalizedHost("10.0.0.1", out, sizeof(out)) && !normalizedHost("a@b", out, sizeof(out)) &&
              !normalizedHost(".", out, sizeof(out)) && !normalizedHost("a b", out, sizeof(out)),
          "something that is not a host name was normalized");
    return failures == 0 ? 0 : 1;
}

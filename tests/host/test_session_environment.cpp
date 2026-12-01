// Whether a build uses the session it finds stored (NivaloSessionEnvironment.h): a release image
// must never connect with, or acknowledge a claim receipt of, another environment's session.

#include "NivaloSessionEnvironment.h"

#include <cstdio>
#include <cstdlib>

namespace
{
using namespace NivaloSessionEnvironment;

const char Production[] = "mqtt.nivalo.io";
const char Staging[] = "mqtt-staging.nivalo.io";
const char Custom[] = "broker.example.com";

int failures = 0;

void expect(const char *build, const char *recorded, const char *host, Decision expected)
{
    const Decision decided = decide(build, recorded, host);
    if (decided == expected) return;
    std::fprintf(stderr, "build %s, recorded \"%s\", broker %s: decided %d, expected %d\n", build ? build : "(developer)",
                 recorded, host, (int)decided, (int)expected);
    ++failures;
}
} // namespace

int main()
{
    // Match: a record written by a build of the same environment, with its own broker or one the
    // check does not know (a broker the platform may move to).
    expect("production", "production", Production, USE);
    expect("staging", "staging", Staging, USE);
    expect("production", "production", Custom, USE);
    expect("staging", "staging", Custom, USE);

    // Mismatch both ways: the record, the broker, or both name the other environment.
    expect("production", "staging", Staging, REFUSE_OTHER_ENVIRONMENT);
    expect("staging", "production", Production, REFUSE_OTHER_ENVIRONMENT);
    expect("production", "staging", Custom, REFUSE_OTHER_ENVIRONMENT);
    expect("staging", "production", Custom, REFUSE_OTHER_ENVIRONMENT);
    // A record of this environment whose broker is the other's (USB provisioning of the other
    // environment's broker settings): the credentials would go there, so it is refused.
    expect("production", "production", Staging, REFUSE_OTHER_ENVIRONMENT);
    expect("staging", "staging", Production, REFUSE_OTHER_ENVIRONMENT);

    // A legacy record (older firmware, no environment): its broker decides when it is either
    // environment's, in either letter case; any other broker is unknown, refused by both.
    expect("production", "", Production, USE);
    expect("staging", "", Staging, USE);
    expect("production", "", "MQTT.Nivalo.IO", USE);
    expect("production", "", Staging, REFUSE_OTHER_ENVIRONMENT);
    expect("staging", "", Production, REFUSE_OTHER_ENVIRONMENT);
    expect("production", "", Custom, REFUSE_UNKNOWN_ENVIRONMENT);
    expect("staging", "", Custom, REFUSE_UNKNOWN_ENVIRONMENT);
    // Near misses of a broker name are not that environment's.
    expect("production", "", "mqtt.nivalo.io.example.com", REFUSE_UNKNOWN_ENVIRONMENT);
    expect("staging", "", "xmqtt-staging.nivalo.io", REFUSE_UNKNOWN_ENVIRONMENT);
    // A recorded value that is neither environment counts as none.
    expect("production", "developer", Production, USE);
    expect("production", "developer", Custom, REFUSE_UNKNOWN_ENVIRONMENT);

    // A developer build (no environment flag) uses whatever it finds, as before.
    expect(NULL, "", Custom, USE);
    expect(NULL, "staging", Production, USE);
    expect(NULL, "production", Staging, USE);

    // What the console and USB identification report.
    if (of("", Staging) != STAGING || of("production", Custom) != PRODUCTION || of("", Custom) != UNKNOWN ||
        of("production", Staging) != UNKNOWN)
    {
        std::fprintf(stderr, "of() names the wrong environment\n");
        ++failures;
    }
    return failures == 0 ? 0 : 1;
}

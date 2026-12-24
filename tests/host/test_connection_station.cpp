// MQTT and the station's address (#185): NivaloConnection::service() looks nothing up and opens nothing while the
// station has no address, and its back-off doesn't grow then. When the address comes back, the pause starts over:
// the next try goes out within a second, whatever the back-off had grown to. A start with an address tries at once;
// one that followed an outage (afterOutage(), a common power cut) waits that random delay first, as after any outage.
// "An address" is nivaloStationReachable(): joined and holding one that isn't 0.0.0.0, which a station still joined
// after its lease ended doesn't. The fake PubSubClient records every CONNECT it is asked for, and fails it.

#include "NivaloConnection.h"
#include "NivaloStation.h"

#include <cstdio>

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

void configure(NivaloConnection &connection)
{
    check(connection.configure("broker.example.com", 8883U, "client", "user", "secret", "c/#", "o/#", "availability",
                               &will, nullptr),
          "the connection could not be configured");
}

// A pass every 100 ms from `from` up to `to`, all with or all without an address; returns `to`.
unsigned long passes(NivaloConnection &connection, unsigned long from, unsigned long to, bool stationUp)
{
    for (unsigned long now = from; now < to; now += 100UL) connection.service(now, stationUp);
    return to;
}
} // namespace

int main()
{
    {
        // A start with an address: the first try in the first pass.
        NivaloConnection connection;
        configure(connection);
        connection.service(1000UL, true);
        check(connection.client().connects.size() == 1U, "a start with an address didn't try at once");
    }

    {
        // A start after an outage: the first pass with an address is the address coming back. No try at once (boards
        // a power cut restarted together would all connect in the same moment), one within a second.
        NivaloConnection connection;
        configure(connection);
        connection.afterOutage();
        connection.service(1000UL, true);
        check(connection.client().connects.empty() && connection.nextAttemptAt() - 1000UL <= 1000UL,
              "a start after an outage tried at once, or not within a second");
        passes(connection, 1100UL, 2100UL, true);
        check(connection.client().connects.size() == 1U, "a start after an outage didn't try within a second");
    }

    {
        // Joined, but the lease has ended (0.0.0.0) for four minutes: nothing is tried. Then an address: a try within
        // a second. Not joined, an address left over is no address either.
        const uint32_t leased = 0x0201A8C0U;
        check(!nivaloStationReachable(true, 0U) && !nivaloStationReachable(false, leased) &&
                  nivaloStationReachable(true, leased),
              "a station without an address, or not joined, counts as reachable");
        NivaloConnection connection;
        configure(connection);
        unsigned long now = passes(connection, 1000UL, 241000UL, nivaloStationReachable(true, 0U));
        check(connection.client().connects.empty() && connection.failures() == 0U,
              "a connect was tried with a station joined at 0.0.0.0");
        passes(connection, now, now + 1100UL, nivaloStationReachable(true, leased));
        check(connection.client().connects.size() == 1U, "no try in the first second with a new lease");
    }

    NivaloConnection connection;
    configure(connection);
    const std::vector<PubSubClient::Connect> &connects = connection.client().connects;

    // A start in a power cut: four minutes without an address. Nothing is tried, the back-off stays at its first step.
    unsigned long now = passes(connection, 1000UL, 241000UL, false);
    check(connects.empty(), "a connect was tried without an address");
    check(connection.failures() == 0U && connection.currentBackoffMs() == NivaloReconnectPolicy::InitialBackoffMs,
          "the back-off grew while there was no address");

    // The address comes: the first try within a second.
    connection.service(now, true);
    check(connection.nextAttemptAt() - now <= 1000UL, "the first try after the address isn't due within a second");
    now = passes(connection, now + 100UL, now + 1100UL, true);
    check(connects.size() == 1U, "no try, or more than one, in the first second with an address");

    // Nivalo doesn't answer for three minutes with the address there: the back-off grows to its longest.
    now = passes(connection, now, now + 180000UL, true);
    const size_t tried = connects.size();
    const unsigned long dueAt = connection.nextAttemptAt();
    check(tried > 2U && connection.currentBackoffMs() == NivaloReconnectPolicy::MaximumBackoffMs,
          "the back-off didn't grow while Nivalo didn't answer");

    // The address goes for four minutes: nothing is tried, the pause stays where it was.
    now = passes(connection, now, now + 240000UL, false);
    check(connects.size() == tried, "a connect was tried after the address went");
    check(connection.currentBackoffMs() == NivaloReconnectPolicy::MaximumBackoffMs && connection.nextAttemptAt() == dueAt,
          "the back-off changed while there was no address");

    // It comes back: the pause starts over, so the next try goes within a second, and the one after a second later.
    connection.service(now, true);
    check(connection.nextAttemptAt() - now <= 1000UL && connection.currentBackoffMs() == NivaloReconnectPolicy::InitialBackoffMs,
          "the pause didn't start over when the address came back");
    now = passes(connection, now + 100UL, now + 1100UL, true);
    check(connects.size() == tried + 1U, "no try, or more than one, in the first second with the address back");
    check(connection.currentBackoffMs() == 2000UL, "the back-off after the address came back didn't grow from its first step");
    return failures == 0 ? 0 : 1;
}

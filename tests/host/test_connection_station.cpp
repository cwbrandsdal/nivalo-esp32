// No MQTT try while the station has no address (#185): NivaloConnection::service() looks nothing up and opens
// nothing then, and its retry policy waits as it is, so the try that is due goes out in the first pass with an
// address. The fake PubSubClient records every CONNECT it is asked for, and fails it.

#include "NivaloConnection.h"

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

// A pass every 100 ms from `from` up to `to`, all with or all without an address; returns `to`.
unsigned long passes(NivaloConnection &connection, unsigned long from, unsigned long to, bool stationUp)
{
    for (unsigned long now = from; now < to; now += 100UL) connection.service(now, stationUp);
    return to;
}
} // namespace

int main()
{
    NivaloConnection connection;
    check(connection.configure("broker.example.com", 8883U, "client", "user", "secret", "c/#", "o/#", "availability",
                               &will, nullptr),
          "the connection could not be configured");
    const std::vector<PubSubClient::Connect> &connects = connection.client().connects;

    // A start in a power cut: four minutes without an address. Nothing is tried, the back-off stays at its first step.
    unsigned long now = passes(connection, 1000UL, 241000UL, false);
    check(connects.empty(), "a connect was tried without an address");
    check(connection.failures() == 0U && connection.currentBackoffMs() == NivaloReconnectPolicy::InitialBackoffMs,
          "the back-off grew while there was no address");

    // The address comes: the first try goes out in that very pass.
    connection.service(now, true);
    check(connects.size() == 1U, "the first pass with an address tried nothing");

    // It failed: the next one is due 1 to 1.25 s later, and with the address nothing goes before that.
    const unsigned long dueAt = connection.nextAttemptAt();
    const unsigned long backoff = connection.currentBackoffMs();
    check(dueAt - now >= 1000UL && dueAt - now <= 1250UL && backoff == 2000UL,
          "the first failure didn't start the first pause");
    now = passes(connection, now + 100UL, dueAt, true);
    check(connects.size() == 1U, "a try went out before its pause was over");

    // The address goes just as the pause ends, for four minutes: nothing is tried, the pause stays where it was.
    now = passes(connection, now, now + 240000UL, false);
    check(connects.size() == 1U, "a connect was tried after the address went");
    check(connection.failures() == 1U && connection.currentBackoffMs() == backoff && connection.nextAttemptAt() == dueAt,
          "the back-off changed while there was no address");

    // It comes back: the try that was due goes out at once.
    connection.service(now, true);
    check(connects.size() == 2U, "the first pass with the address back tried nothing");
    return failures == 0 ? 0 : 1;
}

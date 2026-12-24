// A broker connection that fails for want of memory says so at its first failure, and only then (#190): the TLS
// client's error is this try's or none, and memory that ran out during the try counts even when TLS gave only -1 (a
// starved handshake waits until its time-out). The fakes: a PubSubClient that fails every CONNECT, a TLS client whose
// error stays until a test changes it (as the core's does when its own name lookup fails), the name lookup, and the
// memory numbers.

#include "NivaloConnection.h"
#include "WiFi.h"
#include "memory_fake.h"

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

// The next try, at the time it is due.
void tryAgain(NivaloConnection &connection) { connection.service(connection.nextAttemptAt(), true); }
} // namespace

int main()
{
    NivaloConnection connection;
    check(connection.configure("broker.example.com", 8883U, "client", "user", "secret", "c/#", "o/#", "availability",
                               &will, nullptr),
          "the connection could not be configured");
    const std::vector<PubSubClient::Connect> &connects = connection.client().connects;

    // A sketch keeps so much that the handshake can't get buffers: allocations fail, and TLS gives only its time-out.
    memoryfake::memory.freeBytes = 50000U;
    memoryfake::failing = true;
    fakeTlsLastError() = -1;
    connection.service(1000UL, true);
    check(connects.size() == 1U && WiFi.lookups == 1U, "the first try wasn't made");
    check(connection.lastFailure() == MQTT_CONNECT_FAILED && connection.lastTlsError() == -1, "not the time-out");
    check(connection.lastFailedForMemory(), "a handshake starved of memory wasn't called a lack of memory");
    check(connection.freeBeforeLastTry() == 50000U, "not what was free before the try");
    memoryfake::failing = false;

    // The memory is back, and the broker's name isn't found. The TLS client still holds the earlier failure's -141
    // (an allocation failed) and isn't asked: nothing about memory.
    memoryfake::memory.freeBytes = 120000U;
    fakeTlsLastError() = -141;
    WiFi.found = false;
    tryAgain(connection);
    check(connection.failures() == 2U && WiFi.lookups == 2U, "the second try wasn't made");
    check(connects.size() == 1U, "the TLS client connected after a failed name lookup");
    check(connection.lastTlsError() == 0, "a failed name lookup gave the earlier TLS error");
    check(!connection.lastFailedForMemory(), "a failed name lookup was called a lack of memory");
    WiFi.found = true;

    // TLS says so itself: PSA ran out.
    tryAgain(connection);
    check(connects.size() == 2U && connection.lastTlsError() == -141 && connection.lastFailedForMemory(),
          "PSA's own lack of memory wasn't called one");

    // A refused certificate, and a time-out with memory to spare: neither is memory.
    fakeTlsLastError() = -0x2700;
    tryAgain(connection);
    check(connects.size() == 3U && !connection.lastFailedForMemory(), "a refused certificate was called a lack of memory");
    fakeTlsLastError() = -1;
    tryAgain(connection);
    check(connects.size() == 4U && !connection.lastFailedForMemory(), "a time-out with memory to spare was memory");

    // The lowest free: a new low under 4 KB during a try is memory run out, one above it isn't.
    NivaloMemoryWatch watch;
    memoryfake::memory.lowestBytes = 30000U;
    watch.start();
    memoryfake::memory.lowestBytes = 6000U;
    check(!watch.ranOut(), "a low of 6,000 bytes was memory run out");
    memoryfake::memory.lowestBytes = 1620U;
    check(watch.ranOut(), "a low of 1,620 bytes wasn't memory run out");
    watch.start();
    check(!watch.ranOut(), "an old low counted for the next try");

    if (failures == 0) std::printf("connection memory: ok\n");
    return failures == 0 ? 0 : 1;
}

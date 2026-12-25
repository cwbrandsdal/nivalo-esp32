// A broker connection that fails for want of memory says so at its first failure, and only then (#190). The TLS
// client's error is this try's or none (a failed name lookup leaves the core's old one in place). An exact TLS error
// decides: an allocation code is memory, any other is what it says. A bare -1 (a starved handshake waits until its
// time-out) and a refused certificate (mbedTLS's words for a signature check it had no memory for) are memory when the
// heap's lowest free fell under 4 KB during the try, or is under 4 KB already and less than a connection takes was
// free before it (the lowest free only falls). The fakes: a PubSubClient that fails every
// CONNECT, a TLS client whose error stays until a test changes it, the name lookup (1 or an error number, as in the
// 4.0 core), and the memory.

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

bool configure(NivaloConnection &connection)
{
    return connection.configure("broker.example.com", 8883U, "client", "user", "secret", "c/#", "o/#", "availability",
                                &will, nullptr);
}

// A handshake that takes the heap down to almost nothing (1,000 bytes; no lower once it is there).
void starve()
{
    if (memoryfake::memory.lowestBytes > 1000U) memoryfake::memory.lowestBytes = 1000U;
}
} // namespace

int main()
{
    // A fresh connection, memory to spare: a time-out, and a refused certificate, are what they say. A refused
    // certificate while the heap runs out is memory (with 40 KB kept by the sketch, an original ESP32's handshakes
    // ended so, at 296 bytes free). A refused key exchange is what it says, even then.
    {
        NivaloConnection connection;
        check(configure(connection), "the connection could not be configured");
        fakeTlsLastError() = -1;
        connection.service(1000UL, true);
        check(connection.client().connects.size() == 1U && !connection.lastFailedForMemory(),
              "a time-out with memory to spare was memory");
        fakeTlsLastError() = -0x2700;
        tryAgain(connection);
        check(connection.client().connects.size() == 2U && connection.lastTlsError() == -0x2700 &&
                  !connection.lastFailedForMemory(),
              "a refused certificate with memory to spare was called a lack of memory");
        fakeDuringConnect() = &starve;
        memoryfake::memory.lowestBytes = 31000U;
        tryAgain(connection);
        check(connection.client().connects.size() == 3U && connection.lastTlsError() == -0x2700 &&
                  connection.lastFailedForMemory(),
              "a refused certificate while the heap ran out wasn't called a lack of memory");
        fakeTlsLastError() = -0x7780; // MBEDTLS_ERR_SSL_HANDSHAKE_FAILURE
        memoryfake::memory.lowestBytes = 31000U;
        tryAgain(connection);
        check(connection.client().connects.size() == 4U && !connection.lastFailedForMemory(),
              "a refused handshake was called a lack of memory while the heap was out");
        fakeDuringConnect() = nullptr;
    }

    NivaloConnection connection;
    check(configure(connection), "the connection could not be configured");
    const std::vector<PubSubClient::Connect> &connects = connection.client().connects;
    const unsigned lookups = WiFi.lookups;

    // A sketch keeps so much that the handshake can't get buffers: the lowest free falls to 1 KB, TLS gives only its
    // time-out.
    memoryfake::memory.freeBytes = 50000U;
    memoryfake::memory.lowestBytes = 31000U;
    fakeDuringConnect() = &starve;
    fakeTlsLastError() = -1;
    connection.service(1000UL, true);
    check(connects.size() == 1U && WiFi.lookups == lookups + 1U, "the first try wasn't made");
    check(connection.lastFailure() == MQTT_CONNECT_FAILED && connection.lastTlsError() == -1, "not the time-out");
    check(connection.lastFailedForMemory(), "a handshake starved of memory wasn't called a lack of memory");
    check(connection.freeBeforeLastTry() == 50000U, "not what was free before the try");
    fakeDuringConnect() = nullptr;

    // The next try starves the same way, but can't take the lowest free lower: still memory.
    tryAgain(connection);
    check(connects.size() == 2U && connection.lastFailedForMemory(), "the second starved try wasn't memory");

    // The broker's name isn't found (an error number, not 0). The TLS client still holds an earlier -141 (an
    // allocation failed) and isn't asked: nothing about memory.
    fakeTlsLastError() = -141;
    WiFi.found = false;
    tryAgain(connection);
    check(WiFi.lookups == lookups + 3U, "the third try wasn't made");
    check(connects.size() == 2U, "the TLS client connected after a failed name lookup");
    check(connection.lastTlsError() == 0, "a failed name lookup gave the earlier TLS error");
    check(!connection.lastFailedForMemory(), "a failed name lookup was called a lack of memory");
    WiFi.found = true;

    // TLS says so itself: PSA ran out.
    tryAgain(connection);
    check(connects.size() == 3U && connection.lastTlsError() == -141 && connection.lastFailedForMemory(),
          "PSA's own lack of memory wasn't called one");

    // The lowest free: a new low under 4 KB during a try is memory run out, one above it isn't. An old low under 4 KB
    // is when less than a connection takes was free before the try, and isn't with more.
    NivaloMemoryWatch watch;
    memoryfake::memory.freeBytes = 90000U;
    memoryfake::memory.lowestBytes = 30000U;
    watch.start();
    memoryfake::memory.lowestBytes = 6000U;
    check(!watch.ranOut(), "a low of 6,000 bytes was memory run out");
    memoryfake::memory.lowestBytes = 1620U;
    check(watch.ranOut(), "a low of 1,620 bytes wasn't memory run out");
    watch.start();
    check(!watch.ranOut(), "an old low counted for a try with 90 KB free before it");
    memoryfake::memory.freeBytes = 50000U;
    watch.start();
    check(watch.ranOut(), "an old low under 4 KB didn't count for a try with 50 KB free before it");

    if (failures == 0) std::printf("connection memory: ok\n");
    return failures == 0 ? 0 : 1;
}

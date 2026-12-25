#ifndef NIVALO_MEMORY_H
#define NIVALO_MEMORY_H

// The memory a sketch and TLS can really use: internal RAM that takes single bytes. On an original ESP32,
// ESP.getFreeHeap() also counts the instruction RAM that takes only whole 32-bit words, which neither can use
// (#172); PSRAM isn't counted either.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct NivaloMemory
{
    uint32_t totalBytes = 0U;
    uint32_t freeBytes = 0U;
    // The lowest free since the start.
    uint32_t lowestBytes = 0U;
    uint32_t largestBlockBytes = 0U;
};

NivaloMemory nivaloMemory();

// About what one TLS connection takes while it connects, on top of what it leaves: a broker connection on an
// original ESP32 went from 76,488 bytes free to 16,036 at its lowest (#190).
static const uint32_t NivaloTlsConnectBytes = 60U * 1024U;

// The lowest free under this, reached during a connection, is memory run out: with 20 KB kept by the sketch, a broker
// connection on an original ESP32 went down to 4,176 bytes and took twice as long (#190).
static const uint32_t NivaloMemoryStarvedBytes = 4U * 1024U;

// An update's download needs about this much more than the broker connection: it starts with 6 to 7 KB less free
// than the connection did, and its TLS takes as much. On an original ESP32 the lowest free was 18,776 bytes while
// connecting and 12,240 during the update with 20 KB kept by the sketch, 8,868 and 2,880 with 30 KB (#190).
static const uint32_t NivaloUpdateExtraBytes = 6U * 1024U;
// A first connection whose lowest free stays under this leaves an update too little: the console warns.
static const uint32_t NivaloUpdateWarnBytes = 8U * 1024U;

// Whether the board has PSRAM running: TLS takes its large buffers there, so the figures above don't apply.
bool nivaloMemoryHasPsram();

// Whether memory ran out while something was done (start(), then ranOut()): the lowest free since the board's start
// fell to under NivaloMemoryStarvedBytes in between, or is under it already and less than NivaloTlsConnectBytes was
// free at start() (the lowest only falls: a second try that starves as the first did can't take it lower; with 40 KB
// kept, a board's tries went to 508 bytes, then 204, then 204). A TLS handshake that can't get buffers for what
// arrives doesn't say so: it waits until its time-out, -1. (What fails for want of one large piece says so in its own
// error.) The heap's failed-allocation hook isn't used: it has one slot, which may be the sketch's.
class NivaloMemoryWatch
{
public:
    void start()
    {
        const NivaloMemory memory = nivaloMemory();
        _freeBytes = memory.freeBytes;
        _lowestBytes = memory.lowestBytes;
    }
    bool ranOut() const
    {
        const uint32_t lowest = nivaloMemory().lowestBytes;
        return lowest < NivaloMemoryStarvedBytes && (lowest < _lowestBytes || _freeBytes < NivaloTlsConnectBytes);
    }
    // What was free at start().
    uint32_t freeBytes() const { return _freeBytes; }

private:
    uint32_t _freeBytes = 0U;
    uint32_t _lowestBytes = 0U;
};

// True when a TLS connection (WiFiClientSecure::lastError()) failed for want of memory. An exact error decides: an
// allocation code of mbedTLS or PSA is memory, any other code below -1 is what it says. Two ask ranOut
// (NivaloMemoryWatch::ranOut()): a bare -1 (TCP, or a handshake's time-out), and a refused certificate, which is what
// mbedTLS reports for a signature check it had no memory for (with 40 KB kept by the sketch, an original ESP32's
// handshakes ended so, five times in a row, at 296 bytes free).
inline bool nivaloTlsShortOfMemory(int tlsError, bool ranOut)
{
    switch (tlsError)
    {
    case -141:    // PSA_ERROR_INSUFFICIENT_MEMORY
    case -0x7F00: // MBEDTLS_ERR_SSL_ALLOC_FAILED
    case -0x3F80: // MBEDTLS_ERR_PK_ALLOC_FAILED
    case -0x2880: // MBEDTLS_ERR_X509_ALLOC_FAILED
    case -0x4D80: // MBEDTLS_ERR_ECP_ALLOC_FAILED
    case -0x6180: // MBEDTLS_ERR_CIPHER_ALLOC_FAILED
    case -0x5180: // MBEDTLS_ERR_MD_ALLOC_FAILED
    case -0x1180: // MBEDTLS_ERR_PEM_ALLOC_FAILED
    case -0x006A: // MBEDTLS_ERR_ASN1_ALLOC_FAILED
    case -0x0010: // MBEDTLS_ERR_MPI_ALLOC_FAILED
        return true;
    case -1:
    case -0x2700: // MBEDTLS_ERR_X509_CERT_VERIFY_FAILED
        return ranOut;
    default:
        return false;
    }
}

// The plain line for it, with the numbers: "not enough free memory to connect: 47 KB free, about 60 KB needed.
// Your sketch and its libraries must use less".
inline void nivaloDescribeMemoryShortage(char *out, size_t capacity, const char *doing, uint32_t freeBytes)
{
    snprintf(out, capacity,
             "not enough free memory to %s: %lu KB free, about %lu KB needed. Your sketch and its libraries must "
             "use less",
             doing, (unsigned long)((freeBytes + 512U) / 1024U), (unsigned long)(NivaloTlsConnectBytes / 1024U));
}

#endif

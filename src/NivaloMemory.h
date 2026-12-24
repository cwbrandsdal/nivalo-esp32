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

// Allocations that failed, on any task, since the first call (two readings that differ: one failed in between).
// The first call registers the heap's failed-allocation hook, heap_caps_register_failed_alloc_callback(): a sketch
// that registers its own after Nivalo's begin() replaces it, and NivaloMemoryWatch then has only the lowest free to
// go by. Always 0 on the virtual board.
uint32_t nivaloFailedAllocations();

// The lowest free under this, reached during a connection, is memory run out: with 20 KB kept by the sketch, a broker
// connection on an original ESP32 went down to 4,176 bytes and took twice as long (#190).
static const uint32_t NivaloMemoryStarvedBytes = 4U * 1024U;

// Whether memory ran out while something was done (start(), then ranOut()): an allocation failed in between, or the
// lowest free since the start fell under NivaloMemoryStarvedBytes. A TLS handshake that can't get buffers for what
// arrives doesn't say so: it waits until its time-out, -1.
class NivaloMemoryWatch
{
public:
    void start()
    {
        const NivaloMemory memory = nivaloMemory();
        _freeBytes = memory.freeBytes;
        _lowestBytes = memory.lowestBytes;
        _failedAllocations = nivaloFailedAllocations();
    }
    bool ranOut() const
    {
        const uint32_t lowest = nivaloMemory().lowestBytes;
        return nivaloFailedAllocations() != _failedAllocations ||
               (lowest < _lowestBytes && lowest < NivaloMemoryStarvedBytes);
    }
    // What was free at start().
    uint32_t freeBytes() const { return _freeBytes; }

private:
    uint32_t _freeBytes = 0U;
    uint32_t _lowestBytes = 0U;
    uint32_t _failedAllocations = 0U;
};

// True when a TLS connection (WiFiClientSecure::lastError()) failed for want of memory: memory ran out while it was
// made (NivaloMemoryWatch::ranOut()), or mbedTLS or PSA said so. Nothing else is: not a certificate the client
// refused, nor -1 (TCP, a time-out) or 0 alone.
inline bool nivaloTlsShortOfMemory(int tlsError, bool ranOut)
{
    if (ranOut) return true;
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

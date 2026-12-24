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

// True when a TLS connection (WiFiClientSecure::lastError()) failed for want of memory: mbedTLS or PSA said so,
// or it failed in TLS with less free before it than a connection takes. A certificate the client refused is
// never memory; -1 (DNS, TCP, a time-out) and 0 aren't TLS.
inline bool nivaloTlsShortOfMemory(int tlsError, uint32_t freeBytes)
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
    case -0x2700: // MBEDTLS_ERR_X509_CERT_VERIFY_FAILED
        return false;
    default:
        return tlsError < -1 && freeBytes < NivaloTlsConnectBytes;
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

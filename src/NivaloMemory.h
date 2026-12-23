#ifndef NIVALO_MEMORY_H
#define NIVALO_MEMORY_H

// The memory a sketch and TLS can really use: internal RAM that takes single bytes. On an original ESP32,
// ESP.getFreeHeap() also counts the instruction RAM that takes only whole 32-bit words, which neither can use
// (#172); PSRAM isn't counted either.

#include <stdint.h>

struct NivaloMemory
{
    uint32_t totalBytes = 0U;
    uint32_t freeBytes = 0U;
    // The lowest free since the start.
    uint32_t lowestBytes = 0U;
    uint32_t largestBlockBytes = 0U;
};

NivaloMemory nivaloMemory();

#endif

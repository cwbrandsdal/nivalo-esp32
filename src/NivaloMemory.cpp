// The memory a sketch and TLS can really use (NivaloMemory.h).
#include "NivaloMemory.h"

#if defined(NIVALO_VIRTUAL_BOARD)
#include <Esp.h>
#else
#include <esp_heap_caps.h>
#endif

NivaloMemory nivaloMemory()
{
    NivaloMemory memory;
#if defined(NIVALO_VIRTUAL_BOARD)
    memory.totalBytes = ESP.getHeapSize();
    memory.freeBytes = ESP.getFreeHeap();
    memory.lowestBytes = ESP.getMinFreeHeap();
    memory.largestBlockBytes = ESP.getMaxAllocHeap();
#else
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    memory.totalBytes = (uint32_t)heap_caps_get_total_size(caps);
    memory.freeBytes = (uint32_t)heap_caps_get_free_size(caps);
    memory.lowestBytes = (uint32_t)heap_caps_get_minimum_free_size(caps);
    memory.largestBlockBytes = (uint32_t)heap_caps_get_largest_free_block(caps);
#endif
    if (memory.freeBytes > memory.totalBytes) memory.freeBytes = memory.totalBytes;
    return memory;
}

bool nivaloMemoryHasPsram()
{
#if defined(NIVALO_VIRTUAL_BOARD)
    return false;
#else
    return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0U;
#endif
}

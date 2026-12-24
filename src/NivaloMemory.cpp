// The memory a sketch and TLS can really use (NivaloMemory.h).
#include "NivaloMemory.h"

#if defined(NIVALO_VIRTUAL_BOARD)
#include <Esp.h>
#else
#include <esp_attr.h>
#include <esp_heap_caps.h>

namespace
{
// The heap calls the hook in the failing caller's context, from any task: it is in IRAM, and the count a plain word
// (an increment lost between two tasks still changes it).
volatile uint32_t failedAllocations = 0U;
bool hooked = false;

void IRAM_ATTR countFailedAllocation(size_t, uint32_t, const char *)
{
    failedAllocations = failedAllocations + 1U;
}
} // namespace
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

uint32_t nivaloFailedAllocations()
{
#if defined(NIVALO_VIRTUAL_BOARD)
    return 0U;
#else
    // Two tasks that both see it unset register the same hook twice.
    if (!hooked) hooked = heap_caps_register_failed_alloc_callback(&countFailedAllocation) == ESP_OK;
    return failedAllocations;
#endif
}

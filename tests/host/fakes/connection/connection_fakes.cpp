// Definitions for the connection fakes: the Wi-Fi object and NivaloMemory.h's functions.
#include "WiFi.h"
#include "memory_fake.h"

WiFiClass WiFi;

namespace memoryfake
{
NivaloMemory memory = [] {
    NivaloMemory value;
    value.totalBytes = 300000U;
    value.freeBytes = 90000U;
    value.lowestBytes = 60000U;
    value.largestBlockBytes = 60000U;
    return value;
}();
bool failing = false;
} // namespace memoryfake

namespace
{
uint32_t failedAllocations = 0U;
} // namespace

NivaloMemory nivaloMemory() { return memoryfake::memory; }

uint32_t nivaloFailedAllocations()
{
    if (memoryfake::failing) ++failedAllocations;
    return failedAllocations;
}

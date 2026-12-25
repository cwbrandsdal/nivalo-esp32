// Definitions for the connection fakes: the Wi-Fi object and NivaloMemory.h's numbers.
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
} // namespace memoryfake

NivaloMemory nivaloMemory() { return memoryfake::memory; }

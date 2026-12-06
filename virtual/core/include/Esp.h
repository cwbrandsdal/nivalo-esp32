// Arduino-ESP32's ESP object on the virtual board. Heap figures are the process's, labelled synthetic by
// the SDK's vitals on a virtual device; restart() restarts the sketch (NivaloVirtualBoard.h).
#ifndef ESP_H
#define ESP_H

#include <stdint.h>

class EspClass
{
public:
    [[noreturn]] void restart();
    uint32_t getHeapSize();
    uint32_t getFreeHeap();
    uint32_t getMinFreeHeap();
    uint32_t getMaxAllocHeap();
    uint32_t getPsramSize();
    uint32_t getFreePsram();
    uint32_t getMinFreePsram();
    uint32_t getMaxAllocPsram();
    uint16_t getChipRevision();
    const char *getChipModel();
    uint8_t getChipCores();
    uint32_t getCpuFreqMHz() { return 240U; }
    uint32_t getCycleCount();
    const char *getSdkVersion() { return "v4.4.7-virtual"; }
    uint32_t getFlashChipSize() { return 4U * 1024U * 1024U; }
    uint32_t getFlashChipSpeed() { return 80000000U; }
    uint32_t getSketchSize();
    uint32_t getFreeSketchSpace() { return 1966080U; }
    uint64_t getEfuseMac();
};

extern EspClass ESP;

#endif

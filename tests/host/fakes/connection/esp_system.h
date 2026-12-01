// Host stand-in for <esp_system.h>.
#ifndef NIVALO_HOST_FAKE_ESP_SYSTEM_H
#define NIVALO_HOST_FAKE_ESP_SYSTEM_H
#include <stdint.h>
inline uint32_t esp_random() { return 0x12345678U; }
#endif

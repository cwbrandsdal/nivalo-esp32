// PSRAM: the virtual board reports one only where the chip target's recipe starts it (the ESP32-S2's,
// BOARD_HAS_PSRAM), so the SDK's memory checks behave as on a board built from the same recipe.
#ifndef NIVALO_VIRTUAL_ESP32_HAL_PSRAM_H
#define NIVALO_VIRTUAL_ESP32_HAL_PSRAM_H

#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif
bool psramInit(void);
bool psramFound(void);
void *ps_malloc(size_t size);
void *ps_calloc(size_t n, size_t size);
void *ps_realloc(void *ptr, size_t size);
#ifdef __cplusplus
}
#endif

#endif

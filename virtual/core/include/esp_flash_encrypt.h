// Flash encryption on the virtual board: off, as on the stock boards the recipes target.
#ifndef NIVALO_VIRTUAL_ESP_FLASH_ENCRYPT_H
#define NIVALO_VIRTUAL_ESP_FLASH_ENCRYPT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif
bool esp_flash_encryption_enabled(void);
#ifdef __cplusplus
}
#endif

#endif

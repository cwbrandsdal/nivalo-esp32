// NVS initialization on the virtual board: nothing to initialize.
#ifndef NIVALO_VIRTUAL_NVS_FLASH_H
#define NIVALO_VIRTUAL_NVS_FLASH_H

#include <nvs.h>

#ifdef __cplusplus
extern "C" {
#endif
esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_erase(void);
#ifdef __cplusplus
}
#endif

#endif

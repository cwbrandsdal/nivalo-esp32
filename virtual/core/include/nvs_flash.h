// NVS initialization on the virtual board. Erasing clears the store and its file, and NVS stays uninitialized
// until nvs_flash_init, as on the board.
#ifndef NIVALO_VIRTUAL_NVS_FLASH_H
#define NIVALO_VIRTUAL_NVS_FLASH_H

#include <nvs.h>

#ifdef __cplusplus
extern "C" {
#endif
esp_err_t nvs_flash_init(void);
esp_err_t nvs_flash_erase(void);
esp_err_t nvs_flash_init_partition(const char *partition_label);
esp_err_t nvs_flash_erase_partition(const char *part_name);
#ifdef __cplusplus
}
#endif

#endif

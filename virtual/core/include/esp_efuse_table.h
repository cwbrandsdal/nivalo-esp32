// The eFuse fields the SDK reads, on the virtual board (all read 0).
#ifndef NIVALO_VIRTUAL_ESP_EFUSE_TABLE_H
#define NIVALO_VIRTUAL_ESP_EFUSE_TABLE_H

#include <esp_efuse.h>

#ifdef __cplusplus
extern "C" {
#endif
extern const esp_efuse_desc_t *ESP_EFUSE_FLASH_TYPE[];
extern const esp_efuse_desc_t *ESP_EFUSE_FLASH_CRYPT_CNT[];
extern const esp_efuse_desc_t *ESP_EFUSE_SPI_BOOT_CRYPT_CNT[];
extern const esp_efuse_desc_t *ESP_EFUSE_ABS_DONE_0[];
extern const esp_efuse_desc_t *ESP_EFUSE_SECURE_BOOT_EN[];
#ifdef __cplusplus
}
#endif

#endif

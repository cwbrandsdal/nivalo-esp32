// SPI flash on the virtual board: none; reads fail.
#ifndef NIVALO_VIRTUAL_ESP_FLASH_H
#define NIVALO_VIRTUAL_ESP_FLASH_H

#include <esp_err.h>
#include <stddef.h>
#include <stdint.h>

typedef struct esp_flash_t esp_flash_t;

#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_flash_read(esp_flash_t *chip, void *buffer, uint32_t address, uint32_t length);
esp_err_t esp_flash_get_size(esp_flash_t *chip, uint32_t *out_size);
#ifdef __cplusplus
}
#endif

#endif

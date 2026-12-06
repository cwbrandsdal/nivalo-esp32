// eFuses on the virtual board: every bit reads 0 (no secure boot, no flash encryption, the defaults).
#ifndef NIVALO_VIRTUAL_ESP_EFUSE_H
#define NIVALO_VIRTUAL_ESP_EFUSE_H

#include <esp_err.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct
{
    int efuse_block;
    uint8_t bit_start;
    uint16_t bit_count;
} esp_efuse_desc_t;

#ifdef __cplusplus
extern "C" {
#endif
bool esp_efuse_read_field_bit(const esp_efuse_desc_t *field[]);
esp_err_t esp_efuse_read_field_blob(const esp_efuse_desc_t *field[], void *dst, size_t dst_size_bits);
uint32_t esp_efuse_get_chip_ver(void);
#ifdef __cplusplus
}
#endif

#endif

// ESP-IDF's system functions on the virtual board.
#ifndef NIVALO_VIRTUAL_ESP_SYSTEM_H
#define NIVALO_VIRTUAL_ESP_SYSTEM_H

#include <esp_err.h>
#include <esp_mac.h>
#include <stddef.h>
#include <stdint.h>

typedef enum
{
    ESP_RST_UNKNOWN,
    ESP_RST_POWERON,
    ESP_RST_EXT,
    ESP_RST_SW,
    ESP_RST_PANIC,
    ESP_RST_INT_WDT,
    ESP_RST_TASK_WDT,
    ESP_RST_WDT,
    ESP_RST_DEEPSLEEP,
    ESP_RST_BROWNOUT,
    ESP_RST_SDIO,
    ESP_RST_USB,
    ESP_RST_JTAG,
    ESP_RST_EFUSE,
    ESP_RST_PWR_GLITCH,
    ESP_RST_CPU_LOCKUP
} esp_reset_reason_t;

typedef enum
{
    CHIP_ESP32 = 1,
    CHIP_ESP32S2 = 2,
    CHIP_ESP32S3 = 9,
    CHIP_ESP32C3 = 5,
    CHIP_ESP32C6 = 13
} esp_chip_model_t;

#define CHIP_FEATURE_EMB_FLASH (1UL << 0)
#define CHIP_FEATURE_WIFI_BGN (1UL << 1)
#define CHIP_FEATURE_BLE (1UL << 4)
#define CHIP_FEATURE_BT (1UL << 5)

typedef struct
{
    esp_chip_model_t model;
    uint32_t features;
    uint16_t full_revision;
    uint8_t cores;
    uint8_t revision;
} esp_chip_info_t;

#ifdef __cplusplus
extern "C" {
#endif
[[noreturn]] void esp_restart(void);
esp_reset_reason_t esp_reset_reason(void);
uint32_t esp_random(void);
void esp_fill_random(void *buf, size_t len);
uint32_t esp_get_free_heap_size(void);
uint32_t esp_get_free_internal_heap_size(void);
uint32_t esp_get_minimum_free_heap_size(void);
void esp_chip_info(esp_chip_info_t *out_info);
const char *esp_get_idf_version(void);
#ifdef __cplusplus
}
#endif

#endif

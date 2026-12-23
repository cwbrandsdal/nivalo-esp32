// MAC addresses on the virtual board: a stable, locally administered address per device identity, read as ESP-IDF
// 6.1.1 reads the chip's. The factory and base MAC are six bytes; on the ESP32-C6, which has 802.15.4,
// esp_efuse_mac_get_default() and the 802.15.4 address are eight, the six with ff:fe in their middle.
#ifndef NIVALO_VIRTUAL_ESP_MAC_H
#define NIVALO_VIRTUAL_ESP_MAC_H

#include <esp_err.h>
#include <stdint.h>

typedef enum
{
    ESP_MAC_WIFI_STA,
    ESP_MAC_WIFI_SOFTAP,
    ESP_MAC_BT,
    ESP_MAC_ETH,
    ESP_MAC_IEEE802154,
    ESP_MAC_BASE,
    ESP_MAC_EFUSE_FACTORY,
    ESP_MAC_EFUSE_CUSTOM,
    ESP_MAC_EFUSE_EXT
} esp_mac_type_t;

#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type);
esp_err_t esp_efuse_mac_get_default(uint8_t *mac);
#ifdef __cplusplus
}
#endif

#endif

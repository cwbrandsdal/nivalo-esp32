// MAC addresses on the virtual board: a stable, locally administered address per device identity.
#ifndef NIVALO_VIRTUAL_ESP_MAC_H
#define NIVALO_VIRTUAL_ESP_MAC_H

#include <esp_err.h>
#include <stdint.h>

typedef enum
{
    ESP_MAC_WIFI_STA,
    ESP_MAC_WIFI_SOFTAP,
    ESP_MAC_BT,
    ESP_MAC_ETH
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

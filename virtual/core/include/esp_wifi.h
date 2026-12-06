// The Wi-Fi driver's functions the SDK calls, on the virtual board (no radio: settings are kept and
// reported back).
#ifndef NIVALO_VIRTUAL_ESP_WIFI_H
#define NIVALO_VIRTUAL_ESP_WIFI_H

#include <esp_err.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_wifi_set_max_tx_power(int8_t power);
esp_err_t esp_wifi_get_max_tx_power(int8_t *power);
#ifdef __cplusplus
}
#endif

#endif

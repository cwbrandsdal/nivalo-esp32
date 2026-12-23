#include "NivaloHardwareId.h"

#include <esp_mac.h>
#include <string.h>

bool nivaloReadHardwareIdentity(NivaloHardwareIdentity &out)
{
    memset(&out, 0, sizeof(out));
    uint8_t mac[6] = {0};
    // ESP_MAC_EFUSE_FACTORY: always the six bytes (ESP-IDF 6.1.1's mac_addr.c), checked against its CRC on the ESP32.
    if (esp_read_mac(mac, ESP_MAC_EFUSE_FACTORY) != ESP_OK) return false;
    nivaloFormatHardwareIdentity(mac, out);
    return true;
}

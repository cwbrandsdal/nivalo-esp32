#ifndef NIVALO_HARDWARE_ID_H
#define NIVALO_HARDWARE_ID_H

// The board's identity as setup over USB and the claim name it (README, "Setup over USB"): the chip's six-byte factory
// MAC from eFuse, and the two texts made from it, in the forms boards were claimed with, on every chip:
// - the MAC address, byte 0 first, upper case: "24:6F:28:AB:CD:EF";
// - the hardware ID, "esp32-" and the bytes from the last to the first, lower case: "esp32-efcdab286f24"
//   (NivaloCliProvisioningPolicy::isHardwareId()).
// esp_efuse_mac_get_default() and Arduino's ESP.getEfuseMac() aren't it: on a chip with 802.15.4 (the ESP32-C6) they
// give eight bytes, the factory MAC with ff:fe in its middle. Arduino-free: the host tests run the texts.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct NivaloHardwareIdentity
{
    char macAddress[18];
    char hardwareId[19];
};

// Both texts from the six factory bytes.
inline void nivaloFormatHardwareIdentity(const uint8_t mac[6], NivaloHardwareIdentity &out)
{
    snprintf(out.macAddress, sizeof(out.macAddress), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3],
             mac[4], mac[5]);
    snprintf(out.hardwareId, sizeof(out.hardwareId), "esp32-%02x%02x%02x%02x%02x%02x", mac[5], mac[4], mac[3], mac[2],
             mac[1], mac[0]);
}

// The factory MAC read from eFuse now, and both texts; false (and out emptied) when it can't be read.
bool nivaloReadHardwareIdentity(NivaloHardwareIdentity &out);

#endif

// The board's identity (NivaloHardwareId.h) from the chip's eFuse as ESP-IDF 6.1.1 reads it: the six factory bytes
// on every chip, though esp_efuse_mac_get_default() gives eight on the ESP32-C6 (ff:fe in their middle). The ESP32's
// texts are pinned: boards were claimed under them. The C6's ID must pass the SDK's own claim check.
#include "NivaloCliProvisioningPolicy.h"
#include "NivaloHardwareId.h"

#include <esp_mac.h>

#include <stdio.h>
#include <string.h>

#include <string>

namespace
{
int failures = 0;

void require(bool condition, const std::string &what)
{
    if (!condition)
    {
        fprintf(stderr, "FAIL: %s\n", what.c_str());
        failures++;
    }
}

// The chip the reads come from: its factory MAC, whether it has 802.15.4 (the C6), and whether eFuse can be read.
uint8_t factory[6] = {0};
bool extended = false;
bool readable = true;
} // namespace

esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    if (!readable || type != ESP_MAC_EFUSE_FACTORY) return ESP_FAIL;
    memcpy(mac, factory, 6U);
    return ESP_OK;
}

// As ESP-IDF's: the factory MAC, and on a chip with 802.15.4 its MAC_EXT (ff:fe) after the third byte: eight bytes.
esp_err_t esp_efuse_mac_get_default(uint8_t *mac)
{
    if (!readable) return ESP_FAIL;
    if (!extended)
    {
        memcpy(mac, factory, 6U);
        return ESP_OK;
    }
    const uint8_t eight[8] = {factory[0], factory[1], factory[2], 0xFFU, 0xFEU, factory[3], factory[4], factory[5]};
    memcpy(mac, eight, sizeof(eight));
    return ESP_OK;
}

namespace
{
NivaloHardwareIdentity readFrom(const uint8_t mac[6], bool hasIeee802154, bool &ok)
{
    memcpy(factory, mac, 6U);
    extended = hasIeee802154;
    readable = true;
    NivaloHardwareIdentity identity;
    ok = nivaloReadHardwareIdentity(identity);
    return identity;
}
} // namespace

int main()
{
    bool ok = false;

    // The ESP32 (no 802.15.4): the texts boards were claimed with.
    const uint8_t esp32[6] = {0x24, 0x6F, 0x28, 0xAB, 0xCD, 0xEF};
    NivaloHardwareIdentity original = readFrom(esp32, false, ok);
    require(ok, "the ESP32's MAC reads");
    require(strcmp(original.macAddress, "24:6F:28:AB:CD:EF") == 0, std::string("the ESP32's MAC: ") + original.macAddress);
    require(strcmp(original.hardwareId, "esp32-efcdab286f24") == 0, std::string("the ESP32's ID: ") + original.hardwareId);

    // The ESP32-C6: eight bytes from the default read (40:4C:CA:FF:FE:12:34:56), six from the factory one.
    const uint8_t c6[6] = {0x40, 0x4C, 0xCA, 0x12, 0x34, 0x56};
    NivaloHardwareIdentity chip = readFrom(c6, true, ok);
    require(ok, "the C6's MAC reads");
    require(strcmp(chip.macAddress, "40:4C:CA:12:34:56") == 0, std::string("the C6's MAC: ") + chip.macAddress);
    require(strcmp(chip.hardwareId, "esp32-563412ca4c40") == 0, std::string("the C6's ID: ") + chip.hardwareId);
    require(NivaloCliProvisioningPolicy::isHardwareId(chip.hardwareId, strlen(chip.hardwareId)),
            "the C6's ID passes the SDK's own claim check");

    // eFuse that can't be read: no identity, nothing to match.
    readable = false;
    NivaloHardwareIdentity none;
    require(!nivaloReadHardwareIdentity(none) && none.macAddress[0] == '\0' && none.hardwareId[0] == '\0',
            "an unreadable eFuse gives no identity");

    if (failures == 0) printf("hardware identity: ESP32 texts as claimed, the C6's from its six factory bytes\n");
    return failures == 0 ? 0 : 1;
}

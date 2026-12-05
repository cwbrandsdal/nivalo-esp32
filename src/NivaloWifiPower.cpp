#include "NivaloWifiPower.h"

#include <esp_wifi.h>
#include <nvs.h>

namespace
{
// Its own namespace: not a credential, and readable without the provisioning store.
const char Namespace[] = "nivalo-radio";
const char Key[] = "txStep";

NivaloWifiPower::Policy policy;
bool loaded = false;
// A step below full power was set this boot, so full power must be set again explicitly.
bool lowered = false;
} // namespace

NivaloWifiPower::Policy &nivaloWifiPower() { return policy; }

void nivaloWifiPowerLoad()
{
    if (loaded) return;
    loaded = true;
    // nvs directly: a board that never stored a step has no namespace, which Preferences would log as an error.
    uint8_t stored = 0U;
    nvs_handle_t handle;
    if (nvs_open(Namespace, NVS_READONLY, &handle) == ESP_OK)
    {
        if (nvs_get_u8(handle, Key, &stored) != ESP_OK) stored = 0U;
        nvs_close(handle);
    }
    policy.begin(stored);
}

void nivaloWifiPowerApply()
{
    const uint8_t step = policy.step();
    if (step == 0U && !lowered) return;
    // Refused only while the radio isn't started; the next begin() applies it then.
    if (esp_wifi_set_max_tx_power(NivaloWifiPower::StepQuarterDbm[step]) == ESP_OK) lowered = step != 0U;
}

bool nivaloWifiPowerSave()
{
    nvs_handle_t handle;
    if (nvs_open(Namespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool saved = nvs_set_u8(handle, Key, policy.stored()) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return saved;
}

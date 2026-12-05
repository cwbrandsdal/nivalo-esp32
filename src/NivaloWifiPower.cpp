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
// The radio is below its maximum because of a step set this boot.
bool lowered = false;
// The radio's maximum when the SDK first lowered it (esp_wifi_set_max_tx_power() units).
int8_t ceiling = NivaloWifiPower::StepQuarterDbm[0];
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
    if (!lowered)
    {
        if (step == 0U) return;
        int8_t current = 0;
        ceiling = esp_wifi_get_max_tx_power(&current) == ESP_OK && current > 0 ? current
                                                                                : NivaloWifiPower::StepQuarterDbm[0];
    }
    const int8_t wanted = NivaloWifiPower::StepQuarterDbm[step] < ceiling ? NivaloWifiPower::StepQuarterDbm[step] : ceiling;
    // Refused only while the radio isn't started; the next begin() applies it then.
    if (esp_wifi_set_max_tx_power(step == 0U ? ceiling : wanted) == ESP_OK) lowered = step != 0U;
}

void nivaloWifiPowerFull()
{
    if (lowered && esp_wifi_set_max_tx_power(ceiling) == ESP_OK) lowered = false;
}

bool nivaloWifiPowerSave()
{
    nvs_handle_t handle;
    if (nvs_open(Namespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool saved = nvs_set_u8(handle, Key, policy.stored()) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return saved;
}

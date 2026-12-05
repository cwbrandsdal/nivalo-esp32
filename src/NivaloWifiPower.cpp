#include "NivaloWifiPower.h"

#include <esp_wifi.h>
#include <nvs.h>

namespace
{
// Its own namespace: not a credential, and readable without the provisioning store.
const char Namespace[] = "nivalo-radio";
const char Key[] = "txStep";

NivaloWifiPower::Policy policy;
// Provisioning loaded the board's step, and owns the station's joins.
bool loaded = false;
// The radio's maximum as the SDK first saw it (full power), and as the SDK last saw or set it.
enum Control
{
    UNSEEN,
    MANAGED,
    LEFT_ALONE
};
Control control = UNSEEN;
int8_t ceiling = NivaloWifiPower::StepQuarterDbm[0];
int8_t lastSet = NivaloWifiPower::StepQuarterDbm[0];

// Sets the radio's maximum and records what it reads back (the radio rounds to the steps it has).
void set(int8_t quarterDbm)
{
    if (esp_wifi_set_max_tx_power(quarterDbm) != ESP_OK) return;
    int8_t now = quarterDbm;
    lastSet = esp_wifi_get_max_tx_power(&now) == ESP_OK ? now : quarterDbm;
}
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

bool nivaloWifiPowerManaged()
{
    if (!loaded || control == LEFT_ALONE) return false;
    int8_t current = 0;
    // Not started yet: nothing to compare; the next look decides.
    if (esp_wifi_get_max_tx_power(&current) != ESP_OK) return true;
    if (control == UNSEEN)
    {
        ceiling = current;
        lastSet = current;
        control = current < NivaloWifiPower::SketchCapBelow ? LEFT_ALONE : MANAGED;
    }
    else if (current > lastSet + 2 || current < lastSet - 2)
    {
        // Back at full power: the radio started again with its default (the next apply sets the step again).
        // Anything else: someone else set it since the SDK did.
        if (current >= ceiling - 2 && current <= ceiling + 2) lastSet = current;
        else control = LEFT_ALONE;
    }
    return control == MANAGED;
}

void nivaloWifiPowerApply()
{
    // Managed() is true before the radio has started; nothing is set until it has been seen.
    if (!nivaloWifiPowerManaged() || control != MANAGED) return;
    const uint8_t step = policy.step();
    const int8_t wanted = step == 0U || NivaloWifiPower::StepQuarterDbm[step] > ceiling ? ceiling
                                                                                          : NivaloWifiPower::StepQuarterDbm[step];
    if (wanted != lastSet) set(wanted);
}

void nivaloWifiPowerFull()
{
    if (!nivaloWifiPowerManaged() || control != MANAGED) return;
    if (lastSet != ceiling) set(ceiling);
}

bool nivaloWifiPowerSave()
{
    nvs_handle_t handle;
    if (nvs_open(Namespace, NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool saved = nvs_set_u8(handle, Key, policy.stored()) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return saved;
}

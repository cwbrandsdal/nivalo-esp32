#include "NivaloBuildProfile.h"

#include "NivaloBuildConfig.h"

namespace
{
// The environment's firmware signing keys, current first.
const NivaloFirmwareSigningKey FirmwareSigningKeys[NivaloBuild::FirmwareSigningKeyCount] = {
    {NIVALO_BUILD_CURRENT_KEY_ID, NIVALO_BUILD_CURRENT_PUBLIC_KEY_PEM},
#if defined(NIVALO_BUILD_PREVIOUS_KEY_ID)
    {NIVALO_BUILD_PREVIOUS_KEY_ID, NIVALO_BUILD_PREVIOUS_PUBLIC_KEY_PEM},
#endif
};
} // namespace

void nivaloApplyBuildProfile(NivaloProvisioningConfig &config)
{
    config.claimUrl = NIVALO_BUILD_CLAIM_URL;
    config.hardwareType = NIVALO_BUILD_HARDWARE_NAME;
    config.firmwareVersion = NIVALO_BUILD_FIRMWARE_VERSION;
    config.allowPlaintextNvs = NIVALO_BUILD_ALLOW_PLAINTEXT_NVS != 0;
    config.setupButtonPin = NIVALO_BOARD_SETUP_BUTTON_PIN;
    config.setupButtonActiveLow = NIVALO_BOARD_SETUP_BUTTON_ACTIVE_LOW != 0;
    config.localDeveloperFixture = NULL;
}

void nivaloApplyBuildProfile(NivaloMqttConfig &config, const NivaloRuntimeCredentials &credentials)
{
    config.deviceId = credentials.deviceId.c_str();
    config.clientId = credentials.mqttClientId.c_str();
    config.username = credentials.mqttUsername.c_str();
    config.password = credentials.mqttPassword.c_str();
    config.host = credentials.mqttHost.c_str();
    config.port = credentials.mqttPort;
    config.transport = NIVALO_MQTT_TRANSPORT_TLS;
    // The claim's CA for the broker, else the built-in public bundle.
    config.caCertificate = credentials.mqttCaCertificate.length() > 0U ? credentials.mqttCaCertificate.c_str() : NULL;
    config.firmwareVersion = NIVALO_BUILD_FIRMWARE_VERSION;
    config.hardwareName = NIVALO_BUILD_HARDWARE_NAME;
    config.apiOrigin = NIVALO_BUILD_API_ORIGIN;
    config.firmwareSigningKeys = FirmwareSigningKeys;
    config.firmwareSigningKeyCount = NivaloBuild::FirmwareSigningKeyCount;
}

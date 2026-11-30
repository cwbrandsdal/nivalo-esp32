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

void nivaloApplyBuildProfile(NivaloDeviceConfig &config, const NivaloRuntimeCredentials &credentials)
{
    NivaloMqttConfig &mqtt = config.mqtt;
    mqtt.deviceId = credentials.deviceId.c_str();
    mqtt.clientId = credentials.mqttClientId.c_str();
    mqtt.username = credentials.mqttUsername.c_str();
    mqtt.password = credentials.mqttPassword.c_str();
    mqtt.host = credentials.mqttHost.c_str();
    mqtt.port = credentials.mqttPort;
    mqtt.transport = NIVALO_MQTT_TRANSPORT_TLS;
    // The claim's CA for the broker, else the built-in public bundle.
    mqtt.caCertificate = credentials.mqttCaCertificate.length() > 0U ? credentials.mqttCaCertificate.c_str() : NULL;
    mqtt.firmwareVersion = NIVALO_BUILD_FIRMWARE_VERSION;
    mqtt.hardwareName = NIVALO_BUILD_HARDWARE_NAME;
    mqtt.apiOrigin = NIVALO_BUILD_API_ORIGIN;
    mqtt.firmwareSigningKeys = FirmwareSigningKeys;
    mqtt.firmwareSigningKeyCount = NivaloBuild::FirmwareSigningKeyCount;
    config.statusPixel = NIVALO_BUILD_STATUS_PIXEL != 0;
}

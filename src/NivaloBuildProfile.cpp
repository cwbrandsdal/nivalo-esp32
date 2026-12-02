#include "NivaloBuildProfile.h"

#include "NivaloBuildConfig.h"

void nivaloApplyBuildProfile(NivaloProvisioningConfig &config)
{
    config.claimUrl = NIVALO_BUILD_CLAIM_URL;
    config.hardwareType = NIVALO_BUILD_HARDWARE_NAME;
    config.firmwareVersion = NIVALO_BUILD_FIRMWARE_VERSION;
    config.allowPlaintextNvs = NIVALO_BUILD_ALLOW_PLAINTEXT_NVS != 0;
    // The SDK owns no pin unless the sketch opts in (Nivalo.setupButton(NIVALO_BOOT_BUTTON)), also on
    // a board profile that has a BOOT button.
    config.setupButtonPin = -1;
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
    // The environment's release keys, current first (NivaloFirmwareTrust.cpp).
    mqtt.firmwareSigningKeys = nivaloBuildFirmwareTrust(&mqtt.firmwareSigningKeyCount);
    config.statusPixel = NIVALO_BUILD_STATUS_PIXEL != 0;
}

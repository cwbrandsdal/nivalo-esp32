// The advanced sketch: NivaloDevice and NivaloProvisioning used directly, with a validated setLed
// function and a ledState variable. Only the targets that name it build it (platformio.ini:
// featheresp32-staging, featheresp32-production, featheresp32-browser-provisioning,
// esp32-s3-devkitc-1-staging, nodemcu-32s); the project's default sketch is Hello (../main.cpp).
#include <Arduino.h>
#include <WiFi.h>
#include <NivaloDevice.h>
#include <NivaloProvisioning.h>
#include <NivaloSerialPorts.h>

#if NIVALO_BROWSER_FLASH_ARTIFACT
#include "nivalo_browser_flash_config.h"
#if !defined(NIVALO_BROWSER_FLASH_ALLOW_UNENCRYPTED_NVS_FOR_EVALUATION) || \
    NIVALO_BROWSER_FLASH_ALLOW_UNENCRYPTED_NVS_FOR_EVALUATION != 1
#error "The current browser artifact is evaluation-only and requires its explicit storage policy."
#endif
#define NIVALO_EFFECTIVE_HARDWARE_NAME "adafruit-feather-esp32-browser-evaluation"
#else
#if __has_include("nivalo_config.h")
#include "nivalo_config.h"
#else
#include "nivalo_config.example.h"
#endif
#define NIVALO_EFFECTIVE_HARDWARE_NAME NIVALO_IOT_HARDWARE_NAME
#endif

#if NIVALO_BROWSER_FLASH_ARTIFACT && NIVALO_ENABLE_LOCAL_DEVELOPER_FIXTURE
#error "Browser provisioning artifacts cannot contain a local developer fixture."
#endif

#include "nivalo_firmware_trust.h"

#ifndef NIVALO_ALLOW_PLAINTEXT_NVS
#define NIVALO_ALLOW_PLAINTEXT_NVS 0
#endif

// A staging or production image trusts the SDK's release keys of its environment
// (nivalo_firmware_trust.h). A developer build's own keys never use a reserved test key ID
// (specs/cloud-mqtt-v1.1.md section 11.2).
#if defined(NIVALO_ENVIRONMENT_STAGING) || defined(NIVALO_ENVIRONMENT_PRODUCTION)
#define NIVALO_SDK_FIRMWARE_TRUST 1
#endif
#if defined(NIVALO_FIRMWARE_CURRENT_KEY_ID) || defined(NIVALO_FIRMWARE_PREVIOUS_KEY_ID)
static constexpr bool nivaloTestKeyId(const char *keyId)
{
    return keyId[0] == 't' && keyId[1] == 'e' && keyId[2] == 's' && keyId[3] == 't' && keyId[4] == '-';
}
#endif
#ifdef NIVALO_FIRMWARE_CURRENT_KEY_ID
static_assert(sizeof(NIVALO_FIRMWARE_CURRENT_KEY_ID) > 1U && !nivaloTestKeyId(NIVALO_FIRMWARE_CURRENT_KEY_ID),
              "release firmware key IDs never start with test-");
#endif
#ifdef NIVALO_FIRMWARE_PREVIOUS_KEY_ID
static_assert(sizeof(NIVALO_FIRMWARE_PREVIOUS_KEY_ID) > 1U && !nivaloTestKeyId(NIVALO_FIRMWARE_PREVIOUS_KEY_ID),
              "release firmware key IDs never start with test-");
#endif

// The environment (staging or production) is chosen by the PlatformIO environment, which sets
// NIVALO_PRODUCT_ID, NIVALO_SECURITY_VERSION and NIVALO_API_ORIGIN (see platformio.ini).
#ifndef NIVALO_API_ORIGIN
#error "NIVALO_API_ORIGIN must be set by the build environment"
#endif
#ifndef NIVALO_DEVICE_CLAIM_URL
#define NIVALO_DEVICE_CLAIM_URL NIVALO_API_ORIGIN "/v1/device-claims/exchange"
#endif

namespace
{
constexpr bool startsWith(const char *text, const char *prefix)
{
    return *prefix == '\0' || (*text == *prefix && startsWith(text + 1, prefix + 1));
}
} // namespace

// An older local nivalo_config.h can hard-code another environment's claim URL. That would send this
// build's claim codes to the wrong platform, so refuse to build instead.
static_assert(startsWith(NIVALO_DEVICE_CLAIM_URL, NIVALO_API_ORIGIN "/"),
              "NIVALO_DEVICE_CLAIM_URL must start with this environment's NIVALO_API_ORIGIN: "
              "update or remove the claim URL in include/nivalo_config.h");

NivaloDevice device;
NivaloProvisioning provisioning;
// What goes wrong at start is said on the SDK's console: queued, then written whole to every port the
// SDK serves (on the S2's USB also while the host holds DTR low) from provisioning.loop().
NivaloConsole console;
#if defined(NIVALO_FIRMWARE_CURRENT_KEY_ID) && defined(NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM)
static const NivaloFirmwareSigningKey firmwareSigningKeys[] = {
    {NIVALO_FIRMWARE_CURRENT_KEY_ID, NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM},
#if defined(NIVALO_FIRMWARE_PREVIOUS_KEY_ID) && defined(NIVALO_FIRMWARE_PREVIOUS_PUBLIC_KEY_PEM)
    {NIVALO_FIRMWARE_PREVIOUS_KEY_ID, NIVALO_FIRMWARE_PREVIOUS_PUBLIC_KEY_PEM},
#endif
};
#endif
unsigned long lastTelemetryAt = 0;
// A start that failed for a temporary reason (for example an allocation failure) is retried after
// this delay; it changes no durable state. A permanent failure (invalid configuration, or a device
// that must be claimed again) is not retried. The library prints the reason either way.
static const unsigned long DeviceStartRetryMs = 30000UL;
unsigned long deviceStartAttemptAt = 0;
bool deviceStartAttempted = false;
bool deviceStarted = false;
bool deviceStartAbandoned = false;
bool ledState = false;

// The LED that setLed drives: NIVALO_LED_PIN when the board's environment sets it, else LED_BUILTIN.
#if defined(NIVALO_LED_PIN)
#define NIVALO_SET_LED_PIN NIVALO_LED_PIN
#elif defined(LED_BUILTIN)
#define NIVALO_SET_LED_PIN LED_BUILTIN
#endif

// setLed {"state": true|false}
static bool validSetLedArguments(JsonObjectConst arguments)
{
    return arguments.size() == 1U && arguments["state"].is<bool>();
}

static NivaloFunctionOutcome setLed(JsonObjectConst arguments)
{
    ledState = arguments["state"].as<bool>();
#ifdef NIVALO_SET_LED_PIN
    digitalWrite(NIVALO_SET_LED_PIN, ledState ? HIGH : LOW);
#endif
    return NIVALO_FUNCTION_SUCCEEDED;
}

void setup()
{
#if NIVALO_BROWSER_FLASH_ARTIFACT
    nivaloRetainBrowserFlashDescriptor();
#endif
    // Serial and, with USB CDC on boot (the S3 staging target), UART0 too, each with a receive buffer for a
    // whole setup request: provisioning serves both (README, "Setup over USB").
    (void)nivaloBeginStockSerial();
#ifdef NIVALO_SET_LED_PIN
    pinMode(NIVALO_SET_LED_PIN, OUTPUT);
    // Start off, matching ledState: an RGB LED keeps its last colour through a warm reset.
    digitalWrite(NIVALO_SET_LED_PIN, LOW);
#endif
    NivaloFunctionMetadata setLedMetadata;
    setLedMetadata.displayName = "Set LED";
    setLedMetadata.description = "Turns the built-in LED on or off.";
    setLedMetadata.argumentExample = "{\"state\":true}";
    setLedMetadata.returnType = "void";
    setLedMetadata.dangerLevel = "operational";
    setLedMetadata.validateArguments = validSetLedArguments;
    const bool registered = device.function("setLed", setLed, setLedMetadata) && device.variable("ledState", &ledState);
    NivaloProvisioningConfig provision;
    provision.claimUrl = NIVALO_DEVICE_CLAIM_URL; provision.hardwareType = NIVALO_EFFECTIVE_HARDWARE_NAME;
    provision.firmwareVersion = NIVALO_IOT_FIRMWARE_VERSION;
    provision.setupButtonPin = NIVALO_SETUP_BUTTON_PIN;
#if NIVALO_BROWSER_FLASH_ARTIFACT
    // A normally erased evaluation board has flash/NVS encryption disabled.
    // This explicit build is test-only; production artifacts must replace it
    // with a reviewed encrypted-board enablement path.
    provision.allowPlaintextNvs = true;
#else
    // Plain NVS on the owner's unencrypted boards (platformio.ini; README "Credential storage").
    provision.allowPlaintextNvs = NIVALO_ALLOW_PLAINTEXT_NVS != 0;
#endif
#if NIVALO_ENABLE_LOCAL_DEVELOPER_FIXTURE
    static const NivaloRuntimeCredentials fixture = {NIVALO_DEV_WIFI_SSID, NIVALO_DEV_WIFI_PASSWORD, NIVALO_DEV_DEVICE_ID,
        NIVALO_DEV_MQTT_HOST, NIVALO_DEV_MQTT_CLIENT_ID, NIVALO_DEV_MQTT_USERNAME, NIVALO_DEV_MQTT_PASSWORD, "", NIVALO_DEV_MQTT_PORT, ""};
    provision.localDeveloperFixture = &fixture;
#endif
    provisioning.begin(provision);
    // After provisioning.begin(), which decides whether the console writes to UART0 as well and which
    // ports it serves (it may leave the USB port out).
    const char *serialProblem = nivaloStockSerialProblem();
    if (serialProblem != NULL) console.line(NIVALO_LOG_WARNING, "serial: %s", serialProblem);
    if (!registered) console.line(NIVALO_LOG_ERROR, "SDK function/variable registration failed");
}

void loop()
{
    provisioning.loop();
    // A permanent failure is tried once more only after provisioning has changed something.
    if (!provisioning.ready()) deviceStartAbandoned = false;
    if (provisioning.ready() && !deviceStarted && !deviceStartAbandoned &&
        (!deviceStartAttempted || millis() - deviceStartAttemptAt >= DeviceStartRetryMs)) {
        deviceStartAttempted = true;
        deviceStartAttemptAt = millis();
        const NivaloRuntimeCredentials &r = provisioning.credentials();
        NivaloDeviceConfig c;
        c.mqtt.deviceId = r.deviceId.c_str(); c.mqtt.clientId = r.mqttClientId.c_str(); c.mqtt.username = r.mqttUsername.c_str();
        c.mqtt.password = r.mqttPassword.c_str(); c.mqtt.host = r.mqttHost.c_str(); c.mqtt.port = r.mqttPort;
        c.mqtt.firmwareVersion = NIVALO_IOT_FIRMWARE_VERSION; c.mqtt.hardwareName = NIVALO_EFFECTIVE_HARDWARE_NAME;
        c.mqtt.transport = NIVALO_MQTT_TRANSPORT_TLS;
        c.mqtt.caCertificate = r.mqttCaCertificate.length() ? r.mqttCaCertificate.c_str() : NULL;
        c.mqtt.apiOrigin = NIVALO_API_ORIGIN;
#if defined(NIVALO_SDK_FIRMWARE_TRUST)
        c.mqtt.firmwareSigningKeys = nivaloBuildFirmwareTrust(&c.mqtt.firmwareSigningKeyCount);
#elif defined(NIVALO_FIRMWARE_CURRENT_KEY_ID) && defined(NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM)
        c.mqtt.firmwareSigningKeys = firmwareSigningKeys;
        c.mqtt.firmwareSigningKeyCount = sizeof(firmwareSigningKeys) / sizeof(firmwareSigningKeys[0]);
#endif
        // On failure begin() unsubscribes this task from the watchdog again, so the wait below
        // cannot reset the board.
        // The library prints the reason, and whether starting again can help.
        deviceStarted = device.begin(c);
        deviceStartAbandoned = !deviceStarted && device.startResult() == NIVALO_START_PERMANENT;
    }
    if (!deviceStarted) { delay(2); return; }
    device.loop();

    // Device health already travels in the free availability heartbeat; application readings
    // are billed per 16, so report them at the cadence the application needs.
    if (millis() - lastTelemetryAt > 300000UL)
    {
        lastTelemetryAt = millis();
        device.publishVariables();
    }
}

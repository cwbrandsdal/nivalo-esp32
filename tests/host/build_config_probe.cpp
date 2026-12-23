// Build profile probes (src/NivaloBuildConfig.h, NivaloBoard.h, NivaloFirmwareTrust.h). CMakeLists.txt
// compiles this file once per NIVALO_PROBE_<case>: each REJECT case must fail to compile with its
// own message, each ACCEPT case must compile and run. The macros a case defines stand in for a
// project header or project-wide build flags (the strings with control or non-UTF-8 bytes are
// easier to write here than on a command line).

// --- Rejected: environment, origin and trust ----------------------------------------------------
#if defined(NIVALO_PROBE_REJECT_BOTH_ENVIRONMENTS)
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#elif defined(NIVALO_PROBE_REJECT_ENVIRONMENT_ZERO)
#define NIVALO_ENVIRONMENT_PRODUCTION 0
#elif defined(NIVALO_PROBE_REJECT_ORIGIN_OF_OTHER_ENVIRONMENT)
#define NIVALO_API_ORIGIN "https://iot-api.nivalo.io"
#elif defined(NIVALO_PROBE_REJECT_CUSTOM_ORIGIN)
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#define NIVALO_API_ORIGIN "https://iot-api.nivalo.io/"
#elif defined(NIVALO_PROBE_REJECT_CLAIM_URL_OF_OTHER_ENVIRONMENT)
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#define NIVALO_DEVICE_CLAIM_URL "https://iot-api-staging.nivalo.io/v1/device-claims/exchange"
// A release build's keys are the SDK's (a developer build's may be its own: ACCEPT_DEVELOPER_OWN_KEYS).
#elif defined(NIVALO_PROBE_REJECT_LOCAL_KEY)
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#define NIVALO_FIRMWARE_PREVIOUS_KEY_ID "nivalo-prod-2026-11"
// The resolved values, set from outside.
#elif defined(NIVALO_PROBE_REJECT_RESOLVED_ORIGIN)
#define NIVALO_BUILD_API_ORIGIN "https://attacker.example"
#elif defined(NIVALO_PROBE_REJECT_RESOLVED_BOARD_PIN)
#define NIVALO_BOARD_SETUP_BUTTON_PIN 5

// --- Rejected: firmware identity ---------------------------------------------------------------
#elif defined(NIVALO_PROBE_REJECT_PRODUCT_UPPERCASE)
#define NIVALO_PRODUCT_ID "0B6F3C1E-8F0A-4D2B-9C3E-5A7D1F2E4B6C"
#define NIVALO_SECURITY_VERSION 1
#elif defined(NIVALO_PROBE_REJECT_PRODUCT_ZERO)
#define NIVALO_PRODUCT_ID "00000000-0000-0000-0000-000000000000"
#define NIVALO_SECURITY_VERSION 1
#elif defined(NIVALO_PROBE_REJECT_PRODUCT_NOT_UUID)
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6"
#define NIVALO_SECURITY_VERSION 1
#elif defined(NIVALO_PROBE_REJECT_PRODUCT_WITHOUT_VERSION)
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#elif defined(NIVALO_PROBE_REJECT_PRODUCT_VERSION_ZERO)
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION 0
#elif defined(NIVALO_PROBE_REJECT_VERSION_WITHOUT_PRODUCT)
#define NIVALO_SECURITY_VERSION 3
#elif defined(NIVALO_PROBE_REJECT_VERSION_TOO_LARGE)
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION 2147483648
#elif defined(NIVALO_PROBE_REJECT_VERSION_NEGATIVE)
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION -1
#elif defined(NIVALO_PROBE_REJECT_VERSION_FRACTION)
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION 1.5

// --- Rejected: firmware version, hardware name, storage ----------------------------------------
#elif defined(NIVALO_PROBE_REJECT_FIRMWARE_VERSION_EMPTY)
#define NIVALO_IOT_FIRMWARE_VERSION ""
#elif defined(NIVALO_PROBE_REJECT_FIRMWARE_VERSION_TOO_LONG)
// 65 bytes.
#define NIVALO_IOT_FIRMWARE_VERSION "1234567890123456789012345678901234567890123456789012345678901234" "5"
#elif defined(NIVALO_PROBE_REJECT_FIRMWARE_VERSION_LEADING_SPACE)
#define NIVALO_IOT_FIRMWARE_VERSION " 1.0.0"
#elif defined(NIVALO_PROBE_REJECT_FIRMWARE_VERSION_CONTROL)
#define NIVALO_IOT_FIRMWARE_VERSION "1.0.0\t"
#elif defined(NIVALO_PROBE_REJECT_FIRMWARE_VERSION_NOT_UTF8)
#define NIVALO_IOT_FIRMWARE_VERSION "1.0.0-\xC3"
#elif defined(NIVALO_PROBE_REJECT_HARDWARE_NAME_TRAILING_SPACE)
#define NIVALO_IOT_HARDWARE_NAME "my-board "
#elif defined(NIVALO_PROBE_REJECT_PLAINTEXT_NVS_TWO)
#define NIVALO_ALLOW_PLAINTEXT_NVS 2

// --- Rejected: board profile -------------------------------------------------------------------
#elif defined(NIVALO_PROBE_REJECT_TWO_BOARDS)
#define NIVALO_BOARD_S3_DEVKITC_1_N8 1
#define NIVALO_BOARD_C3_DEVKITM_1 1
#elif defined(NIVALO_PROBE_REJECT_BOARD_ZERO)
#define NIVALO_BOARD_C3_DEVKITM_1 0
#elif defined(NIVALO_PROBE_REJECT_BOARD_ON_OTHER_CHIP)
#define CONFIG_IDF_TARGET "esp32c3"
#define CONFIG_IDF_TARGET_ESP32C3 1
#define NIVALO_BOARD_FEATHER_ESP32 1
#elif defined(NIVALO_PROBE_REJECT_BOARD_ON_OTHER_BOARD)
// The Feather's chip on a NodeMCU-32S (board = nodemcu-32s defines ARDUINO_NodeMCU_32S).
#define CONFIG_IDF_TARGET "esp32"
#define CONFIG_IDF_TARGET_ESP32 1
#define ARDUINO_NodeMCU_32S 1
#define NIVALO_BOARD_FEATHER_ESP32 1

// --- Rejected: board preset (its kit's wiring, NivaloBoard.h) ----------------------------------
// Each kit's preset on another chip, whose pins would be other GPIOs there.
#elif defined(NIVALO_PROBE_REJECT_PRESET_FEATHER_ON_OTHER_CHIP)
#define CONFIG_IDF_TARGET "esp32s3"
#define CONFIG_IDF_TARGET_ESP32S3 1
#define NIVALO_PORTABLE_TARGET 1
#define NIVALO_PRESET_FEATHERESP32 1
#elif defined(NIVALO_PROBE_REJECT_PRESET_S3_ON_OTHER_CHIP)
#define CONFIG_IDF_TARGET "esp32c3"
#define CONFIG_IDF_TARGET_ESP32C3 1
#define NIVALO_PORTABLE_TARGET 1
#define NIVALO_PRESET_ESP32_S3_DEVKITC_1 1
#elif defined(NIVALO_PROBE_REJECT_PRESET_C3_ON_OTHER_CHIP)
#define CONFIG_IDF_TARGET "esp32"
#define CONFIG_IDF_TARGET_ESP32 1
#define NIVALO_PORTABLE_TARGET 1
#define NIVALO_PRESET_ESP32_C3_DEVKITM_1 1
#elif defined(NIVALO_PROBE_REJECT_PRESET_C6_ON_OTHER_CHIP)
#define CONFIG_IDF_TARGET "esp32c3"
#define CONFIG_IDF_TARGET_ESP32C3 1
#define NIVALO_PORTABLE_TARGET 1
#define NIVALO_PRESET_ESP32_C6_DEVKITC_1 1
#elif defined(NIVALO_PROBE_REJECT_TWO_PRESETS)
#define NIVALO_PRESET_FEATHERESP32 1
#define NIVALO_PRESET_ESP32_C3_DEVKITM_1 1
// A kit's build with another kit's preset (a host build: no chip to refuse it first).
#elif defined(NIVALO_PROBE_REJECT_PRESET_OF_OTHER_KIT)
#define NIVALO_BOARD_FEATHER_ESP32 1
#define NIVALO_PRESET_ESP32_C3_DEVKITM_1 1

// --- Rejected: the identity's own source file (NIVALO_IDENTITY_SOURCE=1, NivaloBuildIdentity.h) ----
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_SOURCE_TWO)
#define NIVALO_IDENTITY_SOURCE 2
// An identity flag left in a project that takes it from src/nivalo_build_identity.cpp: every other
// translation unit would see it.
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_SOURCE_WITH_PRODUCT_FLAG)
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION 1
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_SOURCE_WITH_VERSION_FLAG)
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_IOT_FIRMWARE_VERSION "1.0.0"
// The generated file in a build that takes the identity from its flags: two descriptors.
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_WITHOUT_SOURCE)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION 1
// The generated file's values are checked as the flags are.
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_PRODUCT_UPPERCASE)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_PRODUCT_ID "0B6F3C1E-8F0A-4D2B-9C3E-5A7D1F2E4B6C"
#define NIVALO_SECURITY_VERSION 1
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_PRODUCT_WITHOUT_VERSION)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_FIRMWARE_VERSION_EMPTY)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_IOT_FIRMWARE_VERSION ""
// #95: a file rendered for another environment than the build's flag, or for none.
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_PRODUCTION_IN_STAGING)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION 1
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION 1
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_STAGING_IN_PRODUCTION)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#define NIVALO_IDENTITY_ENVIRONMENT_STAGING 1
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_UNNAMED_IN_PRODUCTION)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_ENVIRONMENT_TWO)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_IDENTITY_ENVIRONMENT_STAGING 2
// A value that is 1 only when compared unparenthesised.
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_ENVIRONMENT_EXPRESSION)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_IDENTITY_ENVIRONMENT_STAGING 0 && 1
// #96 review: a project-wide marker standing in for an identity file that names none (an older
// production one in a staging project): every other translation unit refuses it.
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_ENVIRONMENT_PROJECT_WIDE)
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_IDENTITY_ENVIRONMENT_STAGING 1
// ...and the identity marker set project-wide, which would let every unit pass for the identity's.
#elif defined(NIVALO_PROBE_REJECT_IDENTITY_FILE_MARKER_PROJECT_WIDE)
#define NIVALO_PROBE_IDENTITY_FILE 1
#define NIVALO_IDENTITY_SOURCE 1
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_IDENTITY_TRANSLATION_UNIT 1
#define NIVALO_IDENTITY_ENVIRONMENT_STAGING 1

// --- Accepted ----------------------------------------------------------------------------------
#elif defined(NIVALO_PROBE_ACCEPT_DEFAULTS)
// A generic board, unbound staging without an environment flag (a developer build), strict storage.
#define EXPECT_PRODUCTION 0
#define EXPECT_RELEASE_PROFILE 0
#define EXPECT_HARDWARE_NAME "esp32"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN (-1)
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 0
#elif defined(NIVALO_PROBE_ACCEPT_GENERIC_AFTER_PIXEL_DEFAULTS)
// NivaloStatusPixel.h was included first and applied its defaults (GPIO27): the profile still
// leaves the pixel off.
#define NIVALO_STATUS_NEOPIXEL_ENABLED_DEFAULTED 1
#define NIVALO_STATUS_NEOPIXEL_ENABLED 1
#define NIVALO_STATUS_NEOPIXEL_PIN_DEFAULTED 1
#define NIVALO_STATUS_NEOPIXEL_PIN 27
#define NIVALO_ENVIRONMENT_STAGING 1
#define EXPECT_PRODUCTION 0
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "esp32"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN (-1)
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 0
#elif defined(NIVALO_PROBE_ACCEPT_STAGING_FEATHER_USB_ONLY)
#define CONFIG_IDF_TARGET "esp32"
#define CONFIG_IDF_TARGET_ESP32 1
#define ARDUINO_FEATHER_ESP32 1
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_API_ORIGIN "https://iot-api-staging.nivalo.io"
#define NIVALO_ALLOW_PLAINTEXT_NVS 1
#define NIVALO_BOARD_FEATHER_ESP32 1
#define NIVALO_STATUS_NEOPIXEL_ENABLED 0
#define EXPECT_PRODUCTION 0
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "featheresp32"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 1
#define EXPECT_SETUP_BUTTON_PIN (-1)
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 1
#elif defined(NIVALO_PROBE_ACCEPT_PRODUCTION_S3_BOUND)
// A board profile that names its status pixel.
#define CONFIG_IDF_TARGET "esp32s3"
#define CONFIG_IDF_TARGET_ESP32S3 1
#define ARDUINO_ESP32S3_DEV 1
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#define NIVALO_DEVICE_CLAIM_URL "https://iot-api.nivalo.io/v1/device-claims/exchange"
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION 2147483647
#define NIVALO_IOT_FIRMWARE_VERSION "1.2.0 \xC3\xA9t\xC3\xA9"
#define NIVALO_ALLOW_PLAINTEXT_NVS 1
#define NIVALO_BOARD_S3_DEVKITC_1_N8 1
#define NIVALO_STATUS_NEOPIXEL_ENABLED 1
#define NIVALO_STATUS_NEOPIXEL_PIN 48
#define EXPECT_PRODUCTION 1
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "esp32-s3-devkitc-1"
#define EXPECT_FIRMWARE_VERSION "1.2.0 \xC3\xA9t\xC3\xA9"
#define EXPECT_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define EXPECT_SECURITY_VERSION 2147483647
#define EXPECT_PLAINTEXT_NVS 1
#define EXPECT_SETUP_BUTTON_PIN 0
#define EXPECT_STATUS_PIXEL 1
#define EXPECT_BOARD_FLAG 2
#elif defined(NIVALO_PROBE_ACCEPT_DEVELOPER_OWN_KEYS)
// A developer build without an environment keeps its own keys and any HTTPS claim service.
#define NIVALO_FIRMWARE_CURRENT_KEY_ID "local-dev"
#define NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM "-----BEGIN PUBLIC KEY-----\nAA==\n-----END PUBLIC KEY-----\n"
#define EXPECT_PRODUCTION 0
#define EXPECT_RELEASE_PROFILE 0
#define EXPECT_HARDWARE_NAME "esp32"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN (-1)
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 0
#elif defined(NIVALO_PROBE_ACCEPT_STAGING_C3_BOUND)
#define CONFIG_IDF_TARGET "esp32c3"
#define CONFIG_IDF_TARGET_ESP32C3 1
#define ARDUINO_ESP32C3_DEV 1
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define NIVALO_SECURITY_VERSION 1
#define NIVALO_IOT_HARDWARE_NAME "kitchen-c3"
#define NIVALO_BOARD_C3_DEVKITM_1 1
#define EXPECT_PRODUCTION 0
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "kitchen-c3"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c"
#define EXPECT_SECURITY_VERSION 1
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN 9
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 3
// A chip-target recipe's build with a kit's preset (README, "Board presets"): the sketch sees the
// kit's profile flag, and the build is still the chip target's, without the kit's setup button.
#elif defined(NIVALO_PROBE_ACCEPT_PORTABLE_PRESET_FEATHER)
#define CONFIG_IDF_TARGET "esp32"
#define CONFIG_IDF_TARGET_ESP32 1
#define ARDUINO_ESP32_DEV 1
#define NIVALO_PORTABLE_TARGET 1
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#define NIVALO_PRESET_FEATHERESP32 1
#define EXPECT_PRODUCTION 1
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "esp32"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN (-1)
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 1
#elif defined(NIVALO_PROBE_ACCEPT_PORTABLE_PRESET_S3)
// The S3 recipe's PlatformIO board is the kit's own (esp32-s3-devkitc-1), board macro included.
#define CONFIG_IDF_TARGET "esp32s3"
#define CONFIG_IDF_TARGET_ESP32S3 1
#define ARDUINO_ESP32S3_DEV 1
#define NIVALO_PORTABLE_TARGET 1
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_PRESET_ESP32_S3_DEVKITC_1 1
#define EXPECT_PRODUCTION 0
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "esp32s3"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN (-1)
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 2
#elif defined(NIVALO_PROBE_ACCEPT_PORTABLE_PRESET_C3)
#define CONFIG_IDF_TARGET "esp32c3"
#define CONFIG_IDF_TARGET_ESP32C3 1
#define ARDUINO_ESP32C3_DEV 1
#define NIVALO_PORTABLE_TARGET 1
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#define NIVALO_PRESET_ESP32_C3_DEVKITM_1 1
#define EXPECT_PRODUCTION 1
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "esp32c3"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN (-1)
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 3
// The C6 kit has no profile: its preset defines no profile flag.
#elif defined(NIVALO_PROBE_ACCEPT_PORTABLE_PRESET_C6)
#define CONFIG_IDF_TARGET "esp32c6"
#define CONFIG_IDF_TARGET_ESP32C6 1
#define NIVALO_PORTABLE_TARGET 1
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#define NIVALO_PRESET_ESP32_C6_DEVKITC_1 1
#define EXPECT_PRODUCTION 1
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "esp32c6"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN (-1)
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 0
// The same recipe without a preset defines no profile flag.
#elif defined(NIVALO_PROBE_ACCEPT_PORTABLE_BARE)
#define CONFIG_IDF_TARGET "esp32"
#define CONFIG_IDF_TARGET_ESP32 1
#define ARDUINO_ESP32_DEV 1
#define NIVALO_PORTABLE_TARGET 1
#define NIVALO_ENVIRONMENT_PRODUCTION 1
#define EXPECT_PRODUCTION 1
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "esp32"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN (-1)
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 0
// A kit's own build with its own preset keeps its profile.
#elif defined(NIVALO_PROBE_ACCEPT_KIT_WITH_OWN_PRESET)
#define CONFIG_IDF_TARGET "esp32c3"
#define CONFIG_IDF_TARGET_ESP32C3 1
#define ARDUINO_ESP32C3_DEV 1
#define NIVALO_ENVIRONMENT_STAGING 1
#define NIVALO_BOARD_C3_DEVKITM_1 1
#define NIVALO_PRESET_ESP32_C3_DEVKITM_1 1
#define EXPECT_PRODUCTION 0
#define EXPECT_RELEASE_PROFILE 1
#define EXPECT_HARDWARE_NAME "esp32-c3-devkitm-1"
#define EXPECT_FIRMWARE_VERSION "0.0.0-dev"
#define EXPECT_PRODUCT_ID ""
#define EXPECT_SECURITY_VERSION 0
#define EXPECT_PLAINTEXT_NVS 0
#define EXPECT_SETUP_BUTTON_PIN 9
#define EXPECT_STATUS_PIXEL 0
#define EXPECT_BOARD_FLAG 3
#else
#error "Select a probe: NIVALO_PROBE_REJECT_* or NIVALO_PROBE_ACCEPT_*"
#endif

#if defined(NIVALO_PROBE_IDENTITY_FILE)
// As src/nivalo_build_identity.cpp includes it.
#include "NivaloBuildIdentity.h"
#else
#include "NivaloBuildConfig.h"
#endif

#if defined(EXPECT_PRODUCTION)
// The SDK's trust, compiled with this probe's flags.
#include "NivaloFirmwareTrust.cpp"

#include <cstdio>
#include <cstring>
#include <string>

int main()
{
    int failures = 0;
    const auto expect = [&failures](bool condition, const char *what) {
        if (!condition)
        {
            std::printf("FAIL %s\n", what);
            failures++;
        }
    };
#if EXPECT_PRODUCTION
    expect(std::strcmp(NIVALO_BUILD_ENVIRONMENT, "production") == 0, "environment");
    expect(std::strcmp(NIVALO_BUILD_API_ORIGIN, "https://iot-api.nivalo.io") == 0, "API origin");
    expect(std::strcmp(NIVALO_BUILD_CLAIM_URL, "https://iot-api.nivalo.io/v1/device-claims/exchange") == 0, "claim URL");
    const char *otherClaimUrl = "https://iot-api-staging.nivalo.io/v1/device-claims/exchange";
    const char *upperClaimUrl = "HTTPS://IoT-API.Nivalo.IO/v1/device-claims/exchange";
#else
    expect(std::strcmp(NIVALO_BUILD_ENVIRONMENT, "staging") == 0, "environment");
    expect(std::strcmp(NIVALO_BUILD_API_ORIGIN, "https://iot-api-staging.nivalo.io") == 0, "API origin");
    expect(std::strcmp(NIVALO_BUILD_CLAIM_URL, "https://iot-api-staging.nivalo.io/v1/device-claims/exchange") == 0,
           "claim URL");
    const char *otherClaimUrl = "https://iot-api.nivalo.io/v1/device-claims/exchange";
    const char *upperClaimUrl = "Https://IOT-API-STAGING.nivalo.io/v1/device-claims/exchange";
#endif
    expect(nivaloBuildIsProduction() == (EXPECT_PRODUCTION != 0), "environment of the trust");
    expect(nivaloBuildIsReleaseProfile() == (EXPECT_RELEASE_PROFILE != 0), "release profile");

    // The environment's keys, and what a release profile's NivaloDevice accepts: exactly those,
    // answered with the SDK's own entries even for a copy of the same bytes.
    size_t count = 0U, otherCount = 0U;
    const NivaloFirmwareSigningKey *keys = nivaloBuildFirmwareTrust(&count);
    const NivaloFirmwareSigningKey *other = nivaloFirmwareTrust(EXPECT_PRODUCTION == 0, &otherCount);
    expect(keys == nivaloFirmwareTrust(EXPECT_PRODUCTION != 0, NULL) && count == 1U && otherCount == 1U,
           "the environment's keys, one outside a rotation");
    const std::string keyId = keys[0].keyId, pem = keys[0].publicKeyPem;
    expect(nivaloBuildFirmwareAnchor(keyId.c_str(), pem.c_str()) == &keys[0], "own key not answered with the SDK's entry");
    expect(nivaloBuildFirmwareAnchor(other[0].keyId, other[0].publicKeyPem) == NULL, "the other environment's key accepted");
    expect(nivaloBuildFirmwareAnchor(keys[0].keyId, other[0].publicKeyPem) == NULL, "own key ID with another key accepted");
    expect(nivaloBuildFirmwareAnchor("test-key", keys[0].publicKeyPem) == NULL, "a test- key ID accepted");
    expect(nivaloBuildFirmwareAnchor(NULL, keys[0].publicKeyPem) == NULL && nivaloBuildFirmwareAnchor(keys[0].keyId, NULL) == NULL,
           "a missing key accepted");

    // Claims go to this environment's service only, in a release profile; scheme and host in any case.
    expect(NivaloBuild::claimUrlAllowed(NIVALO_BUILD_CLAIM_URL) && NivaloBuild::claimUrlAllowed(upperClaimUrl),
           "own claim service refused");
    expect(NivaloBuild::claimUrlAllowed(otherClaimUrl) == (EXPECT_RELEASE_PROFILE == 0),
           "another environment's claim service: release refuses, developer allows");
    expect(NivaloBuild::claimUrlAllowed("https://claims.example.test:8443/x") == (EXPECT_RELEASE_PROFILE == 0),
           "a custom claim service: release refuses, developer allows");
    expect(!NivaloBuild::claimUrlAllowed("http://iot-api.nivalo.io/v1/device-claims/exchange") &&
               !NivaloBuild::claimUrlAllowed("https://user@iot-api.nivalo.io/v1/device-claims/exchange") &&
               !NivaloBuild::claimUrlAllowed(NULL),
           "a claim URL that is not plain HTTPS allowed");

    expect(std::strcmp(NIVALO_BUILD_HARDWARE_NAME, EXPECT_HARDWARE_NAME) == 0, "hardware name");
    expect(std::strcmp(NIVALO_BUILD_FIRMWARE_VERSION, EXPECT_FIRMWARE_VERSION) == 0, "firmware version");
    expect(std::strcmp(NIVALO_BUILD_PRODUCT_ID, EXPECT_PRODUCT_ID) == 0, "product ID");
    expect((long long)(NIVALO_BUILD_SECURITY_VERSION) == (long long)(EXPECT_SECURITY_VERSION), "security version");
    expect(NIVALO_BUILD_ALLOW_PLAINTEXT_NVS == EXPECT_PLAINTEXT_NVS, "plain-NVS policy");
    expect(NIVALO_BOARD_SETUP_BUTTON_PIN == EXPECT_SETUP_BUTTON_PIN && NIVALO_BOARD_SETUP_BUTTON_ACTIVE_LOW == 1,
           "setup button");
    expect(NIVALO_BUILD_STATUS_PIXEL == EXPECT_STATUS_PIXEL, "status pixel");

    // The profile flag a sketch sees after the SDK's headers: its kit build's own, or its preset's
    // alias (1 Feather, 2 S3 kit, 3 C3 kit), never two, and none on a bare chip target.
#if defined(NIVALO_BOARD_FEATHER_ESP32) + defined(NIVALO_BOARD_S3_DEVKITC_1_N8) + defined(NIVALO_BOARD_C3_DEVKITM_1) > 1
    const int boardFlag = -1;
#elif defined(NIVALO_BOARD_FEATHER_ESP32)
    const int boardFlag = 1;
#elif defined(NIVALO_BOARD_S3_DEVKITC_1_N8)
    const int boardFlag = 2;
#elif defined(NIVALO_BOARD_C3_DEVKITM_1)
    const int boardFlag = 3;
#else
    const int boardFlag = 0;
#endif
    expect(boardFlag == EXPECT_BOARD_FLAG, "the board profile flag the sketch sees");
    return failures == 0 ? 0 : 1;
}
#endif
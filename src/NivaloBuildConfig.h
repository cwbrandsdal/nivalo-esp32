#ifndef NIVALO_BUILD_CONFIG_H
#define NIVALO_BUILD_CONFIG_H

// The build profile: what a firmware image takes from its build rather than from its sketch
// (README, "Build profile"). Project-wide build flags (platformio.ini build_flags) select it, so the
// SDK's own translation units (NivaloImageIdentity.cpp, NivaloBuildProfile.cpp) see exactly the
// values the template rendered; a #define in a sketch file changes nothing here.
//
//   NIVALO_ENVIRONMENT_STAGING=1 or NIVALO_ENVIRONMENT_PRODUCTION=1    default: staging
//   NIVALO_PRODUCT_ID="<firmware product ID>" with NIVALO_SECURITY_VERSION=<1..2147483647>
//                                     both for an OTA-capable image; neither for a USB-only one
//   NIVALO_IOT_FIRMWARE_VERSION="<1-64 bytes of text>"                default: "0.0.0-dev"
//   NIVALO_IOT_HARDWARE_NAME="<1-64 bytes of text>"                   default: the board profile's
//   NIVALO_ALLOW_PLAINTEXT_NVS=0 or 1                                 default: 0
//   NIVALO_BOARD_<profile>=1                                          NivaloBoard.h
//
// The environment fixes the API origin, the claim URL and the firmware trust (NivaloFirmwareTrust.h).
// A NIVALO_API_ORIGIN or NIVALO_DEVICE_CLAIM_URL flag must name the same, and firmware keys defined
// anywhere but the SDK are refused, as is any NIVALO_BUILD_* value set from outside. An invalid or
// conflicting value fails the build here, never later on a device. A build that names its
// environment is a release profile: NivaloDevice then refuses any firmware key that is not one of
// that environment's. A developer build without an environment flag may still pass its own origin,
// claim URL and keys in NivaloMqttConfig and NivaloProvisioningConfig.
//
// Arduino-free: the host tests compile it.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Everything this header resolves is the SDK's: a project or build flag that sets one of these
// values instead of the flags above fails the build.
#if defined(NIVALO_BUILD_ENVIRONMENT) || defined(NIVALO_BUILD_RELEASE_PROFILE) || defined(NIVALO_BUILD_API_ORIGIN) ||     \
    defined(NIVALO_BUILD_STAGING_API_ORIGIN) || defined(NIVALO_BUILD_PRODUCTION_API_ORIGIN) ||                             \
    defined(NIVALO_BUILD_CLAIM_URL) || defined(NIVALO_BUILD_CURRENT_KEY_ID) || defined(NIVALO_BUILD_CURRENT_PUBLIC_KEY_PEM) || \
    defined(NIVALO_BUILD_PREVIOUS_KEY_ID) || defined(NIVALO_BUILD_PREVIOUS_PUBLIC_KEY_PEM) ||                              \
    defined(NIVALO_BUILD_PRODUCT_ID) || defined(NIVALO_BUILD_SECURITY_VERSION) ||                                          \
    defined(NIVALO_BUILD_FIRMWARE_VERSION) || defined(NIVALO_BUILD_HARDWARE_NAME) ||                                       \
    defined(NIVALO_BUILD_ALLOW_PLAINTEXT_NVS) || defined(NIVALO_BUILD_STATUS_PIXEL) || defined(NIVALO_BUILD_LENGTH)
#error "NIVALO_BUILD_* values come from the build profile: remove them from the project and its build flags, and set the NIVALO_* flags of NivaloBuildConfig.h instead"
#endif

#include "NivaloBoard.h"
#include "NivaloFirmwareTrust.h"

// Compile-time checks, written for C++11 (Arduino-ESP32 2.0.17 builds with -std=gnu++11). The
// text and UUID rules are the runtime ones of NivaloWire (nivaloIsText, nivaloIsUuid).
namespace NivaloBuild
{
constexpr bool sameText(const char *a, const char *b)
{
    return *a == *b && (*a == '\0' || sameText(a + 1, b + 1));
}

constexpr bool startsWith(const char *text, const char *prefix)
{
    return *prefix == '\0' || (*text == *prefix && startsWith(text + 1, prefix + 1));
}

constexpr bool endsWith(const char *text, size_t length, const char *suffix, size_t suffixLength)
{
    return length >= suffixLength && sameText(text + length - suffixLength, suffix);
}

constexpr unsigned byteAt(const char *text, size_t index)
{
    return static_cast<unsigned char>(text[index]);
}

constexpr bool byteIn(const char *text, size_t index, unsigned low, unsigned high)
{
    return byteAt(text, index) >= low && byteAt(text, index) <= high;
}

// Length of the well-formed UTF-8 sequence (RFC 3629) at index, or 0.
constexpr size_t utf8SequenceAt(const char *text, size_t index, size_t length)
{
    return byteAt(text, index) < 0x80U ? 1U
           : byteIn(text, index, 0xC2U, 0xDFU)
               ? (length - index > 1U && byteIn(text, index + 1U, 0x80U, 0xBFU) ? 2U : 0U)
           : byteIn(text, index, 0xE0U, 0xEFU)
               ? (length - index > 2U &&
                          byteIn(text, index + 1U, byteAt(text, index) == 0xE0U ? 0xA0U : 0x80U,
                                 byteAt(text, index) == 0xEDU ? 0x9FU : 0xBFU) &&
                          byteIn(text, index + 2U, 0x80U, 0xBFU)
                      ? 3U
                      : 0U)
           : byteIn(text, index, 0xF0U, 0xF4U)
               ? (length - index > 3U &&
                          byteIn(text, index + 1U, byteAt(text, index) == 0xF0U ? 0x90U : 0x80U,
                                 byteAt(text, index) == 0xF4U ? 0x8FU : 0xBFU) &&
                          byteIn(text, index + 2U, 0x80U, 0xBFU) && byteIn(text, index + 3U, 0x80U, 0xBFU)
                      ? 4U
                      : 0U)
               : 0U;
}

// Well-formed UTF-8 from index on, without C0 controls (U+0000 included) or DEL. Every multi-byte
// sequence encodes U+0080 or above.
constexpr bool textFrom(const char *text, size_t index, size_t length)
{
    return index == length ||
           (utf8SequenceAt(text, index, length) == 1U
                ? byteAt(text, index) >= 0x20U && byteAt(text, index) != 0x7FU && textFrom(text, index + 1U, length)
                : utf8SequenceAt(text, index, length) != 0U &&
                      textFrom(text, index + utf8SequenceAt(text, index, length), length));
}

// Protocol text (common#/$defs/text): 1 to maxBytes bytes of UTF-8, no control characters, no
// leading or trailing space.
constexpr bool isText(const char *text, size_t length, size_t maxBytes)
{
    return length >= 1U && length <= maxBytes && text[0] != ' ' && text[length - 1U] != ' ' &&
           textFrom(text, 0U, length);
}

constexpr bool uuidCharacter(const char *text, size_t index)
{
    return index == 8U || index == 13U || index == 18U || index == 23U
               ? text[index] == '-'
               : (text[index] >= '0' && text[index] <= '9') || (text[index] >= 'a' && text[index] <= 'f');
}

constexpr bool uuidFrom(const char *text, size_t index)
{
    return index == 36U || (uuidCharacter(text, index) && uuidFrom(text, index + 1U));
}

constexpr bool nonZeroFrom(const char *text, size_t index)
{
    return index < 36U && ((text[index] != '0' && text[index] != '-') || nonZeroFrom(text, index + 1U));
}

// Canonical lowercase hyphenated UUID, never all zeros (common#/$defs/uuid).
constexpr bool isUuid(const char *text, size_t length)
{
    return length == 36U && uuidFrom(text, 0U) && nonZeroFrom(text, 0U);
}

constexpr bool releaseKeyId(const char *keyId, size_t length)
{
    return isText(keyId, length, 64U) && !startsWith(keyId, "test-");
}

constexpr bool publicKeyPem(const char *pem, size_t length)
{
    return startsWith(pem, "-----BEGIN PUBLIC KEY-----\n") &&
           endsWith(pem, length, "-----END PUBLIC KEY-----\n", sizeof("-----END PUBLIC KEY-----\n") - 1U);
}
} // namespace NivaloBuild

// A string-literal macro's length without its terminator.
#define NIVALO_BUILD_LENGTH(literal) (sizeof(literal) - 1U)

// --- Environment ---------------------------------------------------------------------------------

#if defined(NIVALO_ENVIRONMENT_STAGING) && defined(NIVALO_ENVIRONMENT_PRODUCTION)
#error "Select one environment: NIVALO_ENVIRONMENT_STAGING=1 or NIVALO_ENVIRONMENT_PRODUCTION=1, not both"
#endif
#if defined(NIVALO_ENVIRONMENT_STAGING) && NIVALO_ENVIRONMENT_STAGING != 1
#error "NIVALO_ENVIRONMENT_STAGING selects staging: set it to 1 or remove it"
#endif
#if defined(NIVALO_ENVIRONMENT_PRODUCTION) && NIVALO_ENVIRONMENT_PRODUCTION != 1
#error "NIVALO_ENVIRONMENT_PRODUCTION selects production: set it to 1 or remove it"
#endif

#define NIVALO_BUILD_STAGING_API_ORIGIN "https://iot-api-staging.nivalo.io"
#define NIVALO_BUILD_PRODUCTION_API_ORIGIN "https://iot-api.nivalo.io"

// A release profile names its environment. It trusts only that environment's firmware keys, also
// when a sketch passes keys to NivaloDevice itself (NivaloMqttConfig::firmwareSigningKeys). A build
// without an environment flag stays the developer's: its NivaloDevice keys are its own.
#if defined(NIVALO_ENVIRONMENT_STAGING) || defined(NIVALO_ENVIRONMENT_PRODUCTION)
#define NIVALO_BUILD_RELEASE_PROFILE 1
#else
#define NIVALO_BUILD_RELEASE_PROFILE 0
#endif

#if defined(NIVALO_ENVIRONMENT_PRODUCTION)
#define NIVALO_BUILD_ENVIRONMENT "production"
#define NIVALO_BUILD_API_ORIGIN NIVALO_BUILD_PRODUCTION_API_ORIGIN
#define NIVALO_BUILD_CURRENT_KEY_ID NIVALO_TRUST_PRODUCTION_CURRENT_KEY_ID
#define NIVALO_BUILD_CURRENT_PUBLIC_KEY_PEM NIVALO_TRUST_PRODUCTION_CURRENT_PUBLIC_KEY_PEM
#if defined(NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID)
#define NIVALO_BUILD_PREVIOUS_KEY_ID NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID
#define NIVALO_BUILD_PREVIOUS_PUBLIC_KEY_PEM NIVALO_TRUST_PRODUCTION_PREVIOUS_PUBLIC_KEY_PEM
#endif
#else
#define NIVALO_BUILD_ENVIRONMENT "staging"
#define NIVALO_BUILD_API_ORIGIN NIVALO_BUILD_STAGING_API_ORIGIN
#define NIVALO_BUILD_CURRENT_KEY_ID NIVALO_TRUST_STAGING_CURRENT_KEY_ID
#define NIVALO_BUILD_CURRENT_PUBLIC_KEY_PEM NIVALO_TRUST_STAGING_CURRENT_PUBLIC_KEY_PEM
#if defined(NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID)
#define NIVALO_BUILD_PREVIOUS_KEY_ID NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID
#define NIVALO_BUILD_PREVIOUS_PUBLIC_KEY_PEM NIVALO_TRUST_STAGING_PREVIOUS_PUBLIC_KEY_PEM
#endif
#endif
#define NIVALO_BUILD_CLAIM_URL NIVALO_BUILD_API_ORIGIN "/v1/device-claims/exchange"

#if defined(NIVALO_API_ORIGIN)
static_assert(NivaloBuild::sameText(NIVALO_API_ORIGIN, NIVALO_BUILD_API_ORIGIN),
              "NIVALO_API_ORIGIN is not this build's environment: staging is " NIVALO_BUILD_STAGING_API_ORIGIN
              " and production (NIVALO_ENVIRONMENT_PRODUCTION=1) is " NIVALO_BUILD_PRODUCTION_API_ORIGIN
              ". Select the matching environment or remove NIVALO_API_ORIGIN.");
#endif
#if defined(NIVALO_DEVICE_CLAIM_URL)
static_assert(NivaloBuild::sameText(NIVALO_DEVICE_CLAIM_URL, NIVALO_BUILD_CLAIM_URL),
              "NIVALO_DEVICE_CLAIM_URL is not this build's environment: the claim URL is the environment's "
              "origin followed by /v1/device-claims/exchange. Remove NIVALO_DEVICE_CLAIM_URL.");
#endif

// --- Firmware trust ------------------------------------------------------------------------------

#if defined(NIVALO_FIRMWARE_CURRENT_KEY_ID) || defined(NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM) || \
    defined(NIVALO_FIRMWARE_PREVIOUS_KEY_ID) || defined(NIVALO_FIRMWARE_PREVIOUS_PUBLIC_KEY_PEM)
#error "Firmware signing keys come from the SDK (NivaloFirmwareTrust.h), selected by the environment: remove the NIVALO_FIRMWARE_* key definitions"
#endif
#if !defined(NIVALO_TRUST_PRODUCTION_CURRENT_KEY_ID) || !defined(NIVALO_TRUST_PRODUCTION_CURRENT_PUBLIC_KEY_PEM) || \
    !defined(NIVALO_TRUST_STAGING_CURRENT_KEY_ID) || !defined(NIVALO_TRUST_STAGING_CURRENT_PUBLIC_KEY_PEM)
#error "NivaloFirmwareTrust.h: every environment needs its current key ID and public key"
#endif
#if defined(NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID) != defined(NIVALO_TRUST_PRODUCTION_PREVIOUS_PUBLIC_KEY_PEM) || \
    defined(NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID) != defined(NIVALO_TRUST_STAGING_PREVIOUS_PUBLIC_KEY_PEM)
#error "NivaloFirmwareTrust.h: a previous key needs both its key ID and its public key"
#endif

// Every bundled key, in every environment, whichever one this build selects.
static_assert(NivaloBuild::releaseKeyId(NIVALO_TRUST_PRODUCTION_CURRENT_KEY_ID,
                                        NIVALO_BUILD_LENGTH(NIVALO_TRUST_PRODUCTION_CURRENT_KEY_ID)) &&
                  NivaloBuild::releaseKeyId(NIVALO_TRUST_STAGING_CURRENT_KEY_ID,
                                            NIVALO_BUILD_LENGTH(NIVALO_TRUST_STAGING_CURRENT_KEY_ID)),
              "NivaloFirmwareTrust.h: release key IDs are 1-64 bytes of text and never start with test-");
static_assert(NivaloBuild::publicKeyPem(NIVALO_TRUST_PRODUCTION_CURRENT_PUBLIC_KEY_PEM,
                                        NIVALO_BUILD_LENGTH(NIVALO_TRUST_PRODUCTION_CURRENT_PUBLIC_KEY_PEM)) &&
                  NivaloBuild::publicKeyPem(NIVALO_TRUST_STAGING_CURRENT_PUBLIC_KEY_PEM,
                                            NIVALO_BUILD_LENGTH(NIVALO_TRUST_STAGING_CURRENT_PUBLIC_KEY_PEM)),
              "NivaloFirmwareTrust.h: a public key is one PEM PUBLIC KEY block ending in a newline");
#if defined(NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID)
static_assert(NivaloBuild::releaseKeyId(NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID,
                                        NIVALO_BUILD_LENGTH(NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID)) &&
                  NivaloBuild::publicKeyPem(NIVALO_TRUST_PRODUCTION_PREVIOUS_PUBLIC_KEY_PEM,
                                            NIVALO_BUILD_LENGTH(NIVALO_TRUST_PRODUCTION_PREVIOUS_PUBLIC_KEY_PEM)),
              "NivaloFirmwareTrust.h: the production previous key needs a release key ID and a PEM public key");
static_assert(!NivaloBuild::sameText(NIVALO_TRUST_PRODUCTION_PREVIOUS_KEY_ID, NIVALO_TRUST_PRODUCTION_CURRENT_KEY_ID),
              "NivaloFirmwareTrust.h: the production current and previous keys need different key IDs");
#endif
#if defined(NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID)
static_assert(NivaloBuild::releaseKeyId(NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID,
                                        NIVALO_BUILD_LENGTH(NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID)) &&
                  NivaloBuild::publicKeyPem(NIVALO_TRUST_STAGING_PREVIOUS_PUBLIC_KEY_PEM,
                                            NIVALO_BUILD_LENGTH(NIVALO_TRUST_STAGING_PREVIOUS_PUBLIC_KEY_PEM)),
              "NivaloFirmwareTrust.h: the staging previous key needs a release key ID and a PEM public key");
static_assert(!NivaloBuild::sameText(NIVALO_TRUST_STAGING_PREVIOUS_KEY_ID, NIVALO_TRUST_STAGING_CURRENT_KEY_ID),
              "NivaloFirmwareTrust.h: the staging current and previous keys need different key IDs");
#endif

// The selected environment's keys: NIVALO_BUILD_CURRENT_* and, during a rotation,
// NIVALO_BUILD_PREVIOUS_*. Checked again as selected, since these are what the device trusts.
static_assert(NivaloBuild::releaseKeyId(NIVALO_BUILD_CURRENT_KEY_ID, NIVALO_BUILD_LENGTH(NIVALO_BUILD_CURRENT_KEY_ID)) &&
                  NivaloBuild::publicKeyPem(NIVALO_BUILD_CURRENT_PUBLIC_KEY_PEM,
                                            NIVALO_BUILD_LENGTH(NIVALO_BUILD_CURRENT_PUBLIC_KEY_PEM)),
              "the selected current firmware key needs a release key ID and a PEM public key");
#if defined(NIVALO_BUILD_PREVIOUS_KEY_ID)
static_assert(NivaloBuild::releaseKeyId(NIVALO_BUILD_PREVIOUS_KEY_ID, NIVALO_BUILD_LENGTH(NIVALO_BUILD_PREVIOUS_KEY_ID)) &&
                  NivaloBuild::publicKeyPem(NIVALO_BUILD_PREVIOUS_PUBLIC_KEY_PEM,
                                            NIVALO_BUILD_LENGTH(NIVALO_BUILD_PREVIOUS_PUBLIC_KEY_PEM)) &&
                  !NivaloBuild::sameText(NIVALO_BUILD_PREVIOUS_KEY_ID, NIVALO_BUILD_CURRENT_KEY_ID),
              "the selected previous firmware key needs its own release key ID and a PEM public key");
#endif

namespace NivaloBuild
{
#if defined(NIVALO_BUILD_PREVIOUS_KEY_ID)
constexpr size_t FirmwareSigningKeyCount = 2U;
#else
constexpr size_t FirmwareSigningKeyCount = 1U;
#endif

// One of the selected environment's keys, key ID and PEM byte for byte.
inline bool environmentFirmwareKey(const char *keyId, const char *publicKeyPem)
{
    return keyId != NULL && publicKeyPem != NULL &&
           ((strcmp(keyId, NIVALO_BUILD_CURRENT_KEY_ID) == 0 &&
             strcmp(publicKeyPem, NIVALO_BUILD_CURRENT_PUBLIC_KEY_PEM) == 0)
#if defined(NIVALO_BUILD_PREVIOUS_KEY_ID)
            || (strcmp(keyId, NIVALO_BUILD_PREVIOUS_KEY_ID) == 0 &&
                strcmp(publicKeyPem, NIVALO_BUILD_PREVIOUS_PUBLIC_KEY_PEM) == 0)
#endif
           );
}
} // namespace NivaloBuild

// --- Firmware identity (the image descriptor, NivaloImageIdentity.cpp) ---------------------------

#if defined(NIVALO_PRODUCT_ID)
#define NIVALO_BUILD_PRODUCT_ID NIVALO_PRODUCT_ID
#else
#define NIVALO_BUILD_PRODUCT_ID ""
#endif
#if defined(NIVALO_SECURITY_VERSION)
#define NIVALO_BUILD_SECURITY_VERSION NIVALO_SECURITY_VERSION
#else
#define NIVALO_BUILD_SECURITY_VERSION 0
#endif

static_assert(NIVALO_BUILD_LENGTH(NIVALO_BUILD_PRODUCT_ID) == 0U ||
                  NivaloBuild::isUuid(NIVALO_BUILD_PRODUCT_ID, NIVALO_BUILD_LENGTH(NIVALO_BUILD_PRODUCT_ID)),
              "NIVALO_PRODUCT_ID must be the product's firmware product ID, a lowercase UUID such as "
              "\"0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c\" (with the quotes escaped in platformio.ini)");
static_assert((NIVALO_BUILD_SECURITY_VERSION) == (long long)(NIVALO_BUILD_SECURITY_VERSION) &&
                  (long long)(NIVALO_BUILD_SECURITY_VERSION) >= 0LL &&
                  (long long)(NIVALO_BUILD_SECURITY_VERSION) <= 2147483647LL,
              "NIVALO_SECURITY_VERSION must be a whole number from 1 to 2147483647");
static_assert((NIVALO_BUILD_LENGTH(NIVALO_BUILD_PRODUCT_ID) == 0U) == ((NIVALO_BUILD_SECURITY_VERSION) == 0),
              "Set NIVALO_PRODUCT_ID and NIVALO_SECURITY_VERSION (1-2147483647) together for an image that can "
              "update over the air, or neither for a USB-only image");

// --- Firmware version, hardware name and credential storage -------------------------------------

#if defined(NIVALO_IOT_FIRMWARE_VERSION)
#define NIVALO_BUILD_FIRMWARE_VERSION NIVALO_IOT_FIRMWARE_VERSION
#else
#define NIVALO_BUILD_FIRMWARE_VERSION "0.0.0-dev"
#endif
#if defined(NIVALO_IOT_HARDWARE_NAME)
#define NIVALO_BUILD_HARDWARE_NAME NIVALO_IOT_HARDWARE_NAME
#else
#define NIVALO_BUILD_HARDWARE_NAME NIVALO_BOARD_NAME
#endif

static_assert(NivaloBuild::isText(NIVALO_BUILD_FIRMWARE_VERSION, NIVALO_BUILD_LENGTH(NIVALO_BUILD_FIRMWARE_VERSION), 64U),
              "NIVALO_IOT_FIRMWARE_VERSION must be 1-64 bytes of text without control characters or leading "
              "or trailing spaces, such as \"1.2.0\" (with the quotes escaped in platformio.ini)");
static_assert(NivaloBuild::isText(NIVALO_BUILD_HARDWARE_NAME, NIVALO_BUILD_LENGTH(NIVALO_BUILD_HARDWARE_NAME), 64U),
              "NIVALO_IOT_HARDWARE_NAME must be 1-64 bytes of text without control characters or leading or "
              "trailing spaces");

// Plain NVS keeps the Wi-Fi password, MQTT credentials and claim proof key readable by anyone with
// the board in hand (README, "Credential storage"). Without it provisioning needs encrypted NVS.
#if defined(NIVALO_ALLOW_PLAINTEXT_NVS)
#if NIVALO_ALLOW_PLAINTEXT_NVS != 0 && NIVALO_ALLOW_PLAINTEXT_NVS != 1
#error "NIVALO_ALLOW_PLAINTEXT_NVS must be 0 or 1"
#endif
#define NIVALO_BUILD_ALLOW_PLAINTEXT_NVS NIVALO_ALLOW_PLAINTEXT_NVS
#else
#define NIVALO_BUILD_ALLOW_PLAINTEXT_NVS 0
#endif

// --- Status pixel --------------------------------------------------------------------------------

// The profile drives the SDK's status pixel only when the build names it itself:
// NIVALO_STATUS_NEOPIXEL_ENABLED=1 with NIVALO_STATUS_NEOPIXEL_PIN, not NivaloStatusPixel.h's
// defaults (its _DEFAULTED markers), on a board profile or not.
#if defined(NIVALO_STATUS_NEOPIXEL_ENABLED) && !defined(NIVALO_STATUS_NEOPIXEL_ENABLED_DEFAULTED) && \
    defined(NIVALO_STATUS_NEOPIXEL_PIN) && !defined(NIVALO_STATUS_NEOPIXEL_PIN_DEFAULTED)
#if NIVALO_STATUS_NEOPIXEL_ENABLED
#define NIVALO_BUILD_STATUS_PIXEL 1
#else
#define NIVALO_BUILD_STATUS_PIXEL 0
#endif
#else
#define NIVALO_BUILD_STATUS_PIXEL 0
#endif

#endif

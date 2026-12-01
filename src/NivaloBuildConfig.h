#ifndef NIVALO_BUILD_CONFIG_H
#define NIVALO_BUILD_CONFIG_H

// The build profile: what a firmware image takes from its build rather than from its sketch
// (README, "Build profile"). Project-wide build flags (platformio.ini build_flags) select it, so the
// SDK's own translation units (NivaloBuildIdentity.h, NivaloBuildProfile.cpp) see exactly the
// values the template rendered; a #define in a sketch file changes nothing here.
//
//   NIVALO_ENVIRONMENT_STAGING=1 or NIVALO_ENVIRONMENT_PRODUCTION=1    default: staging
//   NIVALO_PRODUCT_ID="<firmware product ID>" with NIVALO_SECURITY_VERSION=<1..2147483647>
//                                     both for an OTA-capable image; neither for a USB-only one
//   NIVALO_IOT_FIRMWARE_VERSION="<1-64 bytes of text>"                default: "0.0.0-dev"
//   NIVALO_IDENTITY_SOURCE=1          the three above come from the project's generated
//                                     src/nivalo_build_identity.cpp instead (the starter template)
//   NIVALO_IOT_HARDWARE_NAME="<1-64 bytes of text>"                   default: the board profile's
//   NIVALO_ALLOW_PLAINTEXT_NVS=0 or 1                                 default: 0
//   NIVALO_BOARD_<profile>=1                                          NivaloBoard.h
//
// The environment fixes the API origin, the claim URL and the firmware trust (NivaloFirmwareTrust.cpp).
// A NIVALO_API_ORIGIN or NIVALO_DEVICE_CLAIM_URL flag must name the same; any NIVALO_BUILD_* value set
// from outside is refused. An invalid or conflicting value fails the build here, never later on a
// device. These checks catch misconfiguration (the wrong environment, test keys in a release, partial
// or stale values); the sketch itself is trusted code. A build that names its environment is a
// release profile: its keys come from the SDK only, NivaloDevice refuses any other firmware key and
// NivaloProvisioning claims only through that environment. A developer build without an environment
// flag may pass its own origin, claim URL and keys in NivaloMqttConfig and NivaloProvisioningConfig.
//
// Arduino-free: the host tests compile it.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Everything this header resolves is the SDK's: a project or build flag that sets one of these
// values instead of the flags above fails the build.
#if defined(NIVALO_BUILD_ENVIRONMENT) || defined(NIVALO_BUILD_RELEASE_PROFILE) || defined(NIVALO_BUILD_API_ORIGIN) ||     \
    defined(NIVALO_BUILD_STAGING_API_ORIGIN) || defined(NIVALO_BUILD_PRODUCTION_API_ORIGIN) ||                             \
    defined(NIVALO_BUILD_CLAIM_URL) ||                                                                                     \
    defined(NIVALO_BUILD_PRODUCT_ID) || defined(NIVALO_BUILD_SECURITY_VERSION) ||                                          \
    defined(NIVALO_BUILD_FIRMWARE_VERSION) || defined(NIVALO_BUILD_HARDWARE_NAME) ||                                       \
    defined(NIVALO_BUILD_ALLOW_PLAINTEXT_NVS) || defined(NIVALO_BUILD_STATUS_PIXEL) || defined(NIVALO_BUILD_LENGTH) ||    \
    defined(NIVALO_BUILD_IDENTITY_FUNCTION) || defined(NIVALO_BUILD_IDENTITY_LABEL)
#error "NIVALO_BUILD_* values come from the build profile: remove them from the project and its build flags, and set the NIVALO_* flags of NivaloBuildConfig.h instead"
#endif

#include "NivaloBoard.h"
#include "NivaloUrlHost.h"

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
#else
#define NIVALO_BUILD_ENVIRONMENT "staging"
#define NIVALO_BUILD_API_ORIGIN NIVALO_BUILD_STAGING_API_ORIGIN
#endif
#define NIVALO_BUILD_CLAIM_URL NIVALO_BUILD_API_ORIGIN "/v1/device-claims/exchange"

// With NIVALO_IDENTITY_SOURCE=1 the identity's translation unit (NivaloBuildIdentity.h) and the SDK's
// files are bound to one environment at link time. The SDK's files reach the identity through a
// function named for the environment they were compiled for: the version label
// (NIVALO_BUILD_FIRMWARE_VERSION), and the claim check (NivaloBuild::claimUrlAllowed()). The identity's
// unit defines only the one its descriptor names. So an identity compiled for another environment
// than the SDK (an environment flag the SDK doesn't see, such as one in build_src_flags), or none, or
// two, fails to link: an image never names one environment while it claims through another. Both
// references depend on nothing but NIVALO_IDENTITY_SOURCE and the environment: no other macro a
// project sets removes them.
#if NIVALO_BUILD_RELEASE_PROFILE && defined(NIVALO_ENVIRONMENT_PRODUCTION)
#define NIVALO_BUILD_IDENTITY_FUNCTION nivalo_build_identity_production
#elif NIVALO_BUILD_RELEASE_PROFILE
#define NIVALO_BUILD_IDENTITY_FUNCTION nivalo_build_identity_staging
#else
#define NIVALO_BUILD_IDENTITY_FUNCTION nivalo_build_identity_developer
#endif
#if defined(NIVALO_IDENTITY_SOURCE)
extern "C" const char *NIVALO_BUILD_IDENTITY_FUNCTION(void);
#endif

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

namespace NivaloBuild
{
// Claims go only to the service the image was built for. In a release profile a claim URL must
// have its environment's origin (scheme and host in any letter case, same port); a developer build
// may use any HTTPS claim service. NivaloProvisioning checks this before it accepts a claim.
//
// With NIVALO_IDENTITY_SOURCE=1 this header only declares it: its one definition is in the SDK's
// NivaloBuildConfig.cpp, which also binds the claim path to the identity (NIVALO_BUILD_IDENTITY_FUNCTION),
// so a translation unit compiled with other flags (a sketch file with build_src_flags) has no copy of its
// own. NivaloProvisioning::begin() binds the claim path as well, whichever definition an image links.
#if defined(NIVALO_IDENTITY_SOURCE)
bool claimUrlAllowed(const char *claimUrl);
#else
inline bool claimUrlAllowed(const char *claimUrl)
{
    char origin[NivaloUrlOriginCapacity];
    char expected[NivaloUrlOriginCapacity];
    if (!nivaloUrlOrigin(claimUrl, origin, sizeof(origin))) return false;
#if NIVALO_BUILD_RELEASE_PROFILE
    return nivaloUrlOrigin(NIVALO_BUILD_API_ORIGIN, expected, sizeof(expected)) && strcmp(origin, expected) == 0;
#else
    (void)expected;
    return true;
#endif
}
#endif
} // namespace NivaloBuild

// --- Firmware trust (NivaloFirmwareTrust.cpp) ----------------------------------------------------

// A release profile's keys come from the SDK only. A developer build without an environment flag
// may define its own (the Esp32Only example reads NIVALO_FIRMWARE_* from its nivalo_config.h).
#if NIVALO_BUILD_RELEASE_PROFILE && (defined(NIVALO_FIRMWARE_CURRENT_KEY_ID) || defined(NIVALO_FIRMWARE_CURRENT_PUBLIC_KEY_PEM) || \
                                     defined(NIVALO_FIRMWARE_PREVIOUS_KEY_ID) || defined(NIVALO_FIRMWARE_PREVIOUS_PUBLIC_KEY_PEM))
#error "A staging or production build's firmware signing keys come from the SDK (NivaloFirmwareTrust.cpp): remove the NIVALO_FIRMWARE_* key definitions"
#endif

// --- Firmware identity and version label (NivaloBuildIdentity.h) --------------------------------

// With NIVALO_IDENTITY_SOURCE=1 (the starter template) one translation unit defines the product ID,
// the security version and the version label: the project's generated src/nivalo_build_identity.cpp,
// through NivaloBuildIdentity.h. Every other one compiles without them, so its flags and its object
// stay the same from one build to the next. Without it they come from the project-wide build flags,
// and every translation unit resolves and checks them.
#if defined(NIVALO_IDENTITY_SOURCE) && NIVALO_IDENTITY_SOURCE != 1
#error "NIVALO_IDENTITY_SOURCE=1 takes this build's identity from src/nivalo_build_identity.cpp: set it to 1 or remove it"
#endif

#if defined(NIVALO_IDENTITY_SOURCE) && !defined(NIVALO_IDENTITY_TRANSLATION_UNIT) && \
    (defined(NIVALO_PRODUCT_ID) || defined(NIVALO_SECURITY_VERSION) || defined(NIVALO_IOT_FIRMWARE_VERSION))
#error "With NIVALO_IDENTITY_SOURCE=1 this build's identity comes from src/nivalo_build_identity.cpp only: remove NIVALO_PRODUCT_ID, NIVALO_SECURITY_VERSION and NIVALO_IOT_FIRMWARE_VERSION from the build flags and the sketch"
#endif
// The identity file's environment (#95) comes from that file alone: a project-wide marker would stand
// in for a file that names none, or another environment's.
#if defined(NIVALO_IDENTITY_SOURCE) && !defined(NIVALO_IDENTITY_TRANSLATION_UNIT) && \
    (defined(NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION) || defined(NIVALO_IDENTITY_ENVIRONMENT_STAGING))
#error "NIVALO_IDENTITY_ENVIRONMENT_* may come only from src/nivalo_build_identity.cpp: remove it from the build flags and the sketch"
#endif

// The identity's values: everywhere from the build flags, or with NIVALO_IDENTITY_SOURCE=1 in the identity's
// own file only (NIVALO_IDENTITY_TRANSLATION_UNIT selects what that file defines, nothing else).
#if !defined(NIVALO_IDENTITY_SOURCE) || defined(NIVALO_IDENTITY_TRANSLATION_UNIT)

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

#if defined(NIVALO_IOT_FIRMWARE_VERSION)
#define NIVALO_BUILD_IDENTITY_LABEL NIVALO_IOT_FIRMWARE_VERSION
#else
#define NIVALO_BUILD_IDENTITY_LABEL "0.0.0-dev"
#endif
static_assert(NivaloBuild::isText(NIVALO_BUILD_IDENTITY_LABEL, NIVALO_BUILD_LENGTH(NIVALO_BUILD_IDENTITY_LABEL), 64U),
              "NIVALO_IOT_FIRMWARE_VERSION must be 1-64 bytes of text without control characters or leading "
              "or trailing spaces, such as \"1.2.0\" (with the quotes escaped in platformio.ini)");
#endif

// The version label every file reports: the flag's, or with NIVALO_IDENTITY_SOURCE=1 the identity's, through
// the function named for this file's environment, in every file alike.
#if defined(NIVALO_IDENTITY_SOURCE)
#define NIVALO_BUILD_FIRMWARE_VERSION (NIVALO_BUILD_IDENTITY_FUNCTION())
#else
#define NIVALO_BUILD_FIRMWARE_VERSION NIVALO_BUILD_IDENTITY_LABEL
#endif

// --- Hardware name and credential storage --------------------------------------------------------

#if defined(NIVALO_IOT_HARDWARE_NAME)
#define NIVALO_BUILD_HARDWARE_NAME NIVALO_IOT_HARDWARE_NAME
#else
#define NIVALO_BUILD_HARDWARE_NAME NIVALO_BOARD_NAME
#endif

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

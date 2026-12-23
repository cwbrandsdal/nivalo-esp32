#ifndef NIVALO_BUILD_IDENTITY_H
#define NIVALO_BUILD_IDENTITY_H

// This build's identity: the image descriptor (specs/cloud-mqtt-v1.1.md sections 11.2-11.4) and its
// extension 1, and the version label the device reports (README, "Build identity"). It defines them,
// so exactly one translation unit of an image includes it:
//
//   - With NIVALO_IDENTITY_SOURCE=1 (the starter template), the project's generated
//     src/nivalo_build_identity.cpp, which sets the identity first:
//
//         #define NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION 1    or _STAGING: what it was rendered for
//         #define NIVALO_PRODUCT_ID "<firmware product ID>"   with NIVALO_SECURITY_VERSION, or neither
//         #define NIVALO_SECURITY_VERSION <1..2147483647>
//         #define NIVALO_IOT_FIRMWARE_VERSION "<version label>"  optional
//         #include <NivaloBuildIdentity.h>
//
//     Every other translation unit compiles without these values. The build flags are then the
//     same for every build of a board and environment, so the framework, the libraries and the SDK
//     come from the build cache, and only this file is compiled again for a new identity.
//   - Without it, the SDK's NivaloImageIdentity.cpp, from the project-wide build flags (a
//     developer's own platformio.ini). Every translation unit sees the identity there.
//
// Either way NivaloBuildConfig.h checks the values, and the descriptor is the same for the same
// identity, environment, image kind and board profile.
//
// The descriptor and its extension:
//   offset  0  magic[16]        4E 56 4C 4F D3 9A 2B E1 77 05 C6 8F 31 B4 6D 10
//          16  productId[40]    NIVALO_PRODUCT_ID, NUL padded; empty for a USB-only image
//          56  securityVersion  NIVALO_SECURITY_VERSION, little endian; 0 for a USB-only image
//          60  check            FNV-1a-32, little endian, of bytes 0-59
// Extension 1 follows the 64-byte descriptor in the same object (docs/board-packs.md, "Image
// descriptor"). A reader of the original descriptor stops before it; a factory board pack reads it to
// learn the build profile's environment, the image kind and the board profile:
//          64  magic[8]         4E 56 4C 58 8E 31 C7 5A
//          72  version          1
//          73  environment      0 none (developer profile, its own origin and keys), 1 staging, 2 production
//          74  kind             0 application; 1 is taken (an evaluation artifact this SDK no longer builds)
//          75  reserved         0
//          76  boardProfile[32] the board profile's ID (NivaloBoard.h), or in a chip-target recipe's image
//                               (NIVALO_PORTABLE_TARGET=1) its chip target (esp32, esp32s2, esp32s3,
//                               esp32c3); NUL padded; empty otherwise.
//         108  check            FNV-1a-32, little endian, of bytes 0-107
// The trailer (protocol v1.2 section 11.4) follows extension 1, read only by a device that installs the image:
//         112  magic[8]         4E 56 4C 46 A1 5C 0E 93
//         120  version          1
//         121  features         bit 0: the image handles updates on trial (it never confirms itself; the SDK
//                               does, after its trial). Set for an image with a product identity on a core that
//                               calls Arduino's verifyRollbackLater() (NIVALO_IMAGE_HANDLES_TRIAL below).
//         122  reserved[2]      0
//         124  check            FNV-1a-32, little endian, of bytes 0-123
//
// Light on purpose (no NivaloOtaPolicy.h, which brings ArduinoJson): the identity's translation unit
// is the one compiled for every build.

#if !defined(NIVALO_IDENTITY_SOURCE) && !defined(NIVALO_IDENTITY_FROM_BUILD_FLAGS)
#error "src/nivalo_build_identity.cpp defines this build's identity only with -DNIVALO_IDENTITY_SOURCE=1 in build_flags, as the starter template sets it"
#endif

// This header marks the one translation unit that defines the identity; a marker from anywhere else
// (a project-wide flag) would let other units pass for it.
#if defined(NIVALO_IDENTITY_TRANSLATION_UNIT)
#error "NIVALO_IDENTITY_TRANSLATION_UNIT is NivaloBuildIdentity.h's own: remove it from the build flags and the project"
#endif

// With NIVALO_IDENTITY_SOURCE=1 the identity file names the environment it was rendered for (#95), and
// it must be the build's: a production identity copied into a staging project (or the other way
// round) would otherwise name the build's environment in its descriptor, and claim there, with the
// other environment's product. NivaloBuildConfig.h refuses the marker in every other translation unit,
// so it comes from the file alone (a project-wide flag can't stand in for a file that names none).
#if defined(NIVALO_IDENTITY_SOURCE) && defined(NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION) && (NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION) != 1
#error "NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION names the identity's environment: set it to 1 or remove it"
#endif
#if defined(NIVALO_IDENTITY_SOURCE) && defined(NIVALO_IDENTITY_ENVIRONMENT_STAGING) && (NIVALO_IDENTITY_ENVIRONMENT_STAGING) != 1
#error "NIVALO_IDENTITY_ENVIRONMENT_STAGING names the identity's environment: set it to 1 or remove it"
#endif
#if defined(NIVALO_IDENTITY_SOURCE) && (defined(NIVALO_IDENTITY_ENVIRONMENT_PRODUCTION) != defined(NIVALO_ENVIRONMENT_PRODUCTION) || \
                                        defined(NIVALO_IDENTITY_ENVIRONMENT_STAGING) != defined(NIVALO_ENVIRONMENT_STAGING))
#error "src/nivalo_build_identity.cpp was rendered for another environment than this build's NIVALO_ENVIRONMENT_* flag: render the project again for this environment"
#endif

// NivaloBuildConfig.h resolves and checks the identity in this translation unit only.
#define NIVALO_IDENTITY_TRANSLATION_UNIT 1

#include <stddef.h>
#include <stdint.h>

#include "NivaloBuildConfig.h"

#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
#include <sdkconfig.h>
#endif

// This image handles updates on trial: it can update over the air (a product identity), and its core calls
// verifyRollbackLater() at the start, under the same condition as Arduino's call in initArduino()
// (CONFIG_APP_ROLLBACK_ENABLE, esp32-hal-misc.c). A USB-only image doesn't get the SDK's hook, so a sketch may keep
// its own there.
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD) && defined(CONFIG_APP_ROLLBACK_ENABLE) && \
    defined(NIVALO_SECURITY_VERSION) && (NIVALO_SECURITY_VERSION) > 0
#define NIVALO_IMAGE_HANDLES_TRIAL 1
#else
#define NIVALO_IMAGE_HANDLES_TRIAL 0
#endif

struct NivaloImageDescriptorLayout
{
    uint8_t magic[16];
    char productId[40];
    uint8_t securityVersion[4];
    uint8_t check[4];
    uint8_t extensionMagic[8];
    uint8_t extensionVersion;
    uint8_t environment;
    uint8_t kind;
    uint8_t reserved;
    char boardProfile[32];
    uint8_t extensionCheck[4];
    uint8_t trailerMagic[8];
    uint8_t trailerVersion;
    uint8_t trailerFeatures;
    uint8_t trailerReserved[2];
    uint8_t trailerCheck[4];
};
// The descriptor proper is NivaloImageDescriptorBytes (NivaloOtaPolicy.h) long.
static_assert(offsetof(NivaloImageDescriptorLayout, extensionMagic) == 64U, "descriptor layout");
static_assert(offsetof(NivaloImageDescriptorLayout, trailerMagic) == 64U + 48U, "descriptor extension layout");
static_assert(sizeof(NivaloImageDescriptorLayout) == 64U + 48U + 16U, "descriptor trailer layout");

// A chip target's pack (docs/board-packs.md, "Chip packs") takes an image whose field is that chip
// target, which only the four reviewed recipes write (NIVALO_PORTABLE_TARGET); a board profile's pack
// one whose field is that profile. Any other build, a host build too, leaves it empty.
#if NIVALO_BOARD_PROFILE_SELECTED
#define NIVALO_IMAGE_BOARD_PROFILE NIVALO_BOARD_NAME
#elif defined(NIVALO_PORTABLE_TARGET) && defined(NIVALO_CHIP_TARGET)
#define NIVALO_IMAGE_BOARD_PROFILE NIVALO_CHIP_TARGET
#else
#define NIVALO_IMAGE_BOARD_PROFILE ""
#endif
static_assert(sizeof(NIVALO_IMAGE_BOARD_PROFILE) <= 32U, "a board profile ID fits the descriptor extension");

namespace
{
#define NIVALO_IMAGE_MAGIC 0x4E, 0x56, 0x4C, 0x4F, 0xD3, 0x9A, 0x2B, 0xE1, 0x77, 0x05, 0xC6, 0x8F, 0x31, 0xB4, 0x6D, 0x10
#define NIVALO_IMAGE_EXTENSION_MAGIC 0x4E, 0x56, 0x4C, 0x58, 0x8E, 0x31, 0xC7, 0x5A
#define NIVALO_IMAGE_TRAILER_MAGIC 0x4E, 0x56, 0x4C, 0x46, 0xA1, 0x5C, 0x0E, 0x93
constexpr uint8_t Magic[16] = {NIVALO_IMAGE_MAGIC};
constexpr uint8_t ExtensionMagic[8] = {NIVALO_IMAGE_EXTENSION_MAGIC};
constexpr uint8_t TrailerMagic[8] = {NIVALO_IMAGE_TRAILER_MAGIC};
constexpr uint8_t TrailerVersion = 1U;
// Bit 0: the image handles updates on trial.
constexpr uint8_t TrailerFeatures = NIVALO_IMAGE_HANDLES_TRIAL ? 1U : 0U;
constexpr uint32_t Version = (uint32_t)(NIVALO_BUILD_SECURITY_VERSION);
constexpr uint8_t ExtensionVersion = 1U;
// A release profile's environment, which also fixes its origin and firmware keys
// (NivaloBuildConfig.h); a developer build has none.
#if NIVALO_BUILD_RELEASE_PROFILE && defined(NIVALO_ENVIRONMENT_PRODUCTION)
constexpr uint8_t Environment = 2U;
#elif NIVALO_BUILD_RELEASE_PROFILE
constexpr uint8_t Environment = 1U;
#else
constexpr uint8_t Environment = 0U;
#endif
constexpr uint8_t Kind = 0U;

constexpr uint32_t step(uint32_t hash, uint8_t byte) { return (uint32_t)((hash ^ byte) * 16777619ULL); }

constexpr uint8_t productByte(size_t index)
{
    return index < sizeof(NIVALO_BUILD_PRODUCT_ID) - 1U ? (uint8_t)NIVALO_BUILD_PRODUCT_ID[index] : (uint8_t)0U;
}

constexpr uint8_t descriptorByte(size_t index)
{
    return index < 16U ? Magic[index]
                       : index < 56U ? productByte(index - 16U) : (uint8_t)((Version >> (8U * (index - 56U))) & 0xFFU);
}

constexpr uint32_t checkOf(uint32_t hash, size_t index)
{
    return index == 60U ? hash : checkOf(step(hash, descriptorByte(index)), index + 1U);
}

constexpr uint32_t Check = checkOf(2166136261UL, 0U);

constexpr uint8_t boardByte(size_t index)
{
    return index < sizeof(NIVALO_IMAGE_BOARD_PROFILE) - 1U ? (uint8_t)NIVALO_IMAGE_BOARD_PROFILE[index] : (uint8_t)0U;
}

// Byte `index` of the whole descriptor, extension included.
constexpr uint8_t fullByte(size_t index)
{
    return index < 60U   ? descriptorByte(index)
           : index < 64U ? (uint8_t)((Check >> (8U * (index - 60U))) & 0xFFU)
           : index < 72U ? ExtensionMagic[index - 64U]
           : index == 72U ? ExtensionVersion
           : index == 73U ? Environment
           : index == 74U ? Kind
           : index == 75U ? (uint8_t)0U
                          : boardByte(index - 76U);
}

constexpr uint32_t extensionCheckOf(uint32_t hash, size_t index)
{
    return index == 108U ? hash : extensionCheckOf(step(hash, fullByte(index)), index + 1U);
}

constexpr uint32_t ExtensionCheck = extensionCheckOf(2166136261UL, 0U);

// Byte `index` of the descriptor with its extension and trailer, up to the trailer's check.
constexpr uint8_t trailedByte(size_t index)
{
    return index < 108U   ? fullByte(index)
           : index < 112U ? (uint8_t)((ExtensionCheck >> (8U * (index - 108U))) & 0xFFU)
           : index < 120U ? TrailerMagic[index - 112U]
           : index == 120U ? TrailerVersion
           : index == 121U ? TrailerFeatures
                           : (uint8_t)0U;
}

constexpr uint32_t trailerCheckOf(uint32_t hash, size_t index)
{
    return index == 124U ? hash : trailerCheckOf(step(hash, trailedByte(index)), index + 1U);
}

constexpr uint32_t TrailerCheck = trailerCheckOf(2166136261UL, 0U);
} // namespace

// External linkage and an escaping address keep exactly one copy of the descriptor in the image.
extern const NivaloImageDescriptorLayout nivaloImageDescriptor;
__attribute__((used)) const NivaloImageDescriptorLayout nivaloImageDescriptor = {
    {NIVALO_IMAGE_MAGIC},
    NIVALO_BUILD_PRODUCT_ID,
    {(uint8_t)(Version & 0xFFU), (uint8_t)((Version >> 8U) & 0xFFU), (uint8_t)((Version >> 16U) & 0xFFU),
     (uint8_t)((Version >> 24U) & 0xFFU)},
    {(uint8_t)(Check & 0xFFU), (uint8_t)((Check >> 8U) & 0xFFU), (uint8_t)((Check >> 16U) & 0xFFU),
     (uint8_t)((Check >> 24U) & 0xFFU)},
    {NIVALO_IMAGE_EXTENSION_MAGIC},
    ExtensionVersion,
    Environment,
    Kind,
    0U,
    NIVALO_IMAGE_BOARD_PROFILE,
    {(uint8_t)(ExtensionCheck & 0xFFU), (uint8_t)((ExtensionCheck >> 8U) & 0xFFU),
     (uint8_t)((ExtensionCheck >> 16U) & 0xFFU), (uint8_t)((ExtensionCheck >> 24U) & 0xFFU)},
    {NIVALO_IMAGE_TRAILER_MAGIC},
    TrailerVersion,
    TrailerFeatures,
    {0U, 0U},
    {(uint8_t)(TrailerCheck & 0xFFU), (uint8_t)((TrailerCheck >> 8U) & 0xFFU), (uint8_t)((TrailerCheck >> 16U) & 0xFFU),
     (uint8_t)((TrailerCheck >> 24U) & 0xFFU)}};

#if NIVALO_IMAGE_HANDLES_TRIAL
// Updates on trial (protocol v1.2 section 11.5), which the trailer above says this image handles. Arduino calls
// this first in initArduino(), before NVS, the network and setup(), and marks the image valid itself only when it
// returns false. nivaloTrialStart() (NivaloTrial.cpp) starts the five minutes of an image the boot loader holds
// unconfirmed and returns true for it, so only the SDK confirms it. Defined here, beside the descriptor, so an
// image that says it handles the trial always has it; a sketch with a product identity that defines its own fails
// to link (README, "Updates on trial").
extern "C" bool nivaloTrialStart(void);
extern "C" bool verifyRollbackLater(void)
{
    return nivaloTrialStart();
}
#endif

// Declared in NivaloOtaPolicy.h.
const uint8_t *nivaloRunningImageDescriptorBytes()
{
    return reinterpret_cast<const uint8_t *>(&nivaloImageDescriptor);
}

#if defined(NIVALO_IDENTITY_SOURCE)
// The version label, under the name of the environment this descriptor names: the SDK's files call
// the one named for theirs (NivaloBuildConfig.h, NIVALO_BUILD_IDENTITY_FUNCTION), so they link only
// with an identity of their own environment.
extern "C" const char *NIVALO_BUILD_IDENTITY_FUNCTION(void)
{
    return NIVALO_BUILD_IDENTITY_LABEL;
}

// The identity's presence, whatever the environment: the starter template links with
// -Wl,--require-defined=nivalo_build_identity, so an image without this file (left out by a
// build_src_filter, say) fails to link, and the linker keeps it and the descriptor it points to, also
// when the sketch never reaches the SDK.
extern "C" const void *const nivalo_build_identity;
extern "C" __attribute__((used)) const void *const nivalo_build_identity = &nivaloImageDescriptor;

// Without that flag (a project of one's own), this constructor keeps the descriptor all the same: the
// linker keeps every constructor. It does nothing when it runs.
__attribute__((constructor)) static void nivaloKeepImageDescriptor()
{
    __asm__ __volatile__("" : : "r"(&nivaloImageDescriptor) : "memory");
}
#endif

#endif

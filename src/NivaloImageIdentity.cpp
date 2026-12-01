// The image descriptor of this firmware build (specs/cloud-mqtt-v1.1.md sections 11.2-11.4).
//
// Set per environment at build time, both or neither (NivaloBuildConfig.h checks them):
//   -DNIVALO_PRODUCT_ID=\"<product UUID>\"   staging and production use different product IDs
//   -DNIVALO_SECURITY_VERSION=<1..2147483647> raise it with every release
// Without a product ID every OTA job is rejected.
//
// Extension 1 follows the 64-byte descriptor in the same object (docs/board-packs.md, "Image
// descriptor"). A reader of the original descriptor stops before it; a factory board pack reads it to
// learn the build profile's environment, the image kind and the board profile:
//   offset 64  magic[8]         4E 56 4C 58 8E 31 C7 5A
//          72  version          1
//          73  environment      0 none (developer profile, its own origin and keys), 1 staging, 2 production
//          74  kind             0 application, 1 browser evaluation artifact (NIVALO_BROWSER_FLASH_ARTIFACT)
//          75  reserved         0
//          76  boardProfile[32] the board profile's ID (NivaloBoard.h), NUL padded; empty without a profile
//         108  check            FNV-1a-32, little endian, of bytes 0-107

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "NivaloBuildConfig.h"
#include "NivaloOtaPolicy.h"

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
};
static_assert(offsetof(NivaloImageDescriptorLayout, extensionMagic) == NivaloImageDescriptorBytes, "descriptor layout");
static_assert(sizeof(NivaloImageDescriptorLayout) == NivaloImageDescriptorBytes + 48U, "descriptor extension layout");

#if NIVALO_BOARD_PROFILE_SELECTED
#define NIVALO_IMAGE_BOARD_PROFILE NIVALO_BOARD_NAME
#else
#define NIVALO_IMAGE_BOARD_PROFILE ""
#endif
static_assert(sizeof(NIVALO_IMAGE_BOARD_PROFILE) <= 32U, "a board profile ID fits the descriptor extension");

namespace
{
#define NIVALO_IMAGE_MAGIC 0x4E, 0x56, 0x4C, 0x4F, 0xD3, 0x9A, 0x2B, 0xE1, 0x77, 0x05, 0xC6, 0x8F, 0x31, 0xB4, 0x6D, 0x10
#define NIVALO_IMAGE_EXTENSION_MAGIC 0x4E, 0x56, 0x4C, 0x58, 0x8E, 0x31, 0xC7, 0x5A
constexpr uint8_t Magic[16] = {NIVALO_IMAGE_MAGIC};
constexpr uint8_t ExtensionMagic[8] = {NIVALO_IMAGE_EXTENSION_MAGIC};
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
#if defined(NIVALO_BROWSER_FLASH_ARTIFACT) && NIVALO_BROWSER_FLASH_ARTIFACT
constexpr uint8_t Kind = 1U;
#else
constexpr uint8_t Kind = 0U;
#endif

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
     (uint8_t)((ExtensionCheck >> 16U) & 0xFFU), (uint8_t)((ExtensionCheck >> 24U) & 0xFFU)}};

const uint8_t *nivaloRunningImageDescriptorBytes()
{
    return reinterpret_cast<const uint8_t *>(&nivaloImageDescriptor);
}

const NivaloImageIdentity &nivaloRunningImageIdentity()
{
    static NivaloImageIdentity identity;
    static bool loaded = false;
    if (!loaded)
    {
        // Read through the scanner so the running identity and a downloaded image's identity
        // are decoded by the same code.
        NivaloImageDescriptorScanner scanner;
        scanner.update(nivaloRunningImageDescriptorBytes(), NivaloImageDescriptorBytes);
        if (!scanner.identity(&identity))
        {
            identity = NivaloImageIdentity();
        }
        loaded = true;
    }
    return identity;
}

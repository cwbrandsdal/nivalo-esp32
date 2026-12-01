// The image descriptor and the version label don't depend on how a build sets its identity (#80):
// from the project-wide build flags (NivaloImageIdentity.cpp) or from the starter template's
// generated src/nivalo_build_identity.cpp (NIVALO_IDENTITY_SOURCE=1, build_identity_source.cpp here).
// CMakeLists.txt builds this file both ways for one identity, a staging image on the ESP32-S3 kit's
// board profile, and each must hold the descriptor an image of main's SDK (7e4aac7) carries for it.
#include <cstdio>
#include <cstring>

#include "NivaloBuildConfig.h"
#include "NivaloOtaPolicy.h"

namespace
{
// From the firmware.bin of scripts/render_template.py --board esp32-s3-devkitc-1 --environment staging
// --product-id 0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c --security-version 2147483647 --firmware-version
// 1.2.0, built with the SDK at 7e4aac7: the descriptor, then extension 1.
const uint8_t Expected[112] = {
    0x4E, 0x56, 0x4C, 0x4F, 0xD3, 0x9A, 0x2B, 0xE1, 0x77, 0x05, 0xC6, 0x8F, 0x31, 0xB4, 0x6D, 0x10, // magic
    0x30, 0x62, 0x36, 0x66, 0x33, 0x63, 0x31, 0x65, 0x2D, 0x38, 0x66, 0x30, 0x61, 0x2D, 0x34, 0x64, // product ID
    0x32, 0x62, 0x2D, 0x39, 0x63, 0x33, 0x65, 0x2D, 0x35, 0x61, 0x37, 0x64, 0x31, 0x66, 0x32, 0x65,
    0x34, 0x62, 0x36, 0x63, 0x00, 0x00, 0x00, 0x00,
    0xFF, 0xFF, 0xFF, 0x7F, // security version 2147483647
    0x6D, 0x22, 0xA2, 0x7D, // check
    0x4E, 0x56, 0x4C, 0x58, 0x8E, 0x31, 0xC7, 0x5A, // extension magic
    0x01, 0x01, 0x00, 0x00,                         // version 1, staging, application, reserved
    0x65, 0x73, 0x70, 0x33, 0x32, 0x2D, 0x73, 0x33, 0x2D, 0x64, 0x65, 0x76, 0x6B, 0x69, 0x74, 0x63, // esp32-s3-devkitc-1
    0x2D, 0x31, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x76, 0x9E, 0xA7, 0x4B, // extension check
};
} // namespace

int main()
{
    int failures = 0;
    const uint8_t *descriptor = nivaloRunningImageDescriptorBytes();
    for (size_t index = 0U; index < sizeof(Expected); index++)
    {
        if (descriptor[index] != Expected[index])
        {
            std::printf("FAIL descriptor byte %u: 0x%02X, expected 0x%02X\n", (unsigned)index, descriptor[index],
                        Expected[index]);
            failures++;
            break;
        }
    }

    // The scanner the OTA checks use reads it as this identity.
    const NivaloImageIdentity &running = nivaloRunningImageIdentity();
    if (std::strcmp(running.productId, "0b6f3c1e-8f0a-4d2b-9c3e-5a7d1f2e4b6c") != 0 || running.securityVersion != 2147483647U)
    {
        std::printf("FAIL running identity: %s %u\n", running.productId, (unsigned)running.securityVersion);
        failures++;
    }
    // From the build flags, or from the identity's translation unit through this environment's name.
    if (std::strcmp(NIVALO_BUILD_FIRMWARE_VERSION, "1.2.0") != 0)
    {
        std::printf("FAIL version label: %s\n", NIVALO_BUILD_FIRMWARE_VERSION);
        failures++;
    }
    return failures == 0 ? 0 : 1;
}

// Which images a chip pack takes, and which the device treats as needing its layout: only a build of one
// of the four reviewed chip-target recipes (NIVALO_PORTABLE_TARGET=1) names its chip target in the
// descriptor extension's board profile field. Any other build without a board profile (an older
// project, the advanced sketch's Feather build with default.csv) leaves it empty. CMakeLists.txt builds
// this file both ways for an ESP32-S3 image, and a third way with the S3 kit's preset, whose profile
// flag alias (NivaloBoard.h) leaves the field the chip target's. The OTA scanner reads the field back
// from an image, and nothing from an extension that isn't valid.
#include <cstdio>
#include <cstring>
#include <vector>

#include "NivaloBuildConfig.h"
#include "NivaloOtaPolicy.h"

#if defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1) && !defined(NIVALO_BOARD_S3_DEVKITC_1_N8)
#error "the S3 kit's preset defines the kit's profile flag for the sketch"
#endif

namespace
{
int failures = 0;

void check(bool condition, const char *what)
{
    if (condition) return;
    std::printf("FAIL %s\n", what);
    failures++;
}

uint32_t fnv1a(const uint8_t *data, size_t length)
{
    uint32_t hash = 2166136261UL;
    for (size_t index = 0U; index < length; index++) hash = (hash ^ data[index]) * 16777619UL;
    return hash;
}

// The image's descriptor and extension between other bytes, as the scanner reads a download.
bool scannedProfile(const std::vector<uint8_t> &descriptor, size_t keep, char (&profile)[33])
{
    std::vector<uint8_t> image(300U, 0x5A);
    image.insert(image.begin() + 100, descriptor.begin(), descriptor.begin() + keep);
    NivaloImageDescriptorScanner scanner;
    scanner.update(image.data(), keep < descriptor.size() ? 100U + keep : image.size());
    return scanner.boardProfile(profile);
}
} // namespace

int main()
{
    const uint8_t *running = nivaloRunningImageDescriptorBytes();
    char field[33] = {0};
    std::memcpy(field, running + 76, 32U);
    check(std::strcmp(field, EXPECT_BOARD_PROFILE) == 0, "the descriptor's board profile field");
    check(std::strcmp(NIVALO_BUILD_HARDWARE_NAME, "esp32s3") == 0, "the hardware name is the chip target's");
    for (size_t index = std::strlen(field); index < 32U; index++) check(running[76 + index] == 0U, "NUL padding");

    std::vector<uint8_t> descriptor(running, running + 112);
    char profile[33] = {0};
    check(scannedProfile(descriptor, 112U, profile) && std::strcmp(profile, EXPECT_BOARD_PROFILE) == 0,
          "the scanner reads the board profile field back");

    // An extension that isn't valid gives nothing: a wrong check, another version, or one cut off.
    std::vector<uint8_t> bad = descriptor;
    bad[108] ^= 0x01U;
    check(!scannedProfile(bad, 112U, profile), "an extension with a wrong check");
    bad = descriptor;
    bad[72] = 2U;
    const uint32_t check2 = fnv1a(bad.data(), 108U);
    for (int byte = 0; byte < 4; byte++) bad[108 + byte] = (uint8_t)(check2 >> (8 * byte));
    check(!scannedProfile(bad, 112U, profile), "an extension of another version");
    check(!scannedProfile(descriptor, 100U, profile), "an extension cut off by the end of the image");
    return failures == 0 ? 0 : 1;
}

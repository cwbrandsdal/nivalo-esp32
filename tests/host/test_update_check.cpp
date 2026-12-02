// Whether a downloaded update may become the boot target (NivaloUpdateCheck.h), on images scanned as
// a download is: an image whose descriptor extension is there but invalid, of another version or cut
// off is refused on every layout, also one the device couldn't measure, while an image without an
// extension (an SDK's before it) stays a legacy update. A chip-target recipe's image installs only on
// its chip and its measured layout's other slot. Built for an ESP32-S3 chip-target image
// (CMakeLists.txt), whose own descriptor is the template.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "NivaloBuildConfig.h"
#include "NivaloUpdateCheck.h"

namespace
{
int failures = 0;

void check(bool condition, const std::string &what)
{
    if (condition) return;
    std::printf("FAIL %s\n", what.c_str());
    failures++;
}

uint32_t fnv1a(const uint8_t *data, size_t length)
{
    uint32_t hash = 2166136261UL;
    for (size_t index = 0U; index < length; index++) hash = (hash ^ data[index]) * 16777619UL;
    return hash;
}

void reseal(std::vector<uint8_t> &descriptor)
{
    const uint32_t hash = fnv1a(descriptor.data(), 108U);
    for (int byte = 0; byte < 4; byte++) descriptor[108 + byte] = (uint8_t)(hash >> (8 * byte));
}

// The running descriptor and extension, with another board profile field.
std::vector<uint8_t> descriptorFor(const char *profile)
{
    const uint8_t *running = nivaloRunningImageDescriptorBytes();
    std::vector<uint8_t> descriptor(running, running + 112);
    std::memset(descriptor.data() + 76, 0, 32U);
    std::memcpy(descriptor.data() + 76, profile, std::strlen(profile));
    reseal(descriptor);
    return descriptor;
}

// An image as OTA downloads it: other bytes, then the descriptor bytes, then after more bytes unless
// it ends right after them. Scanned in uneven pieces, as a download arrives.
NivaloImageDescriptorScanner scanned(const std::vector<uint8_t> &bytes, bool endsAfter)
{
    std::vector<uint8_t> image(100U, 0x5A);
    image.insert(image.end(), bytes.begin(), bytes.end());
    if (!endsAfter) image.insert(image.end(), 200U, 0xA5);
    NivaloImageDescriptorScanner scanner;
    for (size_t at = 0U; at < image.size(); at += 37U)
        scanner.update(image.data() + at, image.size() - at < 37U ? image.size() - at : 37U);
    return scanner;
}

const NivaloAppPartition App0 = {true, NivaloOtaSubtype0, 0x10000U, 0x1E0000U};
const NivaloAppPartition App1 = {true, NivaloOtaSubtype1, 0x1F0000U, 0x1E0000U};

NivaloUpdateCheck decide(const NivaloImageDescriptorScanner &scanner, const NivaloLayout *measured,
                         const NivaloAppPartition &target, bool *portable = NULL)
{
    char profile[33];
    bool isPortable = false;
    const NivaloUpdateCheck result = nivaloCheckUpdate(scanner, "esp32s3", measured, App0, target, profile, isPortable);
    if (portable != NULL) *portable = isPortable;
    return result;
}
} // namespace

int main()
{
    const NivaloLayout *measured = nivaloPortableLayout();
    bool portable = false;

    // A chip-target recipe's image: its chip, the measured layout's other slot only.
    const NivaloImageDescriptorScanner own = scanned(descriptorFor("esp32s3"), false);
    check(decide(own, measured, App1, &portable) == NIVALO_UPDATE_ALLOWED && portable, "chip-target image on its layout");
    check(decide(own, NULL, App1) == NIVALO_UPDATE_OUTSIDE_LAYOUT, "chip-target image without a measured layout");
    check(decide(own, measured, App0) == NIVALO_UPDATE_OUTSIDE_LAYOUT, "chip-target image into the running slot");
    check(decide(scanned(descriptorFor("esp32c3"), false), measured, App1) == NIVALO_UPDATE_OTHER_CHIP,
          "another chip target's image");

    // An extension that is there but not valid is refused wherever it lands, also where the layout
    // is unknown and a legacy image would be taken.
    std::vector<std::vector<uint8_t>> invalid;
    std::vector<uint8_t> bad = descriptorFor("esp32s3");
    bad[108] ^= 0x01U;
    invalid.push_back(bad); // wrong check
    bad = descriptorFor("esp32s3");
    bad[72] = 2U;
    reseal(bad);
    invalid.push_back(bad); // another version
    invalid.push_back(descriptorFor("ESP32S3")); // a field that isn't a board profile
    const char *names[] = {"a wrong check", "another version", "an invalid board profile field"};
    for (size_t index = 0U; index < invalid.size(); index++)
    {
        const NivaloImageDescriptorScanner scanner = scanned(invalid[index], false);
        check(decide(scanner, NULL, App1) == NIVALO_UPDATE_INVALID_EXTENSION,
              std::string("an extension with ") + names[index] + ", layout unknown");
        check(decide(scanner, measured, App1) == NIVALO_UPDATE_INVALID_EXTENSION,
              std::string("an extension with ") + names[index] + ", layout measured");
    }
    // Cut off by the end of the image: inside the extension, and inside its magic.
    const std::vector<uint8_t> whole = descriptorFor("esp32s3");
    for (size_t keep : {100U, 68U, 64U})
    {
        const std::vector<uint8_t> cut(whole.begin(), whole.begin() + keep);
        check(decide(scanned(cut, true), NULL, App1) == NIVALO_UPDATE_INVALID_EXTENSION,
              "an extension cut off " + std::to_string(keep - 64U) + " bytes after its descriptor");
    }

    // No extension: an image of an SDK before it, a legacy update as before, also at the image's end.
    std::vector<uint8_t> legacy(whole.begin(), whole.begin() + 64);
    check(decide(scanned(legacy, false), NULL, App1, &portable) == NIVALO_UPDATE_ALLOWED && !portable,
          "a legacy image on an unknown layout");
    check(decide(scanned(legacy, false), measured, App0) == NIVALO_UPDATE_OUTSIDE_LAYOUT,
          "a legacy image into the measured layout's running slot");
    legacy.push_back(0x00U);
    legacy.push_back(0x11U);
    check(decide(scanned(legacy, true), NULL, App1) == NIVALO_UPDATE_ALLOWED,
          "a legacy image that ends 2 bytes after its descriptor");
    // A valid extension that names a kit or nothing: legacy too.
    check(decide(scanned(descriptorFor("esp32-s3-devkitc-1"), false), NULL, App1, &portable) == NIVALO_UPDATE_ALLOWED &&
              !portable,
          "a kit image on an unknown layout");
    check(decide(scanned(descriptorFor(""), false), NULL, App1, &portable) == NIVALO_UPDATE_ALLOWED && !portable,
          "an unprofiled image on an unknown layout");

    // Two descriptors: no identity, so nothing to judge it by.
    std::vector<uint8_t> twice = whole;
    twice.insert(twice.end(), 30U, 0x5A);
    twice.insert(twice.end(), whole.begin(), whole.end());
    check(decide(scanned(twice, false), NULL, App1) == NIVALO_UPDATE_INVALID_EXTENSION, "two descriptors");

    return failures == 0 ? 0 : 1;
}

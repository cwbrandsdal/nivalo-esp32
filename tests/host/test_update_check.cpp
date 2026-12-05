// Whether a downloaded update may become the boot target (NivaloUpdateCheck.h), on images scanned as
// a download is: an image whose descriptor extension is there but invalid (a field value v1 doesn't
// define, a board profile the SDK doesn't know), of another version or cut off is refused on every
// layout, also one the device couldn't measure, while an image without an extension (an SDK's before
// it) or one that names a known kit or nothing stays a legacy update. A chip-target recipe's image
// installs only on its chip, not on octal flash, and into its measured layout's other slot. Built for an
// ESP32-S3 chip-target image (CMakeLists.txt), whose own descriptor is the template.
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

// On an ESP32-S3 running from App0, with quad flash unless octalFlash.
NivaloUpdateCheck decide(const NivaloImageDescriptorScanner &scanner, const NivaloLayout *measured,
                         const NivaloAppPartition &target, bool *portable = NULL, bool octalFlash = false)
{
    char profile[33];
    bool isPortable = false;
    const NivaloUpdateCheck result =
        nivaloCheckUpdate(scanner, "esp32s3", octalFlash, measured, App0, target, profile, isPortable);
    if (portable != NULL) *portable = isPortable;
    return result;
}
} // namespace

int main()
{
    const NivaloLayout *measured = nivaloPortableLayout();
    bool portable = false;

    // Nothing is downloaded until the bootloader starts the running image first: otherwise a refused
    // image, or one not yet activated, could start at the next reset (#110). Running App0: selected, it
    // is ready; after a fallback boot (App1 selected but not loading; a factory app or another slot
    // first), the running image is selected again; otadata that can't be read refuses the update.
    const NivaloAppPartition none = {false, 0U, 0U, 0U};
    const NivaloAppPartition factory = {true, 0x00U, 0x10000U, 0x100000U};
    const NivaloAppPartition app2 = {true, (uint8_t)(NivaloOtaSubtype0 + 2U), 0x3D0000U, 0x1E0000U};
    check(nivaloBootSelection(App0, App0) == NIVALO_BOOT_SELECTS_RUNNING, "the running slot selected");
    check(nivaloBootSelection(App1, App0) == NIVALO_BOOT_SELECTS_OTHER, "the other slot selected after a fallback");
    check(nivaloBootSelection(factory, App0) == NIVALO_BOOT_SELECTS_OTHER, "an empty factory app tried first");
    check(nivaloBootSelection(app2, App0) == NIVALO_BOOT_SELECTS_OTHER, "a third slot tried first");
    check(nivaloBootSelection(App0, factory) == NIVALO_BOOT_SELECTS_OTHER, "an empty OTA slot before a factory app");
    check(nivaloBootSelection(factory, factory) == NIVALO_BOOT_SELECTS_RUNNING, "the factory app selected");
    check(nivaloBootSelection(none, App0) == NIVALO_BOOT_UNKNOWN, "otadata that can't be read");
    check(nivaloBootSelection(App0, none) == NIVALO_BOOT_UNKNOWN, "no running partition");

    // A chip-target recipe's image: its chip, the measured layout's other slot only.
    const NivaloImageDescriptorScanner own = scanned(descriptorFor("esp32s3"), false);
    check(decide(own, measured, App1, &portable) == NIVALO_UPDATE_ALLOWED && portable, "chip-target image on its layout");
    check(decide(own, NULL, App1) == NIVALO_UPDATE_OUTSIDE_LAYOUT, "chip-target image without a measured layout");
    check(decide(own, measured, App0) == NIVALO_UPDATE_OUTSIDE_LAYOUT, "chip-target image into the running slot");
    check(decide(scanned(descriptorFor("esp32c3"), false), measured, App1) == NIVALO_UPDATE_OTHER_CHIP,
          "another chip target's image");

    // Octal flash: a chip-target image (DIO) is refused, also where the layout and slot would take it,
    // and another chip's image is still refused as another chip's (#110).
    check(decide(own, measured, App1, &portable, true) == NIVALO_UPDATE_OCTAL_FLASH && portable,
          "chip-target image on octal flash");
    check(decide(own, NULL, App1, NULL, true) == NIVALO_UPDATE_OCTAL_FLASH,
          "chip-target image on octal flash without a measured layout");
    check(decide(scanned(descriptorFor("esp32c3"), false), measured, App1, NULL, true) == NIVALO_UPDATE_OTHER_CHIP,
          "another chip target's image on octal flash");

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
    invalid.push_back(descriptorFor("esp32-s3-devkitc-2")); // a board profile this SDK doesn't know
    // A field value v1 doesn't define: environment 3, kind 2, a reserved byte that isn't 0.
    for (size_t field : {73U, 74U, 75U})
    {
        bad = descriptorFor("esp32-s3-devkitc-1");
        bad[field] = field == 73U ? 3U : field == 74U ? 2U : 1U;
        reseal(bad);
        invalid.push_back(bad);
    }
    const char *names[] = {"a wrong check", "another version", "an invalid board profile field", "an unknown board profile",
                           "an undefined environment", "an undefined kind", "a reserved byte set"};
    for (size_t index = 0U; index < invalid.size(); index++)
    {
        const NivaloImageDescriptorScanner scanner = scanned(invalid[index], false);
        check(decide(scanner, NULL, App1) == NIVALO_UPDATE_INVALID_EXTENSION,
              std::string("an extension with ") + names[index] + ", layout unknown");
        check(decide(scanner, measured, App1) == NIVALO_UPDATE_INVALID_EXTENSION,
              std::string("an extension with ") + names[index] + ", layout measured");
        check(decide(scanner, measured, App1, NULL, true) == NIVALO_UPDATE_INVALID_EXTENSION,
              std::string("an extension with ") + names[index] + ", on octal flash");
    }
    // Cut off by the end of the image: inside the extension, and inside its magic.
    const std::vector<uint8_t> whole = descriptorFor("esp32s3");
    for (size_t keep : {100U, 68U, 65U})
    {
        const std::vector<uint8_t> cut(whole.begin(), whole.begin() + keep);
        check(decide(scanned(cut, true), NULL, App1) == NIVALO_UPDATE_INVALID_EXTENSION,
              "an extension cut off " + std::to_string(keep - 64U) + " bytes after its descriptor");
    }
    // An image that ends right at its descriptor has no extension: a legacy image.
    const std::vector<uint8_t> base(whole.begin(), whole.begin() + 64);
    check(decide(scanned(base, true), NULL, App1, &portable) == NIVALO_UPDATE_ALLOWED && !portable,
          "an image that ends at its descriptor");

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
    // A valid extension that names a kit or nothing: legacy too, whatever its environment and kind.
    for (const char *kit : {"featheresp32", "esp32-s3-devkitc-1", "esp32-c3-devkitm-1"})
        check(decide(scanned(descriptorFor(kit), false), NULL, App1, &portable) == NIVALO_UPDATE_ALLOWED && !portable,
              std::string("a kit image on an unknown layout: ") + kit);
    std::vector<uint8_t> evaluation = descriptorFor("featheresp32");
    evaluation[73] = 1U;
    evaluation[74] = 1U;
    reseal(evaluation);
    check(decide(scanned(evaluation, false), NULL, App1) == NIVALO_UPDATE_ALLOWED,
          "a staging browser evaluation image, which v1 defines");
    check(decide(scanned(descriptorFor(""), false), NULL, App1, &portable) == NIVALO_UPDATE_ALLOWED && !portable,
          "an unprofiled image on an unknown layout");
    // Octal flash refuses only a chip-target image: any other one carries its own build's flash settings.
    check(decide(scanned(base, false), measured, App1, &portable, true) == NIVALO_UPDATE_ALLOWED && !portable,
          "a legacy image on octal flash");
    check(decide(scanned(descriptorFor("esp32-s3-devkitc-1"), false), NULL, App1, &portable, true) ==
                  NIVALO_UPDATE_ALLOWED &&
              !portable,
          "a kit image on octal flash");
    check(decide(scanned(descriptorFor(""), false), NULL, App1, &portable, true) == NIVALO_UPDATE_ALLOWED && !portable,
          "an unprofiled image on octal flash");

    // Two descriptors: no identity, so nothing to judge it by.
    std::vector<uint8_t> twice = whole;
    twice.insert(twice.end(), 30U, 0x5A);
    twice.insert(twice.end(), whole.begin(), whole.end());
    check(decide(scanned(twice, false), NULL, App1) == NIVALO_UPDATE_INVALID_EXTENSION, "two descriptors");

    return failures == 0 ? 0 : 1;
}

#ifndef NIVALO_UPDATE_CHECK_H
#define NIVALO_UPDATE_CHECK_H

// Whether a downloaded update may become the boot target (NivaloDeviceOta.cpp, once ESP-IDF validated
// the image and before the target is recorded), from its descriptor extension (NivaloOtaPolicy.h):
// - an extension that is there but isn't valid, or of a version this SDK doesn't know, refuses the
//   image. Signing checks only the 64-byte descriptor before it, so it is never taken for an image
//   of an SDK before the extension;
// - a chip-target recipe's image (a valid extension naming a chip target) must name this chip's
//   target, is refused on a board with octal flash, and installs only on the layout it was built for,
//   measured at boot, into its other slot (nivaloLayoutAllowsUpdate()). The recipes drive flash in
//   DIO, and nothing in the image or the board's birth says the flash is octal. The bootloader's app
//   rollback only catches an image that resets before Arduino marks it valid, early in its start, so
//   an image that fails there later may take a USB reflash;
// - any other image (no extension: an older SDK's; or a board profile, or none) is a legacy update.
// Before anything is downloaded, nivaloBootSelection() makes sure the bootloader starts the running
// image first, so nothing written to the update slot starts before it is selected. Arduino-free, so
// the host tests run both on any chip, flash and slots.

#include <string.h>

#include "NivaloLayout.h"
#include "NivaloOtaPolicy.h"
#include "NivaloWire.h"

enum NivaloUpdateCheck
{
    NIVALO_UPDATE_ALLOWED,
    NIVALO_UPDATE_INVALID_EXTENSION,
    NIVALO_UPDATE_OTHER_CHIP,
    NIVALO_UPDATE_OCTAL_FLASH,
    NIVALO_UPDATE_OUTSIDE_LAYOUT
};

// The bootloader's first choice at the next reset, before a download is written to the update slot.
// boot is esp_ota_get_boot_partition(), which follows that choice (the active otadata entry, else the
// factory app, else ota_0) and is present false when otadata can't be read; running is the running
// image's partition.
// When boot isn't the running image, the bootloader reached the running one only after its earlier
// choices failed to load (a selected image that no longer loads, an empty factory app or OTA slot),
// and ESP-IDF 4.4.7 leaves otadata as it was (it rewrites it only from its initial contents). An image
// written to one of those slots, a refused one or one not yet activated, would then start at the next
// reset ahead of the running one, without its checks. Where they lie depends on the table, so the
// device selects the running image again first (esp_ota_set_boot_partition(); for a factory app that
// erases otadata). The bootloader then tries it first, whatever the table, and a new image starts only
// once it is selected.
enum NivaloBootSelection
{
    NIVALO_BOOT_SELECTS_RUNNING,
    NIVALO_BOOT_SELECTS_OTHER,
    NIVALO_BOOT_UNKNOWN
};

inline NivaloBootSelection nivaloBootSelection(const NivaloAppPartition &boot, const NivaloAppPartition &running)
{
    if (!boot.present || !running.present) return NIVALO_BOOT_UNKNOWN;
    return boot.subtype == running.subtype && boot.offset == running.offset ? NIVALO_BOOT_SELECTS_RUNNING
                                                                           : NIVALO_BOOT_SELECTS_OTHER;
}

// runningChip: the chip target this firmware was built for (nivaloRunningChipTarget()), or NULL.
// octalFlash: whether this board's flash is octal (nivaloRunningOnOctalFlash()).
// profile: the extension's board profile field when valid, else empty. portable: whether the image is
// a chip-target recipe's, for the check activation repeats.
inline NivaloUpdateCheck nivaloCheckUpdate(const NivaloImageDescriptorScanner &scanner, const char *runningChip,
                                           bool octalFlash, const NivaloLayout *measured,
                                           const NivaloAppPartition &running, const NivaloAppPartition &target,
                                           char (&profile)[33], bool &portable)
{
    portable = false;
    const NivaloDescriptorExtension extension = scanner.extension(profile);
    if (extension == NIVALO_EXTENSION_INVALID) return NIVALO_UPDATE_INVALID_EXTENSION;
    portable = extension == NIVALO_EXTENSION_VALID && nivaloIsChipTarget(profile);
    if (portable && (runningChip == NULL || strcmp(profile, runningChip) != 0)) return NIVALO_UPDATE_OTHER_CHIP;
    if (portable && octalFlash) return NIVALO_UPDATE_OCTAL_FLASH;
    if (!nivaloLayoutAllowsUpdate(measured, portable, running, target)) return NIVALO_UPDATE_OUTSIDE_LAYOUT;
    return NIVALO_UPDATE_ALLOWED;
}

#endif

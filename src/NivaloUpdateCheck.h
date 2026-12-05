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
// Before anything is downloaded, nivaloUpdateSlotIsFree() keeps the download out of the slot the
// bootloader starts next. Arduino-free, so the host tests run both on any chip, flash and slots.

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

// Whether a download may be written to target at all: boot is the partition the bootloader starts
// first at the next reset (esp_ota_get_boot_partition(), which follows the bootloader's choice), and
// present false when otadata can't be read. Normally that is the running slot. It is target when the
// selected image failed to load and the bootloader fell back to the running one: ESP-IDF 4.4.7 leaves
// otadata selecting the failed slot, so whatever is written there, a refused image or one not yet
// activated, would start at the next reset without its checks.
inline bool nivaloUpdateSlotIsFree(const NivaloAppPartition &boot, const NivaloAppPartition &target)
{
    return boot.present && target.present && !(boot.subtype == target.subtype && boot.offset == target.offset);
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

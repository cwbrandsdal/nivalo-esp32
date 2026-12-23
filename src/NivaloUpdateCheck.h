#ifndef NIVALO_UPDATE_CHECK_H
#define NIVALO_UPDATE_CHECK_H

// Whether a downloaded update may become the boot target (NivaloDeviceOta.cpp, once all its bytes are
// in and their digest and identity match, before its first bytes are written and ESP-IDF validates
// it), from its descriptor extension (NivaloOtaPolicy.h):
// - an extension that is there but isn't valid, or of a version this SDK doesn't know, refuses the
//   image. Signing checks only the 64-byte descriptor before it, so it is never taken for an image
//   of an SDK before the extension;
// - a chip-target recipe's image (a valid extension naming a chip target) must name this chip's
//   target, is refused on a board with octal flash, and installs only on the layout it was built for,
//   measured at boot, into its other slot (nivaloLayoutAllowsUpdate()). The recipes drive flash in
//   DIO, and nothing in the image or the board's birth says the flash is octal. The bootloader's app
//   rollback only catches an image that resets before Arduino marks it valid, early in its start, so
//   an image that fails there later may take a USB reflash;
// - any other image (no extension: an older SDK's; or a board profile, or none) is a legacy update;
// - v1.2: a device with updates on trial takes only an image whose descriptor trailer says it handles the
//   trial (section 11.4 step 1). Another image would mark itself valid at its first start, so its boot
//   loader could never go back.
// A refused image never gets its first bytes written (NivaloStagedImage.h), so no bootloader fallback
// starts it. Arduino-free, so the host tests run it on scanned images, for any chip and flash.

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
    NIVALO_UPDATE_OUTSIDE_LAYOUT,
    NIVALO_UPDATE_NO_TRIAL
};

// runningChip: the chip target this firmware was built for (nivaloRunningChipTarget()), or NULL.
// octalFlash: whether this board's flash is octal (nivaloRunningOnOctalFlash()).
// profile: the extension's board profile field when valid, else empty. portable: whether the image is
// a chip-target recipe's, for the check activation repeats. offersTrial: this device offers updates on trial.
inline NivaloUpdateCheck nivaloCheckUpdate(const NivaloImageDescriptorScanner &scanner, const char *runningChip,
                                           bool octalFlash, const NivaloLayout *measured,
                                           const NivaloAppPartition &running, const NivaloAppPartition &target,
                                           char (&profile)[33], bool &portable, bool offersTrial = false)
{
    portable = false;
    const NivaloDescriptorExtension extension = scanner.extension(profile);
    if (extension == NIVALO_EXTENSION_INVALID) return NIVALO_UPDATE_INVALID_EXTENSION;
    portable = extension == NIVALO_EXTENSION_VALID && nivaloIsChipTarget(profile);
    if (portable && (runningChip == NULL || strcmp(profile, runningChip) != 0)) return NIVALO_UPDATE_OTHER_CHIP;
    if (portable && octalFlash) return NIVALO_UPDATE_OCTAL_FLASH;
    if (!nivaloLayoutAllowsUpdate(measured, portable, running, target)) return NIVALO_UPDATE_OUTSIDE_LAYOUT;
    if (offersTrial && !scanner.handlesTrial()) return NIVALO_UPDATE_NO_TRIAL;
    return NIVALO_UPDATE_ALLOWED;
}

#endif

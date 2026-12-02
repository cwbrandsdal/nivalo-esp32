#ifndef NIVALO_CHIP_H
#define NIVALO_CHIP_H

// What the device runs on, as the birth (firmware.chipTarget, firmware.layoutId) and the USB info
// query report it: the chip target the image was built for, and the flash layout measured from the
// installed partition table (NivaloLayout.h), read once per boot.

#include <esp_partition.h>

#include "NivaloLayout.h"

// The image's chip target (esp32, esp32s2, esp32s3 or esp32c3), which is the chip it runs on: the ROM
// and the bootloader refuse an image for another chip ID.
const char *nivaloRunningChipTarget();

// The layout the device runs on (nivaloMeasuredLayout()): the SHA-256 of the 0xc00 bytes of flash at
// 0x8000, the running partition and the next update partition. NULL when the table can't be read,
// isn't a known layout, or the partitions aren't its OTA slots.
const NivaloLayout *nivaloRunningLayout();

// An ESP-IDF partition as NivaloLayout.h compares it; present false for NULL.
NivaloAppPartition nivaloAppPartition(const esp_partition_t *partition);

#endif

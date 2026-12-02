#ifndef NIVALO_LAYOUT_H
#define NIVALO_LAYOUT_H

// The flash layout the device runs on (docs/board-packs.md, "Chip packs"), measured once at boot and
// reported in the birth (firmware.layoutId). A layout is a whole partition table, identified by the
// SHA-256 of its 0xc00 bytes at 0x8000 (the ESP-IDF MD5 entry and the erased padding included): what
// USB installed, since OTA never changes it. The device reports a layout only when the table is a
// known one and it runs from, and would update into, that layout's two OTA slots; anything else (a
// table it can't read, another layout, an odd running partition) reports none, and the platform then
// offers no layout-bound update.
//
// Arduino-free: the host tests run it on the committed chip packs' tables.

#include <stddef.h>
#include <stdint.h>

static const uint32_t NivaloPartitionTableOffset = 0x8000U;
static const size_t NivaloPartitionTableBytes = 0xC00U;
// ESP-IDF's application subtypes ota_0 and ota_1.
static const uint8_t NivaloOtaSubtype0 = 0x10U;
static const uint8_t NivaloOtaSubtype1 = 0x11U;

struct NivaloLayoutSlot
{
    uint32_t offset;
    uint32_t size;
};

struct NivaloLayout
{
    // 1-32 bytes of lowercase letters, digits and inner hyphens (nivalo-protocol, firmware.layoutId).
    const char *id;
    uint8_t tableSha256[32];
    // ota_0 and ota_1.
    NivaloLayoutSlot slots[2];
};

// An application partition as ESP-IDF reports it (esp_ota_get_running_partition(),
// esp_ota_get_next_update_partition()); present false for none.
struct NivaloAppPartition
{
    bool present;
    uint8_t subtype;
    uint32_t offset;
    uint32_t size;
};

// The known layout whose table has this SHA-256, or NULL.
const NivaloLayout *nivaloLayoutForTable(const uint8_t tableSha256[32]);

// The layout the device runs on: the known layout of tableSha256 when running is one of its OTA
// slots and next is the other (each with its own subtype, offset and size), else NULL.
const NivaloLayout *nivaloMeasuredLayout(const uint8_t tableSha256[32], const NivaloAppPartition &running,
                                         const NivaloAppPartition &next);

// Before an update is selected: the slot it was written to is layout's other slot, not running.
// Without a layout (an older table) nothing more is required than before.
bool nivaloLayoutAllowsTarget(const NivaloLayout *layout, const NivaloAppPartition &running,
                              const NivaloAppPartition &target);

// The first bytes of an application image are an Espressif image header for chipId (its chip ID at
// bytes 12-13). ESP-IDF validates the whole image again before it is selected; this refuses an
// image for another chip before anything else is spent on it.
bool nivaloImageHeaderForChip(const uint8_t *header, size_t length, uint16_t chipId);

#endif

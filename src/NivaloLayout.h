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

// The layout the chip-target recipes install (min4m-v1), the one a portable image is built for.
const NivaloLayout *nivaloPortableLayout();

// Whether an update may be written to, and selected in, target. A portable candidate (an image of a
// chip-target recipe: its descriptor extension names a chip target) needs a positive match: the layout
// measured at boot is the portable one, and target is its other OTA slot. No measured layout (a table
// that couldn't be read, an unknown one, partitions that aren't its slots) refuses it. Any other
// candidate is a legacy update (a board pack's image): allowed as before without a measured layout,
// and kept to the layout's other slot with one.
bool nivaloLayoutAllowsUpdate(const NivaloLayout *measured, bool portableCandidate, const NivaloAppPartition &running,
                              const NivaloAppPartition &target);

// A boot loader proven on a board to go back to the previous program when a new one restarts unconfirmed
// (ESP-IDF app rollback; protocol v1.2 section 11.5): a device offers updates on trial only on one of these. It is
// identified by the SHA-256 of its bytes after the 24-byte image header and before the 32-byte digest appended
// to the image, which a flasher may rewrite with the header's flash settings.
static const size_t NivaloLoaderHeaderBytes = 24U;
static const size_t NivaloLoaderDigestBytes = 32U;
struct NivaloLoader
{
    const char *chipTarget;
    // Where it starts in flash (0x0 or 0x1000) and its whole length.
    uint32_t offset;
    uint32_t length;
    uint8_t bodySha256[32];
    // The board pack that installs it (board-packs/<pack>/bootloader.bin).
    const char *pack;
};
size_t nivaloRollbackLoaderCount();
const NivaloLoader &nivaloRollbackLoader(size_t index);

// The first bytes of an application image are an Espressif image header for chipId (its chip ID at
// bytes 12-13). ESP-IDF validates the whole image again before it is selected; this refuses an
// image for another chip before anything else is spent on it.
bool nivaloImageHeaderForChip(const uint8_t *header, size_t length, uint16_t chipId);

#endif

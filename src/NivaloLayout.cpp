#include "NivaloLayout.h"

#include <string.h>

namespace
{
// The layouts the SDK knows. min4m-v1: the pinned core's min_spiffs.csv (framework-arduinoespressif32
// 3.20017.241212, tools/partitions) as its build rule writes it, the same bytes on every chip: nvs,
// otadata, two 0x1e0000-byte OTA slots, a 128 KiB SPIFFS and coredump in 4 MiB. Every chip target's
// pack installs it (board-packs/<target>-min4m-r1/partitions.bin), and so did featheresp32-r2 and
// esp32-c3-devkitm-1-r2, whose devices report it too.
const NivaloLayout Layouts[] = {
    {"min4m-v1",
     {0x0a, 0x8b, 0x57, 0x20, 0xe7, 0xb7, 0x7f, 0xf1, 0x1f, 0x14, 0x62, 0x45, 0x8c, 0x3a, 0x50, 0x9d,
      0xee, 0x79, 0x22, 0x4e, 0x52, 0x79, 0x89, 0x8f, 0x26, 0xd6, 0xa2, 0xe3, 0xae, 0x05, 0x17, 0xb7},
     {{0x10000U, 0x1E0000U}, {0x1F0000U, 0x1E0000U}}},
};

bool isSlot(const NivaloAppPartition &partition, const NivaloLayout &layout, size_t slot)
{
    const uint8_t subtype = slot == 0U ? NivaloOtaSubtype0 : NivaloOtaSubtype1;
    return partition.present && partition.subtype == subtype && partition.offset == layout.slots[slot].offset &&
           partition.size == layout.slots[slot].size;
}

// The index of the layout's slot partition is, or 2 for none.
size_t slotOf(const NivaloAppPartition &partition, const NivaloLayout &layout)
{
    return isSlot(partition, layout, 0U) ? 0U : isSlot(partition, layout, 1U) ? 1U : 2U;
}
} // namespace

const NivaloLayout *nivaloLayoutForTable(const uint8_t tableSha256[32])
{
    if (tableSha256 == NULL) return NULL;
    for (size_t index = 0U; index < sizeof(Layouts) / sizeof(Layouts[0]); ++index)
        if (memcmp(Layouts[index].tableSha256, tableSha256, sizeof(Layouts[index].tableSha256)) == 0) return &Layouts[index];
    return NULL;
}

const NivaloLayout *nivaloMeasuredLayout(const uint8_t tableSha256[32], const NivaloAppPartition &running,
                                         const NivaloAppPartition &next)
{
    const NivaloLayout *layout = nivaloLayoutForTable(tableSha256);
    if (layout == NULL) return NULL;
    const size_t runningSlot = slotOf(running, *layout);
    const size_t nextSlot = slotOf(next, *layout);
    return runningSlot < 2U && nextSlot < 2U && runningSlot != nextSlot ? layout : NULL;
}

const NivaloLayout *nivaloPortableLayout() { return &Layouts[0]; }

bool nivaloLayoutAllowsUpdate(const NivaloLayout *measured, bool portableCandidate, const NivaloAppPartition &running,
                              const NivaloAppPartition &target)
{
    if (measured == NULL) return !portableCandidate;
    if (portableCandidate && measured != nivaloPortableLayout()) return false;
    const size_t runningSlot = slotOf(running, *measured);
    const size_t targetSlot = slotOf(target, *measured);
    return runningSlot < 2U && targetSlot < 2U && runningSlot != targetSlot;
}

bool nivaloImageHeaderForChip(const uint8_t *header, size_t length, uint16_t chipId)
{
    return header != NULL && length >= 16U && header[0] == 0xE9U &&
           (uint16_t)(header[12] | ((uint16_t)header[13] << 8)) == chipId;
}

namespace
{
// Proven on the bench: the S3 chip pack's (Arduino-ESP32 2.0.17's loader) goes back by itself. The ESP32's, the
// S2's and the C3's join once a board shows the same.
const NivaloLoader RollbackLoaders[] = {
    {"esp32s3", 0x0U, 14032U,
     {0x3a, 0x9f, 0xf8, 0xb7, 0x29, 0x1f, 0x71, 0xb5, 0x46, 0x60, 0x2d, 0x70, 0x91, 0xa9, 0x72, 0x01,
      0x9e, 0x19, 0x37, 0x43, 0xa2, 0x44, 0x51, 0xcb, 0x4a, 0x23, 0x37, 0x8d, 0xba, 0xea, 0xb4, 0x0b},
     "esp32s3-min4m-r1"},
};
} // namespace

size_t nivaloRollbackLoaderCount()
{
    return sizeof(RollbackLoaders) / sizeof(RollbackLoaders[0]);
}

const NivaloLoader &nivaloRollbackLoader(size_t index)
{
    return RollbackLoaders[index < nivaloRollbackLoaderCount() ? index : 0U];
}

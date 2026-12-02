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

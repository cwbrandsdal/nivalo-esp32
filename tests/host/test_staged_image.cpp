// How an OTA download is written into its slot (NivaloStagedImage.h): until release(), the slot's first
// 32 bytes, with the image header's magic byte, stay erased, so a refused or cut-off download leaves
// nothing the bootloader could start (#110). Every write is whole 32-byte blocks at 32-byte offsets
// (an encrypted original ESP32 row), each written once, and after release() the slot holds the image
// exactly.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "NivaloStagedImage.h"

namespace
{
int failures = 0;

void check(bool condition, const std::string &what)
{
    if (condition) return;
    std::printf("FAIL %s\n", what.c_str());
    failures++;
}

struct Slot
{
    std::vector<uint8_t> bytes = std::vector<uint8_t>(4096U, 0xFFU);
    std::vector<bool> written = std::vector<bool>(4096U, false);
    bool misaligned = false;
    bool rewritten = false;
    int writes = 0;
    int failAt = -1; // the write (counted from 0) that fails, or none
};

bool writeSlot(void *context, uint32_t offset, const uint8_t *data, size_t size)
{
    Slot &slot = *static_cast<Slot *>(context);
    if (slot.writes++ == slot.failAt) return false;
    if (offset % 32U != 0U || size % 32U != 0U || size == 0U) slot.misaligned = true;
    if (offset + size > slot.bytes.size()) return false;
    for (size_t index = 0U; index < size; index++)
    {
        if (slot.written[offset + index]) slot.rewritten = true;
        slot.written[offset + index] = true;
        slot.bytes[offset + index] = data[index];
    }
    return true;
}

std::vector<uint8_t> imageOf(size_t length)
{
    std::vector<uint8_t> image(length);
    for (size_t index = 0U; index < length; index++) image[index] = (uint8_t)(index * 7U + 1U);
    image[0] = 0xE9U; // the image header's magic byte
    return image;
}

bool erased(const Slot &slot, size_t from, size_t to)
{
    for (size_t index = from; index < to; index++)
        if (slot.written[index] || slot.bytes[index] != 0xFFU) return false;
    return true;
}

// Writes length bytes in pieces of these sizes (cycled), then checks the slot before and after release().
void stage(size_t length, const std::vector<size_t> &pieces, const std::string &name)
{
    const std::vector<uint8_t> image = imageOf(length);
    Slot slot;
    NivaloStagedImageWriter writer(writeSlot, &slot);
    size_t at = 0U;
    for (size_t piece = 0U; at < length; piece++)
    {
        const size_t size = std::min(pieces[piece % pieces.size()], length - at);
        check(writer.append(image.data() + at, size), name + ": append");
        at += size;
    }
    check(writer.finish(), name + ": finish");
    const size_t padded = (length + 31U) / 32U * 32U;
    check(erased(slot, 0U, 32U), name + ": the first block stays erased until release");
    bool rest = true;
    for (size_t index = 32U; index < length; index++) rest = rest && slot.bytes[index] == image[index];
    check(rest, name + ": the rest is written");
    bool padding = true;
    for (size_t index = std::max(length, (size_t)32U); index < padded; index++)
        padding = padding && slot.written[index] && slot.bytes[index] == 0xFFU;
    check(padding, name + ": a last partial block is padded with 0xFF");
    check(erased(slot, std::max(padded, (size_t)32U), slot.bytes.size()), name + ": nothing past the image");
    check(writer.release(), name + ": release");
    bool whole = true;
    for (size_t index = 0U; index < length; index++) whole = whole && slot.bytes[index] == image[index];
    check(whole, name + ": after release the slot holds the image");
    check(!slot.misaligned, name + ": whole 32-byte blocks at 32-byte offsets");
    check(!slot.rewritten, name + ": every byte written once");
}
} // namespace

int main()
{
    stage(1000U, {1U, 3U, 15U, 16U, 17U, 37U, 200U}, "uneven pieces");
    stage(1024U, {512U}, "whole blocks");
    stage(1024U, {32U}, "one block at a time");
    stage(1024U, {16U}, "half blocks");
    stage(72U, {72U}, "one piece");
    stage(8U, {3U}, "an image shorter than a block");
    stage(32U, {32U}, "an image of one block");

    // Nothing held: nothing to release.
    Slot empty;
    NivaloStagedImageWriter nothing(writeSlot, &empty);
    check(nothing.finish() && !nothing.release() && empty.writes == 0, "release before any byte");

    // A failed write fails the append that needed it; the first block is still not written.
    Slot failing;
    failing.failAt = 1;
    NivaloStagedImageWriter writer(writeSlot, &failing);
    const std::vector<uint8_t> image = imageOf(256U);
    check(writer.append(image.data(), 64U), "the first write succeeds");
    check(!writer.append(image.data() + 64U, 64U), "the second write fails");
    check(erased(failing, 0U, 32U), "a failed download leaves the first block erased");

    return failures == 0 ? 0 : 1;
}

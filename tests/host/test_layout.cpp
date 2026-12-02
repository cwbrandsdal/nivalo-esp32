// The flash layout the device reports and updates within (NivaloLayout.h): the SDK recognises the
// table every chip pack installs (its whole 0xc00 bytes) and nothing else, reports the layout only
// when it runs from one of its OTA slots and would update into the other, and never takes an update
// into a slot outside it or an image for another chip.

#include "NivaloLayout.h"

#include <mbedtls/sha256.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace
{
void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

std::vector<uint8_t> readPackFile(const std::string &pack, const char *file)
{
    std::ifstream in(std::string(NIVALO_BOARD_PACKS_DIR) + "/" + pack + "/" + file, std::ios::binary);
    require(in.good(), "test setup: can't read " + pack + "/" + file);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void digestOf(const std::vector<uint8_t> &table, uint8_t digest[32])
{
    require(mbedtls_sha256_ret(table.data(), table.size(), digest, 0) == 0, "test setup: SHA-256");
}

const NivaloAppPartition App0 = {true, NivaloOtaSubtype0, 0x10000U, 0x1E0000U};
const NivaloAppPartition App1 = {true, NivaloOtaSubtype1, 0x1F0000U, 0x1E0000U};

void everyChipPackTableIsMin4m()
{
    for (const char *pack : {"esp32-min4m-r1", "esp32s2-min4m-r1", "esp32s3-min4m-r1", "esp32c3-min4m-r1",
                             "featheresp32-r2", "esp32-c3-devkitm-1-r2"})
    {
        const std::vector<uint8_t> table = readPackFile(pack, "partitions.bin");
        require(table.size() == NivaloPartitionTableBytes, std::string(pack) + ": not a whole 0xc00-byte table");
        uint8_t digest[32];
        digestOf(table, digest);
        const NivaloLayout *layout = nivaloLayoutForTable(digest);
        require(layout != NULL && std::string(layout->id) == "min4m-v1", std::string(pack) + ": its table isn't min4m-v1");
        require(nivaloMeasuredLayout(digest, App0, App1) == layout && nivaloMeasuredLayout(digest, App1, App0) == layout,
                std::string(pack) + ": running from either slot doesn't report the layout");
    }
}

void otherTablesAreNoLayout()
{
    // default.csv (the 4 MiB kits' r1) and the S3 kit's 8 MiB table: older layouts, reported as none.
    for (const char *pack : {"featheresp32-r1", "esp32-c3-devkitm-1-r1", "esp32-s3-devkitc-1-r1"})
    {
        uint8_t digest[32];
        digestOf(readPackFile(pack, "partitions.bin"), digest);
        require(nivaloLayoutForTable(digest) == NULL && nivaloMeasuredLayout(digest, App0, App1) == NULL,
                std::string(pack) + ": an older table was taken for a known layout");
    }
    // One byte changed anywhere in the 0xc00 bytes, padding included, is another table.
    const std::vector<uint8_t> table = readPackFile("esp32-min4m-r1", "partitions.bin");
    for (size_t at : {(size_t)0U, (size_t)0x40U, (size_t)0x100U, NivaloPartitionTableBytes - 1U})
    {
        std::vector<uint8_t> changed = table;
        changed[at] ^= 0x01U;
        uint8_t digest[32];
        digestOf(changed, digest);
        require(nivaloLayoutForTable(digest) == NULL, "a table with byte " + std::to_string(at) + " changed is min4m-v1");
    }
    // Only the populated part, or a whole 4 KiB sector, hashes to something else.
    std::vector<uint8_t> sector = table;
    sector.resize(0x1000U, 0xFFU);
    uint8_t digest[32];
    digestOf(sector, digest);
    require(nivaloLayoutForTable(digest) == NULL, "a whole sector's digest was taken for the table's");
    require(nivaloLayoutForTable(NULL) == NULL, "no digest");
}

void partitionsMustBeTheLayoutsSlots()
{
    uint8_t digest[32];
    digestOf(readPackFile("esp32-min4m-r1", "partitions.bin"), digest);
    const NivaloAppPartition none = {false, 0U, 0U, 0U};
    NivaloAppPartition factory = App0;
    factory.subtype = 0x00U;
    NivaloAppPartition shifted = App1;
    shifted.offset += 0x1000U;
    NivaloAppPartition smaller = App1;
    smaller.size -= 0x1000U;
    NivaloAppPartition swappedSubtype = App1;
    swappedSubtype.subtype = NivaloOtaSubtype0;
    const struct
    {
        NivaloAppPartition running, next;
        const char *what;
    } cases[] = {
        {App0, none, "no next update partition"},
        {none, App1, "no running partition"},
        {App0, App0, "next is the running slot"},
        {factory, App1, "running from a factory partition"},
        {App0, shifted, "next slot at another offset"},
        {App0, smaller, "next slot of another size"},
        {App0, swappedSubtype, "next slot with the other subtype"},
    };
    for (const auto &item : cases)
        require(nivaloMeasuredLayout(digest, item.running, item.next) == NULL,
                std::string("reported a layout with ") + item.what);
}

void updatesStayInTheLayout()
{
    uint8_t digest[32];
    digestOf(readPackFile("esp32-min4m-r1", "partitions.bin"), digest);
    const NivaloLayout *layout = nivaloLayoutForTable(digest);
    require(layout == nivaloPortableLayout(), "test setup: min4m-v1 isn't the portable layout");
    NivaloAppPartition elsewhere = App1;
    elsewhere.offset = 0x150000U;
    elsewhere.size = 0x140000U;
    for (bool portable : {true, false})
    {
        const std::string kind = portable ? "a chip-target image" : "a legacy image";
        require(nivaloLayoutAllowsUpdate(layout, portable, App0, App1) && nivaloLayoutAllowsUpdate(layout, portable, App1, App0),
                kind + ": an update into the layout's other slot was refused");
        require(!nivaloLayoutAllowsUpdate(layout, portable, App0, App0), kind + ": an update into the running slot was allowed");
        require(!nivaloLayoutAllowsUpdate(layout, portable, App0, elsewhere), kind + ": an update outside the layout was allowed");
    }
    // No measured layout: the table couldn't be read, isn't known (an r1 board), or the partitions
    // aren't its slots. A chip-target image needs a positive match and is refused; a legacy one
    // updates as before.
    uint8_t r1[32];
    digestOf(readPackFile("featheresp32-r1", "partitions.bin"), r1);
    NivaloAppPartition shifted = App1;
    shifted.offset += 0x1000U;
    const NivaloLayout *unmeasured[] = {NULL, nivaloMeasuredLayout(r1, App0, elsewhere),
                                        nivaloMeasuredLayout(digest, App0, shifted)};
    for (const NivaloLayout *measured : unmeasured)
    {
        require(measured == NULL, "test setup: a layout was measured");
        require(!nivaloLayoutAllowsUpdate(measured, true, App0, App1), "a chip-target image was allowed without a measured layout");
        require(nivaloLayoutAllowsUpdate(measured, false, App0, elsewhere), "a legacy update was refused on an older layout");
    }
}
void imagesForTheChip()
{
    uint8_t header[16] = {0xE9, 0x06, 0x02, 0x20, 0, 0, 0, 0, 0xEE, 0, 0, 0, 0x09, 0x00, 0, 0};
    require(nivaloImageHeaderForChip(header, sizeof(header), 0x0009U), "an S3 image was refused on the S3");
    for (uint16_t other : {(uint16_t)0x0000U, (uint16_t)0x0002U, (uint16_t)0x0005U})
        require(!nivaloImageHeaderForChip(header, sizeof(header), other), "an S3 image was taken for another chip");
    header[0] = 0xE8;
    require(!nivaloImageHeaderForChip(header, sizeof(header), 0x0009U), "a header without the image magic");
    header[0] = 0xE9;
    require(!nivaloImageHeaderForChip(header, 15U, 0x0009U) && !nivaloImageHeaderForChip(NULL, 16U, 0x0009U),
            "a short or missing header");
}
} // namespace

int main()
{
    everyChipPackTableIsMin4m();
    otherTablesAreNoLayout();
    partitionsMustBeTheLayoutsSlots();
    updatesStayInTheLayout();
    imagesForTheChip();
    std::cout << "layout: min4m-v1 is exactly the chip packs' 0xc00-byte table on its two OTA slots; updates stay in "
                 "it; images for another chip are refused\n";
    return 0;
}

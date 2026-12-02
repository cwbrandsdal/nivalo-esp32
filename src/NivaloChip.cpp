#include "NivaloChip.h"

#include <esp_chip_info.h>
#include <esp_flash.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include <new>
#include <sdkconfig.h>

#include "NivaloBoard.h"

namespace
{
// esp_chip_info()'s model for the chip this image was built for.
#if defined(CONFIG_IDF_TARGET_ESP32)
const esp_chip_model_t BuiltFor = CHIP_ESP32;
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
const esp_chip_model_t BuiltFor = CHIP_ESP32S2;
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
const esp_chip_model_t BuiltFor = CHIP_ESP32S3;
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
const esp_chip_model_t BuiltFor = CHIP_ESP32C3;
#endif

const NivaloLayout *measureLayout()
{
    // 3 KiB from the heap, not the caller's stack.
    uint8_t *table = new (std::nothrow) uint8_t[NivaloPartitionTableBytes];
    if (table == NULL) return NULL;
    uint8_t digest[32] = {0};
    const bool read = esp_flash_read(NULL, table, NivaloPartitionTableOffset, NivaloPartitionTableBytes) == ESP_OK &&
                      mbedtls_sha256_ret(table, NivaloPartitionTableBytes, digest, 0) == 0;
    delete[] table;
    if (!read) return NULL;
    return nivaloMeasuredLayout(digest, nivaloAppPartition(esp_ota_get_running_partition()),
                                nivaloAppPartition(esp_ota_get_next_update_partition(NULL)));
}
} // namespace

NivaloAppPartition nivaloAppPartition(const esp_partition_t *partition)
{
    NivaloAppPartition app = {false, 0U, 0U, 0U};
    if (partition == NULL || partition->type != ESP_PARTITION_TYPE_APP) return app;
    app.present = true;
    app.subtype = (uint8_t)partition->subtype;
    app.offset = partition->address;
    app.size = partition->size;
    return app;
}

const char *nivaloRunningChipTarget()
{
    esp_chip_info_t info;
    esp_chip_info(&info);
    return info.model == BuiltFor ? NIVALO_CHIP_TARGET : NULL;
}

const NivaloLayout *nivaloRunningLayout()
{
    // Once per boot: the table and the partitions don't change while the image runs. A failed read is
    // not retried; the next boot measures again.
    static bool measured = false;
    static const NivaloLayout *layout = NULL;
    if (!measured)
    {
        layout = measureLayout();
        measured = true;
    }
    return layout;
}

#include "NivaloNvsText.h"

#include <string.h>

#include <new>

namespace
{
struct RecordRead
{
    const char *tombstone;
    NivaloNvsRecordParser parse;
    void *context;
    bool tombstoned;
    bool parsed;
};

bool readRecord(const char *text, size_t length, void *context)
{
    RecordRead &record = *static_cast<RecordRead *>(context);
    record.tombstoned = record.tombstone != NULL && length == strlen(record.tombstone) &&
                        memcmp(text, record.tombstone, length) == 0;
    record.parsed = !record.tombstoned && record.parse(text, length, record.context);
    return true;
}
} // namespace

NivaloStoreRead nivaloReadNvsText(nvs_handle_t handle, const char *key, NivaloNvsTextSink sink, void *context)
{
    size_t length = 0U;
    const esp_err_t lookup = nvs_get_str(handle, key, NULL, &length);
    if (lookup == ESP_ERR_NVS_NOT_FOUND)
    {
        return NIVALO_STORE_MISSING;
    }
    NivaloStoreRead result = NIVALO_STORE_UNREADABLE;
    if (lookup == ESP_OK && length > 0U)
    {
        char *buffer = new (std::nothrow) char[length];
        if (buffer != NULL)
        {
            size_t read = length;
            if (nvs_get_str(handle, key, buffer, &read) == ESP_OK && read == length && buffer[length - 1U] == '\0' &&
                memchr(buffer, '\0', length - 1U) == NULL)
            {
                result = sink(buffer, length - 1U, context) ? NIVALO_STORE_OK : NIVALO_STORE_UNREADABLE;
            }
            volatile char *wipe = buffer;
            for (size_t index = 0U; index < length; ++index)
            {
                wipe[index] = '\0';
            }
            delete[] buffer;
        }
    }
    return result;
}

NivaloStoreRead nivaloReadNvsTextIn(const char *space, const char *key, NivaloNvsTextSink sink, void *context)
{
    nvs_handle_t handle = 0;
    const esp_err_t opened = nvs_open(space, NVS_READONLY, &handle);
    if (opened != ESP_OK)
    {
        return opened == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
    }
    const NivaloStoreRead result = nivaloReadNvsText(handle, key, sink, context);
    nvs_close(handle);
    return result;
}

NivaloStoreRead nivaloLoadNvsRecord(nvs_handle_t handle, const char *key, const char *tombstone,
                                    NivaloNvsRecordParser parse, void *context)
{
    RecordRead record = {tombstone, parse, context, false, false};
    const NivaloStoreRead read = nivaloReadNvsText(handle, key, readRecord, &record);
    if (read != NIVALO_STORE_OK)
    {
        return read;
    }
    if (record.tombstoned)
    {
        return NIVALO_STORE_MISSING;
    }
    return record.parsed ? NIVALO_STORE_OK : NIVALO_STORE_CORRUPT;
}

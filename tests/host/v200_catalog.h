// The capability catalog record as library 2.0.0 (nivalo-esp32 a3945c0) reads it: the oracle for the way back from
// 2.0.1 (#186), a board that runs a 2.0.0 sketch again after an update or over USB.
//
// GENERATED from `git show a3945c0:src/NivaloCatalog.h`, `src/NivaloCatalog.cpp` and `src/NivaloDeviceStore.cpp`
// (the line ranges named below) and not edited: the code between the markers is 2.0.0's, byte for byte. Around it:
// the namespace, and a store with only what its loadCatalog() needs, on the tests' stand-in for NVS.
#ifndef NIVALO_HOST_V200_CATALOG_H
#define NIVALO_HOST_V200_CATALOG_H

#include <nvs.h>
#include <new>
#include <string.h>
#include <type_traits>

#include "NivaloCatalog.h"
#include "NivaloDeviceStore.h"
#include "NivaloJournal.h"

namespace v200
{
// ---- a3945c0:src/NivaloDeviceStore.cpp, lines 38-38 ----
const char CatalogKey[] = "catalog";
// ---- end ----

// ---- a3945c0:src/NivaloCatalog.h, lines 44-70 ----
// Variables and functions; settings have their own budget below.
static const size_t NivaloCatalogMaxLive = 20U;
static const size_t NivaloCatalogMaxRetired = 16U;
static const size_t NivaloCatalogBlobBytes = 2560U;
static const uint32_t NivaloCatalogMaxRevision = 2147483647UL;
static const size_t NivaloCatalogMaxSettings = 16U;
static const size_t NivaloCatalogMaxRetiredSettings = 16U;
static const size_t NivaloCatalogSettingsBlobBytes = 3U + 36U + 2U + 32U * 25U + 4U;

struct NivaloCatalogName
{
    uint8_t kind = NIVALO_KIND_VARIABLE;
    char name[65] = {0};
};

// Every member defaults to zero (the planner and the decoder clear one with memset).
struct NivaloCatalogState
{
    // The device ID of the identity the record belongs to; empty in a record from before v1.2.
    char owner[37] = {0};
    uint32_t revision = 0U;
    uint8_t digest[32] = {0};
    uint8_t liveCount = 0U;
    NivaloCatalogName live[NivaloCatalogMaxLive];
    uint8_t retiredCount = 0U;
    NivaloCatalogName retired[NivaloCatalogMaxRetired];
};
// ---- end ----

// ---- a3945c0:src/NivaloCatalog.cpp, lines 481-614 ----
size_t nivaloEncodeCatalog(const NivaloCatalogState &state, uint8_t *output, size_t capacity)
{
    if (output == NULL || state.liveCount > NivaloCatalogMaxLive || state.retiredCount > NivaloCatalogMaxRetired)
    {
        return 0U;
    }
    size_t length = 0U;
    bool failed = false;
    auto put = [&](uint8_t value) {
        if (length >= capacity)
        {
            failed = true;
            return;
        }
        output[length++] = value;
    };
    auto putName = [&](const NivaloCatalogName &entry) {
        const size_t nameLength = strnlen(entry.name, 64U);
        put(entry.kind);
        put((uint8_t)nameLength);
        for (size_t i = 0U; i < nameLength; i++)
        {
            put((uint8_t)entry.name[i]);
        }
    };
    // Version 2 names its identity after the header (36 zero bytes when it has none); version 1 didn't.
    put('N');
    put('C');
    put(2U);
    const size_t ownerLength = strnlen(state.owner, 36U);
    for (size_t i = 0U; i < 36U; i++)
    {
        put(i < ownerLength ? (uint8_t)state.owner[i] : 0U);
    }
    for (int i = 0; i < 4; i++)
    {
        put((uint8_t)(state.revision >> (8 * i)));
    }
    for (size_t i = 0U; i < sizeof(state.digest); i++)
    {
        put(state.digest[i]);
    }
    put(state.liveCount);
    for (size_t i = 0U; i < state.liveCount; i++)
    {
        putName(state.live[i]);
    }
    put(state.retiredCount);
    for (size_t i = 0U; i < state.retiredCount; i++)
    {
        putName(state.retired[i]);
    }
    const uint32_t crc = nivaloCrc32(output, failed ? 0U : length);
    for (int i = 0; i < 4; i++)
    {
        put((uint8_t)(crc >> (8 * i)));
    }
    return failed ? 0U : length;
}

bool nivaloDecodeCatalog(const uint8_t *data, size_t length, NivaloCatalogState *state)
{
    if (data == NULL || state == NULL || length < 3U + 4U + 32U + 2U + 4U || data[0] != 'N' || data[1] != 'C' ||
        (data[2] != 1U && data[2] != 2U) || (data[2] == 2U && length < 3U + 36U + 4U + 32U + 2U + 4U))
    {
        return false;
    }
    const uint32_t stored = (uint32_t)data[length - 4U] | ((uint32_t)data[length - 3U] << 8U) |
                            ((uint32_t)data[length - 2U] << 16U) | ((uint32_t)data[length - 1U] << 24U);
    if (stored != nivaloCrc32(data, length - 4U))
    {
        return false;
    }
    const size_t end = length - 4U;
    size_t position = 3U;
    // Decoded in place, so the caller's object is the only copy; on false it holds no catalog.
    NivaloCatalogState &decoded = *state;
    memset(static_cast<void *>(&decoded), 0, sizeof(decoded));
    if (data[2] == 2U)
    {
        memcpy(decoded.owner, data + position, 36U);
        decoded.owner[36] = '\0';
        position += 36U;
        if (decoded.owner[0] != '\0' && !nivaloIsUuid(decoded.owner))
        {
            return false;
        }
    }
    for (int i = 0; i < 4; i++)
    {
        decoded.revision |= (uint32_t)data[position++] << (8 * i);
    }
    memcpy(decoded.digest, data + position, sizeof(decoded.digest));
    position += sizeof(decoded.digest);
    auto readNames = [&](NivaloCatalogName *names, uint8_t *count, size_t maximum) -> bool {
        if (position >= end)
        {
            return false;
        }
        *count = data[position++];
        if (*count > maximum)
        {
            return false;
        }
        for (size_t i = 0U; i < *count; i++)
        {
            if (end - position < 2U)
            {
                return false;
            }
            names[i].kind = data[position++];
            const size_t nameLength = data[position++];
            if (names[i].kind > NIVALO_KIND_FUNCTION || nameLength == 0U || nameLength > 64U || end - position < nameLength)
            {
                return false;
            }
            memcpy(names[i].name, data + position, nameLength);
            names[i].name[nameLength] = '\0';
            position += nameLength;
            if (!nivaloIsName(names[i].name))
            {
                return false;
            }
        }
        return true;
    };
    if (!readNames(decoded.live, &decoded.liveCount, NivaloCatalogMaxLive) ||
        !readNames(decoded.retired, &decoded.retiredCount, NivaloCatalogMaxRetired) || position != end ||
        decoded.revision == 0U || decoded.revision > NivaloCatalogMaxRevision)
    {
        return false;
    }
    return true;
}
// ---- end ----

// ---- a3945c0:src/NivaloDeviceStore.cpp, lines 46-54 ----
NivaloStoreRead readStatus(esp_err_t error)
{
    if (error == ESP_OK)
    {
        return NIVALO_STORE_OK;
    }
    // Only a genuine "not found" is absence; a failed lookup is not.
    return error == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
}
// ---- end ----

// The store, with only what loadCatalog() needs. begin() opens the namespace 2.0.0 uses.
class NivaloDeviceStore
{
public:
    bool begin()
    {
        _opened = nvs_open("nivalo-dev", NVS_READWRITE, &_handle) == ESP_OK;
        return _opened;
    }
    NivaloStoreRead loadCatalog(NivaloCatalogState *state);

private:
    NivaloStoreRead readBlob(const char *key, uint8_t *data, size_t capacity, size_t *length);
    nvs_handle_t _handle = 0;
    bool _opened = false;
};

// ---- a3945c0:src/NivaloDeviceStore.cpp, lines 102-128 ----
NivaloStoreRead NivaloDeviceStore::readBlob(const char *key, uint8_t *data, size_t capacity, size_t *length)
{
    *length = 0U;
    if (!_opened)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    size_t stored = 0U;
    const NivaloStoreRead lookup = readStatus(nvs_get_blob(_handle, key, NULL, &stored));
    if (lookup != NIVALO_STORE_OK)
    {
        return lookup;
    }
    if (stored == 0U || stored > capacity)
    {
        return NIVALO_STORE_CORRUPT;
    }
    size_t read = stored;
    const esp_err_t error = nvs_get_blob(_handle, key, data, &read);
    if (error != ESP_OK || read != stored)
    {
        // The key was found a moment ago: a failed data read is never absence.
        return NIVALO_STORE_UNREADABLE;
    }
    *length = read;
    return NIVALO_STORE_OK;
}
// ---- end ----

// ---- a3945c0:src/NivaloDeviceStore.cpp, lines 293-308 ----
NivaloStoreRead NivaloDeviceStore::loadCatalog(NivaloCatalogState *state)
{
    uint8_t *blob = new (std::nothrow) uint8_t[NivaloCatalogBlobBytes];
    if (blob == NULL)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    size_t length = 0U;
    NivaloStoreRead result = readBlob(CatalogKey, blob, NivaloCatalogBlobBytes, &length);
    if (result == NIVALO_STORE_OK && !nivaloDecodeCatalog(blob, length, state))
    {
        result = NIVALO_STORE_CORRUPT;
    }
    delete[] blob;
    return result;
}
// ---- end ----
} // namespace v200

#endif

// Host stand-in for ESP-IDF's native NVS API (nvs.h), enough for NivaloDeviceStore and
// NivaloNvsText. The storage is process-wide and survives handles, like flash survives a reset.
// Tests reach it through FakeNvs to inspect it, damage records and inject read failures. As on the
// device, a read-only open of a namespace that holds no key and was never opened for writing
// fails with ESP_ERR_NVS_NOT_FOUND.
#ifndef NIVALO_HOST_FAKE_NVS_H
#define NIVALO_HOST_FAKE_NVS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <map>
#include <set>
#include <string>
#include <vector>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_NVS_BASE 0x1100
#define ESP_ERR_NVS_NOT_INITIALIZED (ESP_ERR_NVS_BASE + 0x01)
#define ESP_ERR_NVS_NOT_FOUND (ESP_ERR_NVS_BASE + 0x02)
#define ESP_ERR_NVS_TYPE_MISMATCH (ESP_ERR_NVS_BASE + 0x03)
#define ESP_ERR_NVS_INVALID_HANDLE (ESP_ERR_NVS_BASE + 0x07)
#define ESP_ERR_NVS_INVALID_LENGTH (ESP_ERR_NVS_BASE + 0x0c)
#ifndef ESP_ERR_NO_MEM
#define ESP_ERR_NO_MEM 0x101
#endif

typedef uint32_t nvs_handle_t;
typedef enum
{
    NVS_READONLY,
    NVS_READWRITE
} nvs_open_mode_t;

struct FakeNvs
{
    struct Entry
    {
        bool isBlob = false;
        // A string (nvs_set_str): bytes hold the text and its terminating NUL.
        bool isText = false;
        uint32_t number = 0U;
        std::vector<uint8_t> bytes;
    };
    std::map<std::string, Entry> entries; // "namespace/key"
    // Keys whose lookup itself fails with this error (the size/type lookup, before any data).
    std::map<std::string, esp_err_t> lookupErrors;
    // Keys whose data read fails after a successful lookup.
    std::set<std::string> unreadable;
    // Keys whose string data read, after a successful length lookup, fails with this error: with
    // ESP_ERR_NVS_NOT_FOUND, a key erased between the two calls.
    std::map<std::string, esp_err_t> readErrors;
    // Namespaces whose open fails with this error.
    std::map<std::string, esp_err_t> openErrors;
    // Keys whose write (nvs_set_str, nvs_set_blob, nvs_set_u32) fails with this error, writing nothing.
    std::map<std::string, esp_err_t> writeErrors;
    // Keys whose erase fails with this error, erasing nothing: a power cut just before it.
    std::map<std::string, esp_err_t> eraseErrors;
    // Keys whose next string reads fail at the lookup (ESP_FAIL), this many of them: a read that
    // fails now and then. Each failed read counts one down.
    std::map<std::string, int> failingReads;
    // Keys whose next successful string write arms that many failing reads of them (failingReads):
    // a write that took, and a read-back that fails.
    std::map<std::string, int> failingReadsAfterWrite;
    // Namespaces opened for writing at least once.
    std::set<std::string> created;
    // Every write, as "namespace/key".
    std::vector<std::string> writes;
    // Every open, close, commit and string read or write, in order, with its result.
    std::vector<std::string> calls;
    std::map<nvs_handle_t, std::string> handles;
    nvs_handle_t nextHandle = 1U;

    static FakeNvs &instance()
    {
        static FakeNvs nvs;
        return nvs;
    }
    void reset() { *this = FakeNvs(); }

    bool path(nvs_handle_t handle, const char *key, std::string *out) const
    {
        std::map<nvs_handle_t, std::string>::const_iterator found = handles.find(handle);
        if (found == handles.end() || key == NULL)
        {
            return false;
        }
        *out = found->second + "/" + key;
        return true;
    }
    esp_err_t lookup(nvs_handle_t handle, const char *key, bool blob, const Entry **entry, std::string *where,
                     bool text = false) const
    {
        if (!path(handle, key, where))
        {
            return ESP_ERR_NVS_INVALID_HANDLE;
        }
        std::map<std::string, esp_err_t>::const_iterator error = lookupErrors.find(*where);
        if (error != lookupErrors.end())
        {
            return error->second;
        }
        std::map<std::string, Entry>::const_iterator found = entries.find(*where);
        // NVS looks a key up together with its type: another type is not found.
        if (found == entries.end() || found->second.isBlob != blob || found->second.isText != text)
        {
            return ESP_ERR_NVS_NOT_FOUND;
        }
        *entry = &found->second;
        return ESP_OK;
    }
    bool hasKeys(const std::string &space) const
    {
        const std::string prefix = space + "/";
        for (std::map<std::string, Entry>::const_iterator entry = entries.begin(); entry != entries.end(); ++entry)
        {
            if (entry->first.compare(0U, prefix.size(), prefix) == 0)
            {
                return true;
            }
        }
        return false;
    }
};

inline esp_err_t fakeNvsOpen(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    FakeNvs &nvs = FakeNvs::instance();
    const std::string space = name == NULL ? "" : name;
    std::map<std::string, esp_err_t>::const_iterator error = nvs.openErrors.find(space);
    if (error != nvs.openErrors.end())
    {
        return error->second;
    }
    if (mode == NVS_READWRITE)
    {
        nvs.created.insert(space);
    }
    else if (nvs.created.count(space) == 0U && !nvs.hasKeys(space))
    {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    *handle = nvs.nextHandle++;
    nvs.handles[*handle] = space;
    return ESP_OK;
}

inline void fakeNvsClose(nvs_handle_t handle) { FakeNvs::instance().handles.erase(handle); }

inline esp_err_t fakeNvsCommit(nvs_handle_t handle)
{
    return FakeNvs::instance().handles.count(handle) > 0U ? ESP_OK : ESP_ERR_NVS_INVALID_HANDLE;
}

inline esp_err_t fakeNvsGetBlob(nvs_handle_t handle, const char *key, void *out, size_t *length)
{
    const FakeNvs &nvs = FakeNvs::instance();
    const FakeNvs::Entry *entry = NULL;
    std::string where;
    const esp_err_t error = nvs.lookup(handle, key, true, &entry, &where);
    if (error != ESP_OK)
    {
        return error;
    }
    if (out == NULL)
    {
        *length = entry->bytes.size();
        return ESP_OK;
    }
    if (nvs.unreadable.count(where) > 0U)
    {
        return ESP_FAIL;
    }
    if (*length < entry->bytes.size())
    {
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    if (!entry->bytes.empty())
    {
        memcpy(out, entry->bytes.data(), entry->bytes.size());
    }
    *length = entry->bytes.size();
    return ESP_OK;
}

inline esp_err_t fakeNvsSetBlob(nvs_handle_t handle, const char *key, const void *value, size_t length)
{
    FakeNvs &nvs = FakeNvs::instance();
    std::string where;
    if (!nvs.path(handle, key, &where))
    {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    std::map<std::string, esp_err_t>::const_iterator error = nvs.writeErrors.find(where);
    if (error != nvs.writeErrors.end())
    {
        return error->second;
    }
    FakeNvs::Entry entry;
    entry.isBlob = true;
    entry.bytes.assign(static_cast<const uint8_t *>(value), static_cast<const uint8_t *>(value) + length);
    nvs.entries[where] = entry;
    nvs.writes.push_back(where);
    return ESP_OK;
}

// As ESP-IDF: *length includes the terminating NUL; out NULL asks for that length only.
inline esp_err_t fakeNvsGetStr(nvs_handle_t handle, const char *key, char *out, size_t *length)
{
    FakeNvs &nvs = FakeNvs::instance();
    const FakeNvs::Entry *entry = NULL;
    std::string where;
    if (nvs.path(handle, key, &where))
    {
        std::map<std::string, int>::iterator failing = nvs.failingReads.find(where);
        if (failing != nvs.failingReads.end() && failing->second > 0)
        {
            --failing->second;
            return ESP_FAIL;
        }
    }
    const esp_err_t error = nvs.lookup(handle, key, false, &entry, &where, true);
    if (error != ESP_OK)
    {
        return error;
    }
    if (out == NULL)
    {
        *length = entry->bytes.size();
        return ESP_OK;
    }
    if (nvs.unreadable.count(where) > 0U)
    {
        return ESP_FAIL;
    }
    const std::map<std::string, esp_err_t>::const_iterator readError = nvs.readErrors.find(where);
    if (readError != nvs.readErrors.end())
    {
        return readError->second;
    }
    if (*length < entry->bytes.size())
    {
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    memcpy(out, entry->bytes.data(), entry->bytes.size());
    *length = entry->bytes.size();
    return ESP_OK;
}

inline esp_err_t fakeNvsSetStr(nvs_handle_t handle, const char *key, const char *value)
{
    FakeNvs &nvs = FakeNvs::instance();
    std::string where;
    if (!nvs.path(handle, key, &where) || value == NULL)
    {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    std::map<std::string, esp_err_t>::const_iterator error = nvs.writeErrors.find(where);
    if (error != nvs.writeErrors.end())
    {
        return error->second;
    }
    FakeNvs::Entry entry;
    entry.isText = true;
    entry.bytes.assign(value, value + strlen(value) + 1U);
    nvs.entries[where] = entry;
    nvs.writes.push_back(where);
    std::map<std::string, int>::iterator armed = nvs.failingReadsAfterWrite.find(where);
    if (armed != nvs.failingReadsAfterWrite.end())
    {
        nvs.failingReads[where] = armed->second;
        nvs.failingReadsAfterWrite.erase(armed);
    }
    return ESP_OK;
}

inline esp_err_t fakeNvsGetU32(nvs_handle_t handle, const char *key, uint32_t *value)
{
    const FakeNvs &nvs = FakeNvs::instance();
    const FakeNvs::Entry *entry = NULL;
    std::string where;
    const esp_err_t error = nvs.lookup(handle, key, false, &entry, &where);
    if (error != ESP_OK)
    {
        return error;
    }
    if (nvs.unreadable.count(where) > 0U)
    {
        return ESP_FAIL;
    }
    *value = entry->number;
    return ESP_OK;
}

inline esp_err_t fakeNvsSetU32(nvs_handle_t handle, const char *key, uint32_t value)
{
    FakeNvs &nvs = FakeNvs::instance();
    std::string where;
    if (!nvs.path(handle, key, &where))
    {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    std::map<std::string, esp_err_t>::const_iterator error = nvs.writeErrors.find(where);
    if (error != nvs.writeErrors.end())
    {
        return error->second;
    }
    FakeNvs::Entry entry;
    entry.number = value;
    nvs.entries[where] = entry;
    nvs.writes.push_back(where);
    return ESP_OK;
}

inline esp_err_t fakeNvsEraseKey(nvs_handle_t handle, const char *key)
{
    FakeNvs &nvs = FakeNvs::instance();
    std::string where;
    if (!nvs.path(handle, key, &where))
    {
        return ESP_ERR_NVS_INVALID_HANDLE;
    }
    std::map<std::string, esp_err_t>::const_iterator error = nvs.eraseErrors.find(where);
    if (error != nvs.eraseErrors.end())
    {
        return error->second;
    }
    nvs.writes.push_back(where);
    return nvs.entries.erase(where) > 0U ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

// The string, open, close and commit calls, each recorded in FakeNvs::calls with its result.
inline std::string fakeNvsSpace(nvs_handle_t handle)
{
    std::map<nvs_handle_t, std::string>::const_iterator found = FakeNvs::instance().handles.find(handle);
    return found == FakeNvs::instance().handles.end() ? std::string("?") : found->second;
}
inline esp_err_t nvs_open(const char *name, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    const esp_err_t result = fakeNvsOpen(name, mode, handle);
    FakeNvs::instance().calls.push_back(std::string("open ") + (name == NULL ? "" : name) +
                                        (mode == NVS_READONLY ? " ro " : " rw ") + std::to_string(result));
    return result;
}
inline void nvs_close(nvs_handle_t handle)
{
    FakeNvs::instance().calls.push_back("close " + fakeNvsSpace(handle));
    fakeNvsClose(handle);
}
inline esp_err_t nvs_commit(nvs_handle_t handle)
{
    const esp_err_t result = fakeNvsCommit(handle);
    FakeNvs::instance().calls.push_back("commit " + fakeNvsSpace(handle) + " " + std::to_string(result));
    return result;
}
inline esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out, size_t *length)
{
    const esp_err_t result = fakeNvsGetStr(handle, key, out, length);
    FakeNvs::instance().calls.push_back(std::string(out == NULL ? "length " : "read ") + fakeNvsSpace(handle) + "/" +
                                        (key == NULL ? "" : key) + " " + std::to_string(result));
    return result;
}
inline esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value)
{
    const esp_err_t result = fakeNvsSetStr(handle, key, value);
    FakeNvs::instance().calls.push_back("write " + fakeNvsSpace(handle) + "/" + (key == NULL ? "" : key) + " " +
                                        std::to_string(result));
    return result;
}
inline esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *length)
{
    const esp_err_t result = fakeNvsGetBlob(handle, key, out, length);
    FakeNvs::instance().calls.push_back(std::string(out == NULL ? "blob length " : "blob read ") + fakeNvsSpace(handle) +
                                        "/" + (key == NULL ? "" : key) + " " + std::to_string(result));
    return result;
}
inline esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t length)
{
    const esp_err_t result = fakeNvsSetBlob(handle, key, value, length);
    FakeNvs::instance().calls.push_back("blob write " + fakeNvsSpace(handle) + "/" + (key == NULL ? "" : key) + " " +
                                        std::to_string(result));
    return result;
}
inline esp_err_t nvs_get_u32(nvs_handle_t handle, const char *key, uint32_t *value)
{
    const esp_err_t result = fakeNvsGetU32(handle, key, value);
    FakeNvs::instance().calls.push_back("u32 read " + fakeNvsSpace(handle) + "/" + (key == NULL ? "" : key) + " " +
                                        std::to_string(result));
    return result;
}
inline esp_err_t nvs_set_u32(nvs_handle_t handle, const char *key, uint32_t value)
{
    const esp_err_t result = fakeNvsSetU32(handle, key, value);
    FakeNvs::instance().calls.push_back("u32 write " + fakeNvsSpace(handle) + "/" + (key == NULL ? "" : key) + " " +
                                        std::to_string(result));
    return result;
}
inline esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    const esp_err_t result = fakeNvsEraseKey(handle, key);
    FakeNvs::instance().calls.push_back("erase " + fakeNvsSpace(handle) + "/" + (key == NULL ? "" : key) + " " +
                                        std::to_string(result));
    return result;
}

#endif
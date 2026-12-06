// NVS and Preferences on the virtual board (nvs.h): typed keys per namespace, in memory, written whole to
// NIVALO_VIRTUAL_STATE_FILE on every commit (a temporary file, then a rename) and read back at start.
#include <Preferences.h>
#include <nvs.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace
{
enum EntryType : uint8_t
{
    TypeU8 = 1,
    TypeI8,
    TypeU16,
    TypeI16,
    TypeU32,
    TypeI32,
    TypeU64,
    TypeI64,
    TypeStr,
    TypeBlob
};

struct Entry
{
    uint8_t type = 0;
    std::string bytes;
};

typedef std::map<std::string, std::map<std::string, Entry>> Namespaces;

struct Handle
{
    std::string space;
    bool writable = false;
};

class Store
{
public:
    Store()
    {
        const char *path = getenv("NIVALO_VIRTUAL_STATE_FILE");
        if (path != NULL && path[0] != '\0')
        {
            _path = path;
            load();
        }
    }

    std::mutex lock;
    Namespaces spaces;
    std::map<nvs_handle_t, Handle> handles;
    nvs_handle_t nextHandle = 1U;
    // False once the file exists but couldn't be read: every read then fails as unreadable, never as missing,
    // so the SDK never mistakes a damaged store for an empty one.
    bool readable = true;

    bool save()
    {
        if (_path.empty()) return true;
        std::string data("NVS1", 4);
        for (const auto &space : spaces)
        {
            for (const auto &entry : space.second)
            {
                appendText(data, space.first);
                appendText(data, entry.first);
                data.push_back((char)entry.second.type);
                appendText(data, entry.second.bytes);
            }
        }
        const std::string temporary = _path + ".tmp";
        FILE *file = fopen(temporary.c_str(), "wb");
        if (file == NULL) return false;
        const bool written = fwrite(data.data(), 1, data.size(), file) == data.size() && fflush(file) == 0 &&
                             fsync(fileno(file)) == 0;
        const bool closed = fclose(file) == 0;
        if (!written || !closed || rename(temporary.c_str(), _path.c_str()) != 0)
        {
            (void)unlink(temporary.c_str());
            return false;
        }
        return true;
    }

private:
    static void appendText(std::string &out, const std::string &text)
    {
        const uint32_t length = (uint32_t)text.size();
        out.append(reinterpret_cast<const char *>(&length), sizeof(length));
        out.append(text);
    }

    static bool readText(const std::string &in, size_t &at, std::string &out)
    {
        uint32_t length;
        if (in.size() - at < sizeof(length)) return false;
        memcpy(&length, in.data() + at, sizeof(length));
        at += sizeof(length);
        if (in.size() - at < length) return false;
        out.assign(in, at, length);
        at += length;
        return true;
    }

    void load()
    {
        FILE *file = fopen(_path.c_str(), "rb");
        if (file == NULL)
        {
            readable = errno == ENOENT;
            return;
        }
        std::string data;
        char chunk[4096];
        size_t n;
        while ((n = fread(chunk, 1, sizeof(chunk), file)) > 0U) data.append(chunk, n);
        const bool failed = ferror(file) != 0;
        fclose(file);
        if (failed || data.compare(0, 4, "NVS1") != 0)
        {
            readable = false;
            return;
        }
        size_t at = 4U;
        while (at < data.size())
        {
            std::string space, key, bytes;
            if (!readText(data, at, space) || !readText(data, at, key) || at >= data.size())
            {
                readable = false;
                return;
            }
            const uint8_t type = (uint8_t)data[at++];
            if (!readText(data, at, bytes))
            {
                readable = false;
                return;
            }
            spaces[space][key] = Entry{type, bytes};
        }
    }

    std::string _path;
};

Store &store()
{
    static Store *instance = new Store();
    return *instance;
}

bool validName(const char *name) { return name != NULL && name[0] != '\0' && strlen(name) < NVS_KEY_NAME_MAX_SIZE; }

esp_err_t getEntry(nvs_handle_t handle, const char *key, uint8_t type, std::string &out)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    auto found = s.handles.find(handle);
    if (found == s.handles.end()) return ESP_ERR_NVS_INVALID_HANDLE;
    if (!validName(key)) return ESP_ERR_NVS_INVALID_NAME;
    if (!s.readable) return ESP_FAIL;
    auto space = s.spaces.find(found->second.space);
    if (space == s.spaces.end()) return ESP_ERR_NVS_NOT_FOUND;
    auto entry = space->second.find(key);
    if (entry == space->second.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (entry->second.type != type) return ESP_ERR_NVS_TYPE_MISMATCH;
    out = entry->second.bytes;
    return ESP_OK;
}

esp_err_t setEntry(nvs_handle_t handle, const char *key, uint8_t type, const void *data, size_t length)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    auto found = s.handles.find(handle);
    if (found == s.handles.end()) return ESP_ERR_NVS_INVALID_HANDLE;
    if (!found->second.writable) return ESP_ERR_NVS_READ_ONLY;
    if (!validName(key)) return ESP_ERR_NVS_KEY_TOO_LONG;
    if (!s.readable) return ESP_FAIL;
    s.spaces[found->second.space][key] = Entry{type, std::string(static_cast<const char *>(data), length)};
    return ESP_OK;
}

template <typename T> esp_err_t getNumber(nvs_handle_t handle, const char *key, uint8_t type, T *out)
{
    std::string bytes;
    const esp_err_t result = getEntry(handle, key, type, bytes);
    if (result != ESP_OK) return result;
    if (bytes.size() != sizeof(T)) return ESP_FAIL;
    if (out != NULL) memcpy(out, bytes.data(), sizeof(T));
    return ESP_OK;
}

template <typename T> esp_err_t setNumber(nvs_handle_t handle, const char *key, uint8_t type, T value)
{
    return setEntry(handle, key, type, &value, sizeof(value));
}
} // namespace

extern "C" {
esp_err_t nvs_open(const char *name, nvs_open_mode_t open_mode, nvs_handle_t *out_handle)
{
    if (!validName(name) || out_handle == NULL) return ESP_ERR_NVS_INVALID_NAME;
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    // As ESP-IDF: a read-only open of a namespace that was never written is "not found".
    if (open_mode == NVS_READONLY && s.readable && s.spaces.find(name) == s.spaces.end()) return ESP_ERR_NVS_NOT_FOUND;
    const nvs_handle_t handle = s.nextHandle++;
    s.handles[handle] = Handle{name, open_mode == NVS_READWRITE};
    if (open_mode == NVS_READWRITE) (void)s.spaces[name];
    *out_handle = handle;
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    s.handles.erase(handle);
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    if (s.handles.find(handle) == s.handles.end()) return ESP_ERR_NVS_INVALID_HANDLE;
    if (!s.readable) return ESP_FAIL;
    return s.save() ? ESP_OK : ESP_FAIL;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    auto found = s.handles.find(handle);
    if (found == s.handles.end()) return ESP_ERR_NVS_INVALID_HANDLE;
    if (!found->second.writable) return ESP_ERR_NVS_READ_ONLY;
    if (!s.readable) return ESP_FAIL;
    return s.spaces[found->second.space].erase(key != NULL ? key : "") > 0U ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_erase_all(nvs_handle_t handle)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    auto found = s.handles.find(handle);
    if (found == s.handles.end()) return ESP_ERR_NVS_INVALID_HANDLE;
    if (!found->second.writable) return ESP_ERR_NVS_READ_ONLY;
    if (!s.readable) return ESP_FAIL;
    s.spaces[found->second.space].clear();
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out_value, size_t *length)
{
    std::string bytes;
    const esp_err_t result = getEntry(handle, key, TypeBlob, bytes);
    if (result != ESP_OK) return result;
    if (length == NULL) return ESP_ERR_INVALID_ARG;
    if (out_value == NULL)
    {
        *length = bytes.size();
        return ESP_OK;
    }
    if (*length < bytes.size())
    {
        *length = bytes.size();
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    memcpy(out_value, bytes.data(), bytes.size());
    *length = bytes.size();
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t length)
{
    return setEntry(handle, key, TypeBlob, value, length);
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out_value, size_t *length)
{
    std::string bytes;
    const esp_err_t result = getEntry(handle, key, TypeStr, bytes);
    if (result != ESP_OK) return result;
    if (length == NULL) return ESP_ERR_INVALID_ARG;
    const size_t needed = bytes.size() + 1U;
    if (out_value == NULL)
    {
        *length = needed;
        return ESP_OK;
    }
    if (*length < needed)
    {
        *length = needed;
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    memcpy(out_value, bytes.c_str(), needed);
    *length = needed;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value)
{
    if (value == NULL) return ESP_ERR_INVALID_ARG;
    return setEntry(handle, key, TypeStr, value, strlen(value));
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v) { return getNumber(h, k, TypeU8, v); }
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { return setNumber(h, k, TypeU8, v); }
esp_err_t nvs_get_i8(nvs_handle_t h, const char *k, int8_t *v) { return getNumber(h, k, TypeI8, v); }
esp_err_t nvs_set_i8(nvs_handle_t h, const char *k, int8_t v) { return setNumber(h, k, TypeI8, v); }
esp_err_t nvs_get_u16(nvs_handle_t h, const char *k, uint16_t *v) { return getNumber(h, k, TypeU16, v); }
esp_err_t nvs_set_u16(nvs_handle_t h, const char *k, uint16_t v) { return setNumber(h, k, TypeU16, v); }
esp_err_t nvs_get_i16(nvs_handle_t h, const char *k, int16_t *v) { return getNumber(h, k, TypeI16, v); }
esp_err_t nvs_set_i16(nvs_handle_t h, const char *k, int16_t v) { return setNumber(h, k, TypeI16, v); }
esp_err_t nvs_get_u32(nvs_handle_t h, const char *k, uint32_t *v) { return getNumber(h, k, TypeU32, v); }
esp_err_t nvs_set_u32(nvs_handle_t h, const char *k, uint32_t v) { return setNumber(h, k, TypeU32, v); }
esp_err_t nvs_get_i32(nvs_handle_t h, const char *k, int32_t *v) { return getNumber(h, k, TypeI32, v); }
esp_err_t nvs_set_i32(nvs_handle_t h, const char *k, int32_t v) { return setNumber(h, k, TypeI32, v); }
esp_err_t nvs_get_u64(nvs_handle_t h, const char *k, uint64_t *v) { return getNumber(h, k, TypeU64, v); }
esp_err_t nvs_set_u64(nvs_handle_t h, const char *k, uint64_t v) { return setNumber(h, k, TypeU64, v); }
esp_err_t nvs_get_i64(nvs_handle_t h, const char *k, int64_t *v) { return getNumber(h, k, TypeI64, v); }
esp_err_t nvs_set_i64(nvs_handle_t h, const char *k, int64_t v) { return setNumber(h, k, TypeI64, v); }
} // extern "C"

// --- Preferences ---------------------------------------------------------------------------------------------------

bool Preferences::begin(const char *name, bool readOnly, const char *)
{
    if (_started) return false;
    _readOnly = readOnly;
    // Arduino-ESP32 opens read-write, also for a read-only Preferences, so a namespace that was never
    // written opens as empty instead of failing.
    if (nvs_open(name, NVS_READWRITE, &_handle) != ESP_OK) return false;
    _started = true;
    return true;
}

void Preferences::end()
{
    if (!_started) return;
    nvs_close(_handle);
    _started = false;
}

bool Preferences::clear()
{
    if (!_started || _readOnly) return false;
    return nvs_erase_all(_handle) == ESP_OK && nvs_commit(_handle) == ESP_OK;
}

bool Preferences::remove(const char *key)
{
    if (!_started || _readOnly) return false;
    return nvs_erase_key(_handle, key) == ESP_OK && nvs_commit(_handle) == ESP_OK;
}

#define NIVALO_VIRTUAL_PUT(name, type, setter)                                                                         \
    size_t Preferences::name(const char *key, type value)                                                              \
    {                                                                                                                  \
        if (!_started || _readOnly || setter(_handle, key, value) != ESP_OK || nvs_commit(_handle) != ESP_OK) return 0; \
        return sizeof(value);                                                                                          \
    }
#define NIVALO_VIRTUAL_GET(name, type, getter)                                                                         \
    type Preferences::name(const char *key, type defaultValue)                                                         \
    {                                                                                                                  \
        type value = defaultValue;                                                                                     \
        if (_started) (void)getter(_handle, key, &value);                                                              \
        return value;                                                                                                  \
    }

NIVALO_VIRTUAL_PUT(putChar, int8_t, nvs_set_i8)
NIVALO_VIRTUAL_PUT(putUChar, uint8_t, nvs_set_u8)
NIVALO_VIRTUAL_PUT(putShort, int16_t, nvs_set_i16)
NIVALO_VIRTUAL_PUT(putUShort, uint16_t, nvs_set_u16)
NIVALO_VIRTUAL_PUT(putInt, int32_t, nvs_set_i32)
NIVALO_VIRTUAL_PUT(putUInt, uint32_t, nvs_set_u32)
NIVALO_VIRTUAL_PUT(putLong64, int64_t, nvs_set_i64)
NIVALO_VIRTUAL_PUT(putULong64, uint64_t, nvs_set_u64)
NIVALO_VIRTUAL_GET(getChar, int8_t, nvs_get_i8)
NIVALO_VIRTUAL_GET(getUChar, uint8_t, nvs_get_u8)
NIVALO_VIRTUAL_GET(getShort, int16_t, nvs_get_i16)
NIVALO_VIRTUAL_GET(getUShort, uint16_t, nvs_get_u16)
NIVALO_VIRTUAL_GET(getInt, int32_t, nvs_get_i32)
NIVALO_VIRTUAL_GET(getUInt, uint32_t, nvs_get_u32)
NIVALO_VIRTUAL_GET(getLong64, int64_t, nvs_get_i64)
NIVALO_VIRTUAL_GET(getULong64, uint64_t, nvs_get_u64)

size_t Preferences::putString(const char *key, const char *value)
{
    if (!_started || _readOnly || value == NULL) return 0;
    if (nvs_set_str(_handle, key, value) != ESP_OK || nvs_commit(_handle) != ESP_OK) return 0;
    return strlen(value);
}

size_t Preferences::putBytes(const char *key, const void *value, size_t len)
{
    if (!_started || _readOnly || value == NULL || len == 0U) return 0;
    if (nvs_set_blob(_handle, key, value, len) != ESP_OK || nvs_commit(_handle) != ESP_OK) return 0;
    return len;
}

bool Preferences::isKey(const char *key) { return getType(key) != PT_INVALID; }

PreferenceType Preferences::getType(const char *key)
{
    if (!_started) return PT_INVALID;
    size_t length = 0;
    uint32_t u32;
    int32_t i32;
    uint8_t u8;
    if (nvs_get_str(_handle, key, NULL, &length) == ESP_OK) return PT_STR;
    if (nvs_get_blob(_handle, key, NULL, &length) == ESP_OK) return PT_BLOB;
    if (nvs_get_u32(_handle, key, &u32) == ESP_OK) return PT_U32;
    if (nvs_get_i32(_handle, key, &i32) == ESP_OK) return PT_I32;
    if (nvs_get_u8(_handle, key, &u8) == ESP_OK) return PT_U8;
    return PT_INVALID;
}

float Preferences::getFloat(const char *key, float defaultValue)
{
    float value = defaultValue;
    (void)getBytes(key, &value, sizeof(value));
    return value;
}

double Preferences::getDouble(const char *key, double defaultValue)
{
    double value = defaultValue;
    (void)getBytes(key, &value, sizeof(value));
    return value;
}

size_t Preferences::getString(const char *key, char *value, size_t maxLen)
{
    if (!_started || value == NULL || maxLen == 0U) return 0;
    size_t length = maxLen;
    if (nvs_get_str(_handle, key, value, &length) != ESP_OK) return 0;
    return length;
}

String Preferences::getString(const char *key, String defaultValue)
{
    if (!_started) return defaultValue;
    size_t length = 0;
    if (nvs_get_str(_handle, key, NULL, &length) != ESP_OK || length == 0U) return defaultValue;
    std::vector<char> buffer(length);
    if (nvs_get_str(_handle, key, buffer.data(), &length) != ESP_OK) return defaultValue;
    return String(buffer.data());
}

size_t Preferences::getBytesLength(const char *key)
{
    if (!_started) return 0;
    size_t length = 0;
    return nvs_get_blob(_handle, key, NULL, &length) == ESP_OK ? length : 0U;
}

size_t Preferences::getBytes(const char *key, void *buf, size_t maxLen)
{
    if (!_started || buf == NULL) return 0;
    size_t length = maxLen;
    if (nvs_get_blob(_handle, key, buf, &length) != ESP_OK) return 0;
    return length;
}

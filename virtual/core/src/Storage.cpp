// NVS and Preferences on the virtual board (nvs.h): typed keys per namespace, kept in memory and in
// NIVALO_VIRTUAL_STATE_FILE. As on the board, where every set and erase is written to flash before it returns
// (nvs_commit has nothing left to do), every change here is written to the file (a temporary file, then a rename)
// before it returns. A change whose write fails is undone, so what every handle reads is always what the file
// holds, and a restart finds exactly the changes that succeeded.
#include <NivaloVirtualBoard.h>
#include <Preferences.h>
#include <nvs.h>
#include <nvs_flash.h>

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
    // A namespace with no keys, kept so that it still opens read-only after a restart, as on the board.
    TypeNamespace = 0,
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

// ESP-IDF 6.1.1's limit for a string value, its terminating zero included.
const size_t StringMaxBytes = 4000U;

struct Entry
{
    Entry() : type(0) {}
    Entry(uint8_t entryType, const std::string &entryBytes) : type(entryType), bytes(entryBytes) {}

    uint8_t type;
    std::string bytes;
};

typedef std::map<std::string, Entry> Keys;
typedef std::map<std::string, Keys> Namespaces;

struct Handle
{
    Handle() : writable(false) {}
    Handle(const std::string &handleSpace, bool handleWritable) : space(handleSpace), writable(handleWritable) {}

    std::string space;
    bool writable;
};

class Store
{
public:
    Store() : nextHandle(1U), readable(true), initialized(true), emptyAtStart(false)
    {
        const char *path = getenv("NIVALO_VIRTUAL_STATE_FILE");
        // A check starts from an empty store every time (virtual/check/CheckMode.h): no file.
        const char *checks = getenv("NIVALO_VIRTUAL_CHECKS");
        if (checks != NULL && checks[0] != '\0') path = NULL;
        if (path != NULL && path[0] != '\0')
        {
            _path = path;
            load();
        }
        emptyAtStart = readable;
        for (Namespaces::const_iterator space = spaces.begin(); space != spaces.end(); ++space)
        {
            if (!space->second.empty()) emptyAtStart = false;
        }
    }

    std::mutex lock;
    Namespaces spaces;
    std::map<nvs_handle_t, Handle> handles;
    nvs_handle_t nextHandle;
    // False once the file exists but couldn't be read: every read then fails as unreadable, never as missing,
    // so the SDK never mistakes a damaged store for an empty one.
    bool readable;
    // False after nvs_flash_erase until nvs_flash_init, as on the board.
    bool initialized;
    // Whether the store held no key when the program started, before any of its code could write.
    bool emptyAtStart;

    // Changes one namespace and writes the store. If the write fails, the namespace is put back as it was.
    template <typename Change> esp_err_t change(const std::string &space, Change apply)
    {
        const Namespaces::iterator found = spaces.find(space);
        const bool existed = found != spaces.end();
        const Keys before = existed ? found->second : Keys();
        Keys &keys = spaces[space];
        const esp_err_t applied = apply(keys);
        if (applied != ESP_OK) return applied;
        const esp_err_t saved = save();
        if (saved != ESP_OK)
        {
            if (existed) spaces[space] = before;
            else spaces.erase(space);
        }
        return saved;
    }

    esp_err_t save()
    {
        if (_path.empty()) return ESP_OK;
        std::string data("NVS1", 4);
        for (Namespaces::const_iterator space = spaces.begin(); space != spaces.end(); ++space)
        {
            if (space->second.empty())
            {
                appendRecord(data, space->first, std::string(), TypeNamespace, std::string());
                continue;
            }
            for (Keys::const_iterator entry = space->second.begin(); entry != space->second.end(); ++entry)
            {
                appendRecord(data, space->first, entry->first, entry->second.type, entry->second.bytes);
            }
        }
        const std::string temporary = _path + ".tmp";
        FILE *file = fopen(temporary.c_str(), "wb");
        if (file == NULL) return failure(errno);
        bool written = fwrite(data.data(), 1, data.size(), file) == data.size() && fflush(file) == 0 &&
                       fsync(fileno(file)) == 0;
        int error = written ? 0 : errno;
        if (fclose(file) != 0 && written)
        {
            written = false;
            error = errno;
        }
        if (written && rename(temporary.c_str(), _path.c_str()) != 0)
        {
            written = false;
            error = errno;
        }
        if (!written)
        {
            (void)unlink(temporary.c_str());
            return failure(error);
        }
        return ESP_OK;
    }

private:
    static esp_err_t failure(int error) { return error == ENOSPC ? ESP_ERR_NVS_NOT_ENOUGH_SPACE : ESP_FAIL; }

    static void appendText(std::string &out, const std::string &text)
    {
        const uint32_t length = (uint32_t)text.size();
        out.append(reinterpret_cast<const char *>(&length), sizeof(length));
        out.append(text);
    }

    static void appendRecord(std::string &out, const std::string &space, const std::string &key, uint8_t type,
                             const std::string &bytes)
    {
        appendText(out, space);
        appendText(out, key);
        out.push_back((char)type);
        appendText(out, bytes);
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
            if (!readText(data, at, bytes) || type > TypeBlob || (type == TypeNamespace) != key.empty())
            {
                readable = false;
                spaces.clear();
                return;
            }
            Keys &keys = spaces[space];
            if (type != TypeNamespace) keys[key] = Entry(type, bytes);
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

bool defaultPartition(const char *label) { return label == NULL || strcmp(label, "nvs") == 0; }

// The handle's namespace, for a change: ESP_OK, or why the change can't be made.
esp_err_t writableSpace(Store &s, nvs_handle_t handle, std::string &space)
{
    std::map<nvs_handle_t, Handle>::const_iterator found = s.handles.find(handle);
    if (found == s.handles.end()) return ESP_ERR_NVS_INVALID_HANDLE;
    if (!found->second.writable) return ESP_ERR_NVS_READ_ONLY;
    if (!s.readable) return ESP_FAIL;
    space = found->second.space;
    return ESP_OK;
}

esp_err_t getEntry(nvs_handle_t handle, const char *key, uint8_t type, std::string &out)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    std::map<nvs_handle_t, Handle>::const_iterator found = s.handles.find(handle);
    if (found == s.handles.end()) return ESP_ERR_NVS_INVALID_HANDLE;
    if (!validName(key)) return ESP_ERR_NVS_INVALID_NAME;
    if (!s.readable) return ESP_FAIL;
    Namespaces::const_iterator space = s.spaces.find(found->second.space);
    if (space == s.spaces.end()) return ESP_ERR_NVS_NOT_FOUND;
    Keys::const_iterator entry = space->second.find(key);
    if (entry == space->second.end()) return ESP_ERR_NVS_NOT_FOUND;
    if (entry->second.type != type) return ESP_ERR_NVS_TYPE_MISMATCH;
    out = entry->second.bytes;
    return ESP_OK;
}

struct SetKey
{
    const char *key;
    const Entry *entry;
    esp_err_t operator()(Keys &keys) const
    {
        keys[key] = *entry;
        return ESP_OK;
    }
};

esp_err_t setEntry(nvs_handle_t handle, const char *key, uint8_t type, const void *data, size_t length)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    std::string space;
    const esp_err_t usable = writableSpace(s, handle, space);
    if (usable != ESP_OK) return usable;
    if (!validName(key)) return ESP_ERR_NVS_KEY_TOO_LONG;
    const Entry entry(type, std::string(static_cast<const char *>(data), length));
    const SetKey set = {key, &entry};
    return s.change(space, set);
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

struct EraseKey
{
    const char *key;
    esp_err_t operator()(Keys &keys) const { return keys.erase(key) > 0U ? ESP_OK : ESP_ERR_NVS_NOT_FOUND; }
};

struct EraseAll
{
    esp_err_t operator()(Keys &keys) const
    {
        keys.clear();
        return ESP_OK;
    }
};

struct OpenSpace
{
    esp_err_t operator()(Keys &) const { return ESP_OK; }
};
} // namespace

extern "C" {
esp_err_t nvs_open_from_partition(const char *part_name, const char *name, nvs_open_mode_t open_mode,
                                  nvs_handle_t *out_handle)
{
    // The virtual board has one NVS partition, the default one.
    if (!defaultPartition(part_name)) return ESP_ERR_NVS_PART_NOT_FOUND;
    if (!validName(name) || out_handle == NULL) return ESP_ERR_NVS_INVALID_NAME;
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    if (!s.initialized) return ESP_ERR_NVS_NOT_INITIALIZED;
    if (open_mode == NVS_READONLY)
    {
        // As ESP-IDF: a read-only open of a namespace that was never created is "not found", and creates nothing.
        if (s.readable && s.spaces.find(name) == s.spaces.end()) return ESP_ERR_NVS_NOT_FOUND;
    }
    else if (s.readable && s.spaces.find(name) == s.spaces.end())
    {
        // A read-write open creates the namespace, which is written like any other change.
        const esp_err_t created = s.change(name, OpenSpace());
        if (created != ESP_OK) return created;
    }
    const nvs_handle_t handle = s.nextHandle++;
    s.handles[handle] = Handle(name, open_mode == NVS_READWRITE);
    *out_handle = handle;
    return ESP_OK;
}

esp_err_t nvs_open(const char *name, nvs_open_mode_t open_mode, nvs_handle_t *out_handle)
{
    return nvs_open_from_partition(NULL, name, open_mode, out_handle);
}

void nvs_close(nvs_handle_t handle)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    s.handles.erase(handle);
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    // Every change was written when it was made; as on the board, there's nothing left to commit.
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    if (s.handles.find(handle) == s.handles.end()) return ESP_ERR_NVS_INVALID_HANDLE;
    return s.readable ? ESP_OK : ESP_FAIL;
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    std::string space;
    const esp_err_t usable = writableSpace(s, handle, space);
    if (usable != ESP_OK) return usable;
    if (!validName(key)) return ESP_ERR_NVS_INVALID_NAME;
    const EraseKey erase = {key};
    return s.change(space, erase);
}

esp_err_t nvs_erase_all(nvs_handle_t handle)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    std::string space;
    const esp_err_t usable = writableSpace(s, handle, space);
    if (usable != ESP_OK) return usable;
    return s.change(space, EraseAll());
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
    if (value == NULL && length > 0U) return ESP_ERR_INVALID_ARG;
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
    const size_t length = strlen(value);
    if (length + 1U > StringMaxBytes) return ESP_ERR_NVS_VALUE_TOO_LONG;
    return setEntry(handle, key, TypeStr, value, length);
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

esp_err_t nvs_flash_init(void)
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    s.initialized = true;
    return ESP_OK;
}

esp_err_t nvs_flash_init_partition(const char *part_name)
{
    if (!defaultPartition(part_name)) return ESP_ERR_NOT_FOUND;
    return nvs_flash_init();
}

esp_err_t nvs_flash_erase(void)
{
    // As ESP-IDF: closes every handle, erases the partition and leaves NVS uninitialized until nvs_flash_init.
    // The file is erased too, so a restart finds no identity and ends the run as state lost.
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    s.handles.clear();
    s.initialized = false;
    const Namespaces before = s.spaces;
    const bool wasReadable = s.readable;
    s.spaces.clear();
    s.readable = true;
    const esp_err_t saved = s.save();
    if (saved != ESP_OK)
    {
        s.spaces = before;
        s.readable = wasReadable;
    }
    return saved;
}

esp_err_t nvs_flash_erase_partition(const char *part_name)
{
    if (!defaultPartition(part_name)) return ESP_ERR_NOT_FOUND;
    return nvs_flash_erase();
}
} // extern "C"

bool nivaloVirtualStoreEmptyAtStart()
{
    Store &s = store();
    std::lock_guard<std::mutex> guard(s.lock);
    return s.emptyAtStart;
}

// --- Preferences (Arduino-ESP32 4.0.0's, on the NVS above) -----------------------------------------------------------

bool Preferences::begin(const char *name, bool readOnly, const char *partition_label)
{
    if (_started) return false;
    _readOnly = readOnly;
    if (partition_label != NULL && nvs_flash_init_partition(partition_label) != ESP_OK) return false;
    if (nvs_open_from_partition(partition_label, name, readOnly ? NVS_READONLY : NVS_READWRITE, &_handle) != ESP_OK)
    {
        return false;
    }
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
    if (!_started || key == NULL || _readOnly) return false;
    return nvs_erase_key(_handle, key) == ESP_OK && nvs_commit(_handle) == ESP_OK;
}

#define NIVALO_VIRTUAL_PUT(name, type, setter)                                                                         \
    size_t Preferences::name(const char *key, type value)                                                              \
    {                                                                                                                  \
        if (!_started || key == NULL || _readOnly) return 0;                                                           \
        if (setter(_handle, key, value) != ESP_OK || nvs_commit(_handle) != ESP_OK) return 0;                          \
        return sizeof(value);                                                                                          \
    }
#define NIVALO_VIRTUAL_GET(name, type, getter)                                                                         \
    type Preferences::name(const char *key, type defaultValue)                                                         \
    {                                                                                                                  \
        type value = defaultValue;                                                                                     \
        if (_started && key != NULL) (void)getter(_handle, key, &value);                                               \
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
    if (!_started || key == NULL || value == NULL || _readOnly) return 0;
    if (nvs_set_str(_handle, key, value) != ESP_OK || nvs_commit(_handle) != ESP_OK) return 0;
    return strlen(value);
}

size_t Preferences::putBytes(const char *key, const void *value, size_t len)
{
    if (!_started || key == NULL || value == NULL || len == 0U || _readOnly) return 0;
    if (nvs_set_blob(_handle, key, value, len) != ESP_OK || nvs_commit(_handle) != ESP_OK) return 0;
    return len;
}

bool Preferences::isKey(const char *key) { return getType(key) != PT_INVALID; }

PreferenceType Preferences::getType(const char *key)
{
    if (!_started || key == NULL || strlen(key) > 15U) return PT_INVALID;
    int8_t i8;
    uint8_t u8;
    int16_t i16;
    uint16_t u16;
    int32_t i32;
    uint32_t u32;
    int64_t i64;
    uint64_t u64;
    size_t length = 0;
    if (nvs_get_i8(_handle, key, &i8) == ESP_OK) return PT_I8;
    if (nvs_get_u8(_handle, key, &u8) == ESP_OK) return PT_U8;
    if (nvs_get_i16(_handle, key, &i16) == ESP_OK) return PT_I16;
    if (nvs_get_u16(_handle, key, &u16) == ESP_OK) return PT_U16;
    if (nvs_get_i32(_handle, key, &i32) == ESP_OK) return PT_I32;
    if (nvs_get_u32(_handle, key, &u32) == ESP_OK) return PT_U32;
    if (nvs_get_i64(_handle, key, &i64) == ESP_OK) return PT_I64;
    if (nvs_get_u64(_handle, key, &u64) == ESP_OK) return PT_U64;
    if (nvs_get_str(_handle, key, NULL, &length) == ESP_OK) return PT_STR;
    if (nvs_get_blob(_handle, key, NULL, &length) == ESP_OK) return PT_BLOB;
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
    if (!_started || key == NULL || value == NULL || maxLen == 0U) return 0;
    size_t length = maxLen;
    if (nvs_get_str(_handle, key, value, &length) != ESP_OK) return 0;
    return length;
}

String Preferences::getString(const char *key, String defaultValue)
{
    if (!_started || key == NULL) return defaultValue;
    size_t length = 0;
    if (nvs_get_str(_handle, key, NULL, &length) != ESP_OK || length == 0U) return defaultValue;
    std::vector<char> buffer(length);
    if (nvs_get_str(_handle, key, buffer.data(), &length) != ESP_OK) return defaultValue;
    return String(buffer.data());
}

size_t Preferences::getBytesLength(const char *key)
{
    if (!_started || key == NULL) return 0;
    size_t length = 0;
    return nvs_get_blob(_handle, key, NULL, &length) == ESP_OK ? length : 0U;
}

size_t Preferences::getBytes(const char *key, void *buf, size_t maxLen)
{
    if (!_started || key == NULL || buf == NULL) return 0;
    size_t length = maxLen;
    if (nvs_get_blob(_handle, key, buf, &length) != ESP_OK) return 0;
    return length;
}

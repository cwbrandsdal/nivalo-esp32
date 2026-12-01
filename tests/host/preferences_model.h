// A model of Arduino-ESP32 2.0.17 Preferences (libraries/Preferences/src/Preferences.cpp) on the
// NVS stand-in, for the calls the provisioning store makes: begin, end, clear, getString (both
// forms) and putString. Each log_e() of the original counts in errors() and is kept, in order, in
// log() as the key ("nvs_open <namespace>" for begin()) and the error it names.
#ifndef NIVALO_HOST_PREFERENCES_MODEL_H
#define NIVALO_HOST_PREFERENCES_MODEL_H

#include <nvs.h>

#include <Arduino.h>

#include <cstring>
#include <string>
#include <utility>
#include <vector>

class PreferencesModel
{
public:
    static int &errors()
    {
        static int count = 0;
        return count;
    }
    // The error lines for a key that isn't there (ESP_ERR_NVS_NOT_FOUND), among errors(): the ones
    // NivaloQuietPreferences doesn't write (#45).
    static int &notFound()
    {
        static int count = 0;
        return count;
    }
    typedef std::vector<std::pair<std::string, esp_err_t> > Log;
    static Log &log()
    {
        static Log lines;
        return lines;
    }
    // One logged line: the original's log_e(), or NivaloQuietPreferences' Traits::readFailed(). A
    // read's NOT_FOUND line counts in notFound(); begin()'s doesn't, as the quiet reads leave it as it is.
    static void logged(const std::string &key, esp_err_t error, bool read = true)
    {
        errors()++;
        if (read && error == ESP_ERR_NVS_NOT_FOUND) notFound()++;
        log().push_back(std::make_pair(key, error));
    }
    static void reset()
    {
        errors() = 0;
        notFound() = 0;
        log().clear();
    }
    // The String a read returns, as on the device, where its allocation can fail after a good read:
    // an empty, invalid String (copiesBeforeFailure()).
    static String copy(const char *text)
    {
        int &remaining = copiesBeforeFailure();
        if (remaining == 0)
        {
            remaining = -1;
            String lost;
            lost.invalidate();
            return lost;
        }
        if (remaining > 0) --remaining;
        return String(text);
    }

    ~PreferencesModel() { end(); }
    bool begin(const char *name, bool readOnly = false, const char *partition = NULL)
    {
        (void)partition;
        if (_started) return false;
        _readOnly = readOnly;
        const esp_err_t opened = nvs_open(name, readOnly ? NVS_READONLY : NVS_READWRITE, &_handle);
        if (opened != ESP_OK)
        {
            logged(std::string("nvs_open ") + name, opened, false);
            return false;
        }
        _space = name;
        _started = true;
        return true;
    }
    void end()
    {
        if (!_started) return;
        nvs_close(_handle);
        _started = false;
    }
    bool clear()
    {
        if (!_started || _readOnly) return false;
        // nvs_erase_all() and nvs_commit().
        FakeNvs &nvs = FakeNvs::instance();
        const std::string prefix = _space + "/";
        for (std::map<std::string, FakeNvs::Entry>::iterator entry = nvs.entries.begin(); entry != nvs.entries.end();)
        {
            if (entry->first.compare(0U, prefix.size(), prefix) == 0)
                entry = nvs.entries.erase(entry);
            else
                ++entry;
        }
        nvs.calls.push_back("erase_all " + _space);
        return nvs_commit(_handle) == ESP_OK;
    }
    String getString(const char *key, const String defaultValue)
    {
        size_t len = 0U;
        if (!_started || !key) return String(defaultValue);
        const esp_err_t lookup = nvs_get_str(_handle, key, NULL, &len);
        if (lookup != ESP_OK)
        {
            logged(key, lookup);
            return String(defaultValue);
        }
        std::vector<char> buf(len > 0U ? len : 1U, '\0');
        const esp_err_t read = nvs_get_str(_handle, key, buf.data(), &len);
        if (read != ESP_OK)
        {
            logged(key, read);
            return String(defaultValue);
        }
        // As on the device, a copy that cannot be allocated after a good read: an empty, invalid String.
        return copy(buf.data());
    }
    // Tests make a later getString() copy fail: copiesBeforeFailure() successful reads first, then one
    // whose copy fails; -1 never fails.
    static int &copiesBeforeFailure()
    {
        static int count = -1;
        return count;
    }
    size_t getString(const char *key, char *value, const size_t maxLen)
    {
        size_t len = 0U;
        if (!_started || !key || !value) return 0U;
        const esp_err_t lookup = nvs_get_str(_handle, key, NULL, &len);
        if (lookup != ESP_OK)
        {
            logged(key, lookup);
            return 0U;
        }
        if (len > maxLen)
        {
            logged(key, ESP_ERR_NVS_INVALID_LENGTH);
            return 0U;
        }
        const esp_err_t read = nvs_get_str(_handle, key, value, &len);
        if (read != ESP_OK)
        {
            logged(key, read);
            return 0U;
        }
        return len;
    }
    size_t putString(const char *key, const char *value)
    {
        if (!_started || !key || !value || _readOnly) return 0U;
        const esp_err_t written = nvs_set_str(_handle, key, value);
        if (written != ESP_OK)
        {
            logged(key, written);
            return 0U;
        }
        const esp_err_t committed = nvs_commit(_handle);
        if (committed != ESP_OK)
        {
            logged(key, committed);
            return 0U;
        }
        return strlen(value);
    }
    size_t putString(const char *key, const String value) { return putString(key, value.c_str()); }

protected:
    // Arduino's names, which NivaloQuietPreferences reads.
    nvs_handle_t _handle = 0;
    bool _started = false;

private:
    std::string _space;
    bool _readOnly = false;
};

#endif

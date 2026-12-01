#ifndef NIVALO_QUIET_PREFERENCES_H
#define NIVALO_QUIET_PREFERENCES_H

// Preferences that read strings as Arduino-ESP32 2.0.17's Preferences does, call for call on its own
// NVS handle, but without its error line for a key that isn't there (#45). A board that is erased, or
// claimed in the ordinary way, has no USB stage, maybe no selector or slot, and no setup code, and
// each such read logged "nvs_get_str len fail: <key> NOT_FOUND" as if it were a fault.
//
// Nothing else changes. Every read is the same nvs_get_str() calls, in the same order, as the core's
// getString(), into the same kind of buffer, with the same result and the same fallback for every
// error. Every other failure is still logged. A key that isn't there gets no line at either call: at
// the length lookup, or at the read when it was erased in between. #41 probed for the key before
// reading, and that extra call could see another result than the read and change what the board
// decides; this replaces the read instead.
//
// Base is Arduino's Preferences (its _handle and _started are protected), or the host tests' model.
// Traits gives the String copy and the log line:
//   static String copy(const char *text);
//   static void readFailed(const char *what, const char *key, esp_err_t error);

#include <nvs.h>
#include <stddef.h>

#if !defined(ARDUINO)
#include <vector>
#endif

template <typename Base, typename Traits>
class NivaloQuietPreferences : public Base
{
public:
    // Preferences::getString(key, defaultValue).
    String getString(const char *key, const String defaultValue = String())
    {
        size_t length = 0U;
        if (!this->_started || key == NULL) return String(defaultValue);
        esp_err_t error = nvs_get_str(this->_handle, key, NULL, &length);
        if (error != ESP_OK)
        {
            failed("nvs_get_str len fail", key, error);
            return String(defaultValue);
        }
        // The core's own buffer: the string's length on the stack (Preferences.cpp, char buf[len]),
        // so no read fails here that the core's wouldn't. The host tests compile this with
        // -pedantic, which has no such array: there alone it comes from the heap.
#if defined(ARDUINO)
        char buffer[length];
#else
        std::vector<char> scratch(length > 0U ? length : 1U, '\0');
        char *const buffer = scratch.data();
#endif
        error = nvs_get_str(this->_handle, key, buffer, &length);
        if (error != ESP_OK)
        {
            failed("nvs_get_str fail", key, error);
            return String(defaultValue);
        }
        return Traits::copy(buffer);
    }

    // Preferences::getString(key, value, maxLen).
    size_t getString(const char *key, char *value, const size_t maxLen)
    {
        size_t length = 0U;
        if (!this->_started || key == NULL || value == NULL || maxLen == 0U) return 0U;
        esp_err_t error = nvs_get_str(this->_handle, key, NULL, &length);
        if (error != ESP_OK)
        {
            failed("nvs_get_str len fail", key, error);
            return 0U;
        }
        if (length > maxLen)
        {
            Traits::readFailed("not enough space in value", key, ESP_ERR_NVS_INVALID_LENGTH);
            return 0U;
        }
        error = nvs_get_str(this->_handle, key, value, &length);
        if (error != ESP_OK)
        {
            failed("nvs_get_str fail", key, error);
            return 0U;
        }
        return length;
    }

private:
    // The core's line for every failure, but for a key that isn't there (#45).
    static void failed(const char *what, const char *key, esp_err_t error)
    {
        if (error != ESP_ERR_NVS_NOT_FOUND) Traits::readFailed(what, key, error);
    }
};

#if defined(ARDUINO)
#include <Arduino.h>
#include <Preferences.h>
#include <esp_err.h>

struct NivaloArduinoPreferencesTraits
{
    static String copy(const char *text) { return String(text); }
    static void readFailed(const char *what, const char *key, esp_err_t error)
    {
        log_e("%s: %s %s", what, key, esp_err_to_name(error));
    }
};

// The provisioning store's and the setup code's Preferences.
typedef NivaloQuietPreferences<Preferences, NivaloArduinoPreferencesTraits> NivaloPreferences;
#endif

#endif

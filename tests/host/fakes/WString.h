// Host stand-in for Arduino's String (cores/esp32/WString.h), enough for the credential records
// (NivaloCredentials.cpp and the copy of main in the host tests) and for ArduinoJson's Arduino
// String support (ARDUINOJSON_ENABLE_ARDUINO_STRING): c_str(), length() and concat().
#ifndef NIVALO_HOST_FAKE_WSTRING_H
#define NIVALO_HOST_FAKE_WSTRING_H

#include <atomic>
#include <cstddef>
#include <string>

class String
{
public:
    String() {}
    String(const char *text) : _value(text == NULL ? "" : text) { copies()++; }
    String(const String &other) : _value(other._value), _invalid(other._invalid) { copies()++; }
    String &operator=(const String &other)
    {
        copies()++;
        _value = other._value;
        _invalid = other._invalid;
        return *this;
    }
    String &operator=(const char *text)
    {
        copies()++;
        _invalid = false;
        // As on the device, a copy that cannot be allocated leaves the string empty.
        int &remaining = assignmentsBeforeFailure();
        if (remaining == 0)
        {
            remaining = -1;
            _value.clear();
            return *this;
        }
        if (remaining > 0) --remaining;
        _value = text == NULL ? "" : text;
        return *this;
    }
    // Every copy that allocates on the device (construction from text, copy, assignment), counted
    // for tests that check a path makes none. Observation only.
    static std::atomic<long> &copies()
    {
        static std::atomic<long> count{0};
        return count;
    }
    // As a String that was moved from or whose allocation failed on the device: no buffer, so
    // c_str() is NULL and length() 0, until it is assigned again.
    void invalidate()
    {
        _value.clear();
        _invalid = true;
    }
    // Tests make a later assignment from text fail: assignmentsBeforeFailure() successful ones
    // first, then one failure; -1 never fails.
    static int &assignmentsBeforeFailure()
    {
        static int count = -1;
        return count;
    }

    unsigned int length() const { return static_cast<unsigned int>(_value.size()); }
    // As on the device: room for size bytes, so assigning that many allocates nothing more.
    bool reserve(unsigned int size)
    {
        _value.reserve(size);
        return true;
    }
    const char *c_str() const { return _invalid ? NULL : _value.c_str(); }
    // Tests make a later concat() fail as a failed allocation does on the device (Arduino-ESP32
    // leaves the string unchanged and returns false): concatsBeforeFailure() successful calls
    // first, then one failure; -1 never fails.
    static int &concatsBeforeFailure()
    {
        static int count = -1;
        return count;
    }
    bool concat(const char *text)
    {
        int &remaining = concatsBeforeFailure();
        if (remaining == 0)
        {
            remaining = -1;
            return false;
        }
        if (remaining > 0) --remaining;
        if (text != NULL) _value += text;
        return true;
    }
    String &operator+=(const char *text)
    {
        concat(text);
        return *this;
    }
    String &operator+=(const String &other)
    {
        _value += other._value;
        return *this;
    }
    char operator[](unsigned int index) const { return _value[index]; }
    bool operator==(const String &other) const { return _value == other._value; }
    bool operator==(const char *text) const { return _value == (text == NULL ? "" : text); }
    bool operator!=(const String &other) const { return !(*this == other); }
    bool operator!=(const char *text) const { return !(*this == text); }

private:
    std::string _value;
    bool _invalid = false;
};

#endif

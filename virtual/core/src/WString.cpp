// Arduino's String for the virtual board.
#include "WString.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const String emptyString;

namespace
{
std::string integerText(unsigned long long value, bool negative, unsigned char base)
{
    if (base < 2 || base > 36) base = 10;
    char digits[72];
    size_t at = sizeof(digits);
    digits[--at] = '\0';
    do
    {
        const unsigned digit = (unsigned)(value % base);
        digits[--at] = (char)(digit < 10 ? '0' + digit : 'a' + digit - 10);
        value /= base;
    } while (value != 0ULL);
    if (negative) digits[--at] = '-';
    return std::string(digits + at);
}

std::string signedText(long long value, unsigned char base)
{
    // Arduino prints a negative number with a minus sign in base 10 only; other bases show its bits.
    if (value < 0 && base == 10) return integerText(0ULL - (unsigned long long)value, true, base);
    return integerText((unsigned long long)value, false, base);
}

std::string decimalText(double value, unsigned int places)
{
    if (places > 17U) places = 17U;
    char text[64];
    snprintf(text, sizeof(text), "%.*f", (int)places, value);
    return std::string(text);
}
} // namespace

String::String(const char *cstr) : _buffer(cstr != nullptr ? cstr : "") {}
String::String(const char *cstr, unsigned int length) : _buffer(cstr != nullptr ? std::string(cstr, length) : "") {}
String::String(const String &str) : _buffer(str._buffer) {}
String::String(String &&rval) noexcept : _buffer(std::move(rval._buffer)) {}
String::String(const __FlashStringHelper *str) : String(reinterpret_cast<const char *>(str)) {}
String::String(char c) : _buffer(1, c) {}
String::String(unsigned char value, unsigned char base) : _buffer(integerText(value, false, base)) {}
// int and long are 32 bits on the board: a negative one in another base than 10 shows its 32 bits.
String::String(int value, unsigned char base) : _buffer(base == 10 ? signedText(value, base) : integerText((uint32_t)value, false, base)) {}
String::String(unsigned int value, unsigned char base) : _buffer(integerText(value, false, base)) {}
String::String(long value, unsigned char base) : _buffer(base == 10 ? signedText(value, base) : integerText((uint32_t)value, false, base)) {}
String::String(unsigned long value, unsigned char base) : _buffer(integerText(value, false, base)) {}
String::String(long long value, unsigned char base) : _buffer(signedText(value, base)) {}
String::String(unsigned long long value, unsigned char base) : _buffer(integerText(value, false, base)) {}
String::String(float value, unsigned int decimalPlaces) : _buffer(decimalText(value, decimalPlaces)) {}
String::String(double value, unsigned int decimalPlaces) : _buffer(decimalText(value, decimalPlaces)) {}

bool String::reserve(unsigned int size)
{
    _buffer.reserve(size);
    return true;
}

String &String::operator=(const String &rhs)
{
    if (this != &rhs) _buffer = rhs._buffer;
    return *this;
}

String &String::operator=(const char *cstr)
{
    _buffer = cstr != nullptr ? cstr : "";
    return *this;
}

String &String::operator=(const __FlashStringHelper *str) { return *this = reinterpret_cast<const char *>(str); }

String &String::operator=(String &&rval) noexcept
{
    _buffer = std::move(rval._buffer);
    return *this;
}

bool String::concat(const String &str)
{
    _buffer += str._buffer;
    return true;
}
bool String::concat(const char *cstr)
{
    if (cstr == nullptr) return false;
    _buffer += cstr;
    return true;
}
bool String::concat(const char *cstr, unsigned int length)
{
    if (cstr == nullptr) return false;
    _buffer.append(cstr, length);
    return true;
}
bool String::concat(char c)
{
    _buffer += c;
    return true;
}
bool String::concat(unsigned char num) { return concat(String(num)); }
bool String::concat(int num) { return concat(String(num)); }
bool String::concat(unsigned int num) { return concat(String(num)); }
bool String::concat(long num) { return concat(String(num)); }
bool String::concat(unsigned long num) { return concat(String(num)); }
bool String::concat(long long num) { return concat(String(num)); }
bool String::concat(unsigned long long num) { return concat(String(num)); }
bool String::concat(float num) { return concat(String(num)); }
bool String::concat(double num) { return concat(String(num)); }
bool String::concat(const __FlashStringHelper *str) { return concat(reinterpret_cast<const char *>(str)); }

int String::compareTo(const String &s) const { return strcmp(c_str(), s.c_str()); }

bool String::equals(const char *cstr) const { return cstr == nullptr ? _buffer.empty() : _buffer == cstr; }

bool String::equalsIgnoreCase(const String &s) const
{
    if (length() != s.length()) return false;
    for (size_t i = 0; i < _buffer.size(); ++i)
    {
        if (tolower((unsigned char)_buffer[i]) != tolower((unsigned char)s._buffer[i])) return false;
    }
    return true;
}

bool String::equalsConstantTime(const String &s) const
{
    if (length() != s.length()) return false;
    unsigned char difference = 0;
    for (size_t i = 0; i < _buffer.size(); ++i) difference |= (unsigned char)(_buffer[i] ^ s._buffer[i]);
    return difference == 0;
}

bool String::startsWith(const String &prefix) const { return startsWith(prefix, 0); }

bool String::startsWith(const String &prefix, unsigned int offset) const
{
    if (offset > length() || prefix.length() > length() - offset) return false;
    return _buffer.compare(offset, prefix.length(), prefix._buffer) == 0;
}

bool String::endsWith(const String &suffix) const
{
    if (suffix.length() > length()) return false;
    return _buffer.compare(length() - suffix.length(), suffix.length(), suffix._buffer) == 0;
}

char String::charAt(unsigned int index) const { return index < length() ? _buffer[index] : '\0'; }

void String::setCharAt(unsigned int index, char c)
{
    if (index < length()) _buffer[index] = c;
}

char String::operator[](unsigned int index) const { return charAt(index); }

char &String::operator[](unsigned int index)
{
    static char dummy;
    if (index >= length())
    {
        dummy = '\0';
        return dummy;
    }
    return _buffer[index];
}

void String::getBytes(unsigned char *buf, unsigned int bufsize, unsigned int index) const
{
    if (buf == nullptr || bufsize == 0U) return;
    if (index >= length())
    {
        buf[0] = 0;
        return;
    }
    unsigned int n = bufsize - 1U;
    if (n > length() - index) n = length() - index;
    memcpy(buf, _buffer.data() + index, n);
    buf[n] = 0;
}

int String::indexOf(char ch, unsigned int fromIndex) const
{
    if (fromIndex >= length()) return -1;
    const size_t at = _buffer.find(ch, fromIndex);
    return at == std::string::npos ? -1 : (int)at;
}

int String::indexOf(const String &str, unsigned int fromIndex) const
{
    if (fromIndex >= length()) return -1;
    const size_t at = _buffer.find(str._buffer, fromIndex);
    return at == std::string::npos ? -1 : (int)at;
}

int String::lastIndexOf(char ch) const { return length() == 0U ? -1 : lastIndexOf(ch, length() - 1U); }

int String::lastIndexOf(char ch, unsigned int fromIndex) const
{
    if (fromIndex >= length()) return -1;
    const size_t at = _buffer.rfind(ch, fromIndex);
    return at == std::string::npos ? -1 : (int)at;
}

int String::lastIndexOf(const String &str) const
{
    return str.length() > length() ? -1 : lastIndexOf(str, length() - str.length());
}

int String::lastIndexOf(const String &str, unsigned int fromIndex) const
{
    if (str.length() == 0U || str.length() > length() || fromIndex >= length()) return -1;
    const size_t at = _buffer.rfind(str._buffer, fromIndex);
    return at == std::string::npos ? -1 : (int)at;
}

String String::substring(unsigned int left, unsigned int right) const
{
    if (left > right)
    {
        const unsigned int swap = left;
        left = right;
        right = swap;
    }
    if (left >= length()) return String();
    if (right > length()) right = length();
    return String(_buffer.data() + left, right - left);
}

void String::replace(char find, char replace)
{
    for (char &c : _buffer)
    {
        if (c == find) c = replace;
    }
}

void String::replace(const String &find, const String &replace)
{
    if (find.length() == 0U) return;
    std::string result;
    size_t from = 0;
    for (size_t at; (at = _buffer.find(find._buffer, from)) != std::string::npos; from = at + find.length())
    {
        result.append(_buffer, from, at - from);
        result += replace._buffer;
    }
    result.append(_buffer, from, std::string::npos);
    _buffer.swap(result);
}

void String::remove(unsigned int index)
{
    if (index < length()) _buffer.erase(index);
}

void String::remove(unsigned int index, unsigned int count)
{
    if (index < length()) _buffer.erase(index, count);
}

void String::toLowerCase()
{
    for (char &c : _buffer) c = (char)tolower((unsigned char)c);
}

void String::toUpperCase()
{
    for (char &c : _buffer) c = (char)toupper((unsigned char)c);
}

void String::trim()
{
    size_t first = 0;
    while (first < _buffer.size() && isspace((unsigned char)_buffer[first])) ++first;
    size_t last = _buffer.size();
    while (last > first && isspace((unsigned char)_buffer[last - 1])) --last;
    _buffer = _buffer.substr(first, last - first);
}

long String::toInt() const { return atol(c_str()); }
float String::toFloat() const { return (float)atof(c_str()); }
double String::toDouble() const { return atof(c_str()); }

String operator+(const String &lhs, const String &rhs)
{
    String result(lhs);
    result.concat(rhs);
    return result;
}

#define NIVALO_VIRTUAL_STRING_PLUS(type)                                                                               \
    String operator+(const String &lhs, type rhs)                                                                      \
    {                                                                                                                  \
        String result(lhs);                                                                                            \
        result.concat(rhs);                                                                                            \
        return result;                                                                                                 \
    }

NIVALO_VIRTUAL_STRING_PLUS(const char *)
NIVALO_VIRTUAL_STRING_PLUS(char)
NIVALO_VIRTUAL_STRING_PLUS(int)
NIVALO_VIRTUAL_STRING_PLUS(unsigned int)
NIVALO_VIRTUAL_STRING_PLUS(long)
NIVALO_VIRTUAL_STRING_PLUS(unsigned long)
NIVALO_VIRTUAL_STRING_PLUS(long long)
NIVALO_VIRTUAL_STRING_PLUS(unsigned long long)
NIVALO_VIRTUAL_STRING_PLUS(float)
NIVALO_VIRTUAL_STRING_PLUS(double)
NIVALO_VIRTUAL_STRING_PLUS(const __FlashStringHelper *)

String operator+(const char *lhs, const String &rhs)
{
    String result(lhs);
    result.concat(rhs);
    return result;
}

String operator+(char lhs, const String &rhs)
{
    String result(lhs);
    result.concat(rhs);
    return result;
}

// Arduino's Print and Stream for the virtual board.
#include <Arduino.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

size_t Print::write(const char *str)
{
    return str == NULL ? 0U : write((const uint8_t *)str, strlen(str));
}

size_t Print::write(const uint8_t *buffer, size_t size)
{
    size_t n = 0;
    while (size-- > 0U)
    {
        if (write(*buffer++) == 0U) break;
        ++n;
    }
    return n;
}

size_t Print::printf(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    const size_t written = vprintf(format, args);
    va_end(args);
    return written;
}

size_t Print::printf(const __FlashStringHelper *ifsh, ...)
{
    va_list args;
    va_start(args, ifsh);
    const size_t written = vprintf(reinterpret_cast<const char *>(ifsh), args);
    va_end(args);
    return written;
}

size_t Print::vprintf(const char *format, va_list args)
{
    char small[128];
    va_list copy;
    va_copy(copy, args);
    const int length = vsnprintf(small, sizeof(small), format, copy);
    va_end(copy);
    if (length < 0) return 0U;
    size_t written;
    if ((size_t)length < sizeof(small))
    {
        written = write((const uint8_t *)small, (size_t)length);
    }
    else
    {
        char *large = (char *)malloc((size_t)length + 1U);
        if (large == NULL) return 0U;
        vsnprintf(large, (size_t)length + 1U, format, args);
        written = write((const uint8_t *)large, (size_t)length);
        free(large);
    }
    return written;
}

size_t Print::print(const __FlashStringHelper *ifsh) { return print(reinterpret_cast<const char *>(ifsh)); }
size_t Print::print(const String &s) { return write(s.c_str(), s.length()); }
size_t Print::print(const char str[]) { return write(str); }
size_t Print::print(char c) { return write((uint8_t)c); }
size_t Print::print(unsigned char b, int base) { return print((unsigned long)b, base); }
// int and long are 32 bits on the board: a negative one in another base than 10 shows its 32 bits.
size_t Print::print(int n, int base) { return base == 10 ? printSigned(n, base) : printSigned((uint32_t)n, base); }
size_t Print::print(unsigned int n, int base) { return print((unsigned long)n, base); }
size_t Print::print(long n, int base) { return base == 10 ? printSigned(n, base) : printSigned((uint32_t)n, base); }
size_t Print::print(long long n, int base) { return printSigned(n, base); }
size_t Print::print(unsigned long n, int base) { return base == 0 ? write((uint8_t)n) : printNumber(n, (uint8_t)base); }
size_t Print::print(unsigned long long n, int base)
{
    return base == 0 ? write((uint8_t)n) : printNumber(n, (uint8_t)base);
}
size_t Print::print(double n, int digits) { return printFloat(n, (uint8_t)digits); }
size_t Print::print(const Printable &x) { return x.printTo(*this); }

size_t Print::print(struct tm *timeinfo, const char *format)
{
    char text[64];
    if (timeinfo == NULL) return 0U;
    const size_t length = strftime(text, sizeof(text), format != NULL ? format : "%c", timeinfo);
    return write((const uint8_t *)text, length);
}

size_t Print::println(void) { return print("\r\n"); }

#define NIVALO_VIRTUAL_PRINTLN(type)                                                                                   \
    size_t Print::println(type value)                                                                                  \
    {                                                                                                                  \
        const size_t n = print(value);                                                                                 \
        return n + println();                                                                                          \
    }
#define NIVALO_VIRTUAL_PRINTLN_BASE(type)                                                                              \
    size_t Print::println(type value, int base)                                                                        \
    {                                                                                                                  \
        const size_t n = print(value, base);                                                                           \
        return n + println();                                                                                          \
    }

NIVALO_VIRTUAL_PRINTLN(const __FlashStringHelper *)
NIVALO_VIRTUAL_PRINTLN(const String &)
NIVALO_VIRTUAL_PRINTLN(const char *)
NIVALO_VIRTUAL_PRINTLN(char)
NIVALO_VIRTUAL_PRINTLN(const Printable &)
NIVALO_VIRTUAL_PRINTLN_BASE(unsigned char)
NIVALO_VIRTUAL_PRINTLN_BASE(int)
NIVALO_VIRTUAL_PRINTLN_BASE(unsigned int)
NIVALO_VIRTUAL_PRINTLN_BASE(long)
NIVALO_VIRTUAL_PRINTLN_BASE(unsigned long)
NIVALO_VIRTUAL_PRINTLN_BASE(long long)
NIVALO_VIRTUAL_PRINTLN_BASE(unsigned long long)
NIVALO_VIRTUAL_PRINTLN_BASE(double)

size_t Print::println(struct tm *timeinfo, const char *format)
{
    const size_t n = print(timeinfo, format);
    return n + println();
}

size_t Print::printSigned(long long n, int base)
{
    if (base == 0) return write((uint8_t)n);
    if (base == 10 && n < 0)
    {
        const size_t sign = print('-');
        return sign + printNumber(0ULL - (unsigned long long)n, 10);
    }
    return printNumber((unsigned long long)n, (uint8_t)base);
}

size_t Print::printNumber(unsigned long long n, uint8_t base)
{
    char buf[8 * sizeof(n) + 1];
    char *str = &buf[sizeof(buf) - 1];
    *str = '\0';
    if (base < 2) base = 10;
    do
    {
        const char c = (char)(n % base);
        n /= base;
        *--str = c < 10 ? c + '0' : c + 'A' - 10;
    } while (n != 0ULL);
    return write(str);
}

size_t Print::printFloat(double number, uint8_t digits)
{
    if (isnan(number)) return print("nan");
    if (isinf(number)) return print("inf");
    if (number > 4294967040.0 || number < -4294967040.0) return print("ovf");
    char text[48];
    snprintf(text, sizeof(text), "%.*f", (int)digits, number);
    return print(text);
}

int Stream::timedRead()
{
    _startMillis = millis();
    do
    {
        const int c = read();
        if (c >= 0) return c;
        delay(1);
    } while (millis() - _startMillis < _timeout);
    return -1;
}

int Stream::timedPeek()
{
    _startMillis = millis();
    do
    {
        const int c = peek();
        if (c >= 0) return c;
        delay(1);
    } while (millis() - _startMillis < _timeout);
    return -1;
}

int Stream::peekNextDigit()
{
    for (;;)
    {
        const int c = timedPeek();
        if (c < 0) return c;
        if (c == '-' || (c >= '0' && c <= '9')) return c;
        read();
    }
}

bool Stream::find(const char *target) { return findUntil(target, strlen(target), NULL, 0); }
bool Stream::find(const char *target, size_t length) { return findUntil(target, length, NULL, 0); }
bool Stream::find(char target) { return find(&target, 1); }
bool Stream::findUntil(const char *target, const char *terminator)
{
    return findUntil(target, strlen(target), terminator, strlen(terminator));
}

bool Stream::findUntil(const char *target, size_t targetLen, const char *terminator, size_t termLen)
{
    size_t index = 0;
    size_t termIndex = 0;
    if (targetLen == 0U) return true;
    for (int c; (c = timedRead()) > 0;)
    {
        if (c == target[index])
        {
            if (++index >= targetLen) return true;
        }
        else
        {
            index = 0;
        }
        if (termLen > 0U && c == terminator[termIndex])
        {
            if (++termIndex >= termLen) return false;
        }
        else
        {
            termIndex = 0;
        }
    }
    return false;
}

long Stream::parseInt()
{
    bool negative = false;
    long value = 0;
    int c = peekNextDigit();
    if (c < 0) return 0;
    do
    {
        if (c == '-') negative = true;
        else if (c >= '0' && c <= '9') value = value * 10 + c - '0';
        read();
        c = timedPeek();
    } while ((c >= '0' && c <= '9'));
    return negative ? -value : value;
}

float Stream::parseFloat()
{
    bool negative = false;
    bool fraction = false;
    long value = 0;
    float scale = 1.0f;
    int c = peekNextDigit();
    if (c < 0) return 0.0f;
    do
    {
        if (c == '-') negative = true;
        else if (c == '.') fraction = true;
        else if (c >= '0' && c <= '9')
        {
            value = value * 10 + c - '0';
            if (fraction) scale *= 0.1f;
        }
        read();
        c = timedPeek();
    } while ((c >= '0' && c <= '9') || (c == '.' && !fraction));
    const float result = fraction ? value * scale : (float)value;
    return negative ? -result : result;
}

size_t Stream::readBytes(char *buffer, size_t length)
{
    size_t count = 0;
    while (count < length)
    {
        const int c = timedRead();
        if (c < 0) break;
        *buffer++ = (char)c;
        ++count;
    }
    return count;
}

size_t Stream::readBytesUntil(char terminator, char *buffer, size_t length)
{
    size_t index = 0;
    while (index < length)
    {
        const int c = timedRead();
        if (c < 0 || c == terminator) break;
        *buffer++ = (char)c;
        ++index;
    }
    return index;
}

String Stream::readString()
{
    String ret;
    for (int c; (c = timedRead()) >= 0;) ret += (char)c;
    return ret;
}

String Stream::readStringUntil(char terminator)
{
    String ret;
    for (int c; (c = timedRead()) >= 0 && c != terminator;) ret += (char)c;
    return ret;
}

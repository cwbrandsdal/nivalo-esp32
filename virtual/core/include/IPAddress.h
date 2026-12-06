// Arduino's IPAddress (IPv4), for the virtual board.
#ifndef IPAddress_h
#define IPAddress_h

#include <stdint.h>

#include "Print.h"
#include "WString.h"

class IPAddress : public Printable
{
public:
    IPAddress() : _address{0, 0, 0, 0} {}
    IPAddress(uint8_t a, uint8_t b, uint8_t c, uint8_t d) : _address{a, b, c, d} {}
    IPAddress(uint32_t address)
    {
        for (int i = 0; i < 4; ++i) _address[i] = (uint8_t)(address >> (8 * i));
    }
    IPAddress(const uint8_t *address)
    {
        for (int i = 0; i < 4; ++i) _address[i] = address[i];
    }

    bool fromString(const char *address);
    bool fromString(const String &address) { return fromString(address.c_str()); }

    operator uint32_t() const
    {
        return (uint32_t)_address[0] | ((uint32_t)_address[1] << 8) | ((uint32_t)_address[2] << 16) |
               ((uint32_t)_address[3] << 24);
    }
    bool operator==(const IPAddress &addr) const { return (uint32_t)*this == (uint32_t)addr; }
    bool operator!=(const IPAddress &addr) const { return !(*this == addr); }
    uint8_t operator[](int index) const { return _address[index]; }
    uint8_t &operator[](int index) { return _address[index]; }

    virtual size_t printTo(Print &p) const;
    String toString() const;

private:
    uint8_t _address[4];
};

extern const IPAddress INADDR_NONE;

#endif

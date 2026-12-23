// OneWire on the virtual board's 1-Wire bus (OneWire.h).
#include <OneWire.h>

#include "../../check/CheckPins.h"

#include <string.h>

void OneWire::begin(uint8_t pin)
{
    _pin = pin;
    pinMode(pin, INPUT);
    reset_search();
}

uint8_t OneWire::reset(void)
{
    const bool present = nivaloVirtualOneWireReset(_pin);
    delayMicroseconds(960);
    return present ? 1 : 0;
}

void OneWire::write_bit(uint8_t v)
{
    (void)nivaloVirtualOneWireSlot(_pin, v & 1);
    delayMicroseconds((v & 1) != 0 ? 65 : 70);
}

uint8_t OneWire::read_bit(void)
{
    const int level = nivaloVirtualOneWireSlot(_pin, 1);
    delayMicroseconds(66);
    return (uint8_t)level;
}

void OneWire::write(uint8_t v, uint8_t)
{
    for (int bit = 0; bit < 8; ++bit) write_bit((uint8_t)((v >> bit) & 1));
}

void OneWire::write_bytes(const uint8_t *buf, uint16_t count, bool power)
{
    for (uint16_t i = 0; i < count; ++i) write(buf[i], power ? 1 : 0);
}

uint8_t OneWire::read(void)
{
    uint8_t value = 0;
    for (int bit = 0; bit < 8; ++bit) value = (uint8_t)(value | (read_bit() << bit));
    return value;
}

void OneWire::read_bytes(uint8_t *buf, uint16_t count)
{
    for (uint16_t i = 0; i < count; ++i) buf[i] = read();
}

void OneWire::select(const uint8_t rom[8])
{
    write(0x55);
    for (int i = 0; i < 8; ++i) write(rom[i]);
}

void OneWire::skip(void) { write(0xCC); }

void OneWire::depower(void) {}

void OneWire::reset_search()
{
    _lastDiscrepancy = 0;
    _lastFamilyDiscrepancy = 0;
    _lastDevice = false;
    memset(_rom, 0, sizeof(_rom));
}

void OneWire::target_search(uint8_t family_code)
{
    memset(_rom, 0, sizeof(_rom));
    _rom[0] = family_code;
    _lastDiscrepancy = 64;
    _lastFamilyDiscrepancy = 0;
    _lastDevice = false;
}

// Maxim's search (application note 187): bit by bit, a device's bit and its complement, then the direction taken.
bool OneWire::search(uint8_t *newAddr, bool search_mode)
{
    bool found = false;
    if (!_lastDevice && reset() != 0)
    {
        write(search_mode ? 0xF0 : 0xEC);
        uint8_t lastZero = 0;
        found = true;
        for (uint8_t number = 1; number <= 64; ++number)
        {
            const uint8_t index = (uint8_t)((number - 1) / 8);
            const uint8_t mask = (uint8_t)(1U << ((number - 1) % 8));
            const uint8_t bit = read_bit();
            const uint8_t complement = read_bit();
            if (bit != 0 && complement != 0)
            {
                found = false;
                break;
            }
            bool direction = bit != 0;
            if (bit == complement)
            {
                direction = number < _lastDiscrepancy ? (_rom[index] & mask) != 0 : number == _lastDiscrepancy;
                if (!direction)
                {
                    lastZero = number;
                    if (lastZero < 9) _lastFamilyDiscrepancy = lastZero;
                }
            }
            if (direction) _rom[index] = (uint8_t)(_rom[index] | mask);
            else _rom[index] = (uint8_t)(_rom[index] & ~mask);
            write_bit(direction ? 1 : 0);
        }
        if (found)
        {
            _lastDiscrepancy = lastZero;
            if (_lastDiscrepancy == 0) _lastDevice = true;
        }
    }
    if (!found || _rom[0] == 0)
    {
        reset_search();
        return false;
    }
    memcpy(newAddr, _rom, sizeof(_rom));
    return true;
}

uint8_t OneWire::crc8(const uint8_t *addr, uint8_t len)
{
    uint8_t crc = 0;
    while (len-- > 0)
    {
        uint8_t byte = *addr++;
        for (int bit = 0; bit < 8; ++bit)
        {
            const bool mix = ((crc ^ byte) & 0x01) != 0;
            crc = (uint8_t)(crc >> 1);
            if (mix) crc ^= 0x8C;
            byte = (uint8_t)(byte >> 1);
        }
    }
    return crc;
}

uint16_t OneWire::crc16(const uint8_t *input, uint16_t len, uint16_t crc)
{
    for (uint16_t i = 0; i < len; ++i)
    {
        crc ^= input[i];
        for (int bit = 0; bit < 8; ++bit) crc = (uint16_t)((crc & 1) != 0 ? (crc >> 1) ^ 0xA001 : crc >> 1);
    }
    return crc;
}

bool OneWire::check_crc16(const uint8_t *input, uint16_t len, const uint8_t *inverted_crc, uint16_t crc)
{
    crc = (uint16_t)~crc16(input, len, crc);
    return (crc & 0xFF) == inverted_crc[0] && (crc >> 8) == inverted_crc[1];
}

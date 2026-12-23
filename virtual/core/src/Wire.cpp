// TwoWire on the virtual board's I2C bus (Wire.h).
#include <Wire.h>

#include "../../check/CheckWire.h"

#include <NivaloVirtualBoard.h>
#include <pins_arduino.h>

#include <stdio.h>
#include <string.h>

TwoWire Wire(0);
#if SOC_I2C_NUM > 1
TwoWire Wire1(1);
#endif

// The C6's second bus is its LP I2C, whose pins are fixed: it starts only on GPIO6 and GPIO7 (SDA1, SCL1), as
// ESP-IDF's driver allows, and says so once otherwise. Its pins resolve as Arduino's initPins() does: the ones given,
// else the ones set before, else SDA1 and SCL1. Every other bus starts on any pins, as before.
bool TwoWire::begin(int sda, int scl, uint32_t frequency)
{
#if defined(CONFIG_IDF_TARGET_ESP32C6)
    if (_bus == 1U)
    {
        if (sda < 0) sda = _sda >= 0 ? _sda : SDA1;
        if (scl < 0) scl = _scl >= 0 ? _scl : SCL1;
        _sda = sda;
        _scl = scl;
        if (sda != SDA1 || scl != SCL1)
        {
            static bool said = false;
            if (!said)
            {
                said = true;
                char line[128];
                snprintf(line, sizeof(line),
                         "[virtual board] Wire1: the ESP32-C6's LP I2C is on SDA %d and SCL %d only, not %d and %d\r\n",
                         SDA1, SCL1, sda, scl);
                nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(line), strlen(line));
            }
            return false;
        }
    }
#else
    (void)sda;
    (void)scl;
#endif
    if (frequency > 0U) _clock = frequency;
    return true;
}

bool TwoWire::end() { return true; }

void TwoWire::beginTransmission(uint8_t address)
{
    _transmitting = true;
    _txAddress = address;
    _txLength = 0U;
    _txOverflow = false;
}

size_t TwoWire::write(uint8_t value) { return write(&value, 1U); }

size_t TwoWire::write(const uint8_t *data, size_t size)
{
    if (!_transmitting || data == nullptr) return 0U;
    size_t taken = 0U;
    while (taken < size && _txLength < sizeof(_tx)) _tx[_txLength++] = data[taken++];
    if (taken < size) _txOverflow = true;
    return taken;
}

uint8_t TwoWire::endTransmission(bool)
{
    if (!_transmitting) return 4U;
    _transmitting = false;
    if (_txOverflow) return 1U;
    return nivaloVirtualI2cWrite(_bus, _txAddress, _tx, _txLength) ? 0U : 2U;
}

size_t TwoWire::requestFrom(uint16_t address, size_t size, bool)
{
    _rxIndex = 0U;
    _rxLength = 0U;
    if (size > sizeof(_rx)) size = sizeof(_rx);
    _rxLength = nivaloVirtualI2cRead(_bus, (uint8_t)address, _rx, size);
    return _rxLength;
}

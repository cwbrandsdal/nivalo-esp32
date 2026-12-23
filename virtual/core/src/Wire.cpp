// TwoWire on the virtual board's I2C bus (Wire.h).
#include <Wire.h>

#include "../../check/CheckWire.h"

#include <string.h>

TwoWire Wire(0);
#if SOC_I2C_NUM > 1
TwoWire Wire1(1);
#endif

bool TwoWire::begin(int, int, uint32_t frequency)
{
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

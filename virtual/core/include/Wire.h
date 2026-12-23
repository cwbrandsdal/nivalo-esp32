// I2C on the virtual board: Arduino-ESP32 4.0.0's TwoWire, on the virtual board's bus (virtual/check/CheckWire.h). In
// check mode the file's sensors answer at their addresses; otherwise nothing is on the bus, every address goes
// unanswered, and one serial line says so per address.
#ifndef TwoWire_h
#define TwoWire_h

#include <Arduino.h>
#include <Stream.h>
#include <soc/soc_caps.h>

#include <stddef.h>
#include <stdint.h>

#ifndef I2C_BUFFER_LENGTH
#define I2C_BUFFER_LENGTH 128
#endif

class TwoWire : public Stream
{
public:
    explicit TwoWire(uint8_t bus) : _bus(bus) {}

    bool begin(int sda = -1, int scl = -1, uint32_t frequency = 0U);
    bool end();
    // The pins begin() takes when it is given none (Arduino's initPins()).
    bool setPins(int sda, int scl)
    {
        _sda = sda;
        _scl = scl;
        return true;
    }
    bool setClock(uint32_t frequency)
    {
        _clock = frequency;
        return true;
    }
    uint32_t getClock() { return _clock; }
    void setTimeOut(uint16_t timeOutMillis) { _timeOut = timeOutMillis; }
    uint16_t getTimeOut() { return _timeOut; }
    size_t setBufferSize(size_t) { return I2C_BUFFER_LENGTH; }

    void beginTransmission(uint8_t address);
    void beginTransmission(int address) { beginTransmission((uint8_t)address); }
    void beginTransmission(uint16_t address) { beginTransmission((uint8_t)address); }
    // 0 sent, 1 too long for the buffer, 2 address not acknowledged.
    uint8_t endTransmission(bool sendStop);
    uint8_t endTransmission() { return endTransmission(true); }

    size_t requestFrom(uint16_t address, size_t size, bool sendStop);
    uint8_t requestFrom(uint8_t address, uint8_t size, uint8_t sendStop)
    {
        return (uint8_t)requestFrom((uint16_t)address, (size_t)size, sendStop != 0U);
    }
    uint8_t requestFrom(uint8_t address, uint8_t size) { return requestFrom(address, size, (uint8_t)1U); }
    uint8_t requestFrom(int address, int size) { return requestFrom((uint8_t)address, (uint8_t)size, (uint8_t)1U); }
    uint8_t requestFrom(int address, int size, int sendStop)
    {
        return requestFrom((uint8_t)address, (uint8_t)size, (uint8_t)sendStop);
    }

    size_t write(uint8_t value) override;
    size_t write(const uint8_t *data, size_t size) override;
    using Print::write;
    int available() override { return (int)(_rxLength - _rxIndex); }
    int read() override { return _rxIndex < _rxLength ? _rx[_rxIndex++] : -1; }
    int peek() override { return _rxIndex < _rxLength ? _rx[_rxIndex] : -1; }
    void flush() override {}

private:
    uint8_t _bus;
    int _sda = -1;
    int _scl = -1;
    uint32_t _clock = 100000U;
    uint16_t _timeOut = 50U;
    bool _transmitting = false;
    uint8_t _txAddress = 0U;
    uint8_t _tx[I2C_BUFFER_LENGTH];
    size_t _txLength = 0U;
    bool _txOverflow = false;
    uint8_t _rx[I2C_BUFFER_LENGTH];
    size_t _rxLength = 0U;
    size_t _rxIndex = 0U;
};

extern TwoWire Wire;
#if SOC_I2C_NUM > 1
extern TwoWire Wire1;
#endif

#endif

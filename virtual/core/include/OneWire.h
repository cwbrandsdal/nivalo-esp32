// OneWire on the virtual board: the class of Paul Stoffregen's OneWire 2.3.8, which DallasTemperature and sketches
// call, on the virtual board's 1-Wire bus (virtual/check/CheckPins.h) instead of the chip's GPIO registers. Each call
// takes as long as the library's own time slots (a reset 960 us, a bit 65 to 70 us). In check mode the file's DS18B20
// answers on its pin; otherwise nothing does, and one serial line says so per pin. A board build uses the real OneWire.
#ifndef OneWire_h
#define OneWire_h

#ifdef __cplusplus

#include <Arduino.h>

#include <stdint.h>

// The library's switches. They only hide declarations here: the virtual board always has every part.
#ifndef ONEWIRE_SEARCH
#define ONEWIRE_SEARCH 1
#endif
#ifndef ONEWIRE_CRC
#define ONEWIRE_CRC 1
#endif
#ifndef ONEWIRE_CRC8_TABLE
#define ONEWIRE_CRC8_TABLE 1
#endif
#ifndef ONEWIRE_CRC16
#define ONEWIRE_CRC16 1
#endif

class OneWire
{
public:
    OneWire() {}
    OneWire(uint8_t pin) { begin(pin); }
    void begin(uint8_t pin);
    // A reset: 1 when a device answers with its presence pulse.
    uint8_t reset(void);
    void select(const uint8_t rom[8]);
    void skip(void);
    // A byte, least significant bit first. power (parasitic power after it) has no effect: devices are externally
    // powered.
    void write(uint8_t v, uint8_t power = 0);
    void write_bytes(const uint8_t *buf, uint16_t count, bool power = 0);
    uint8_t read(void);
    void read_bytes(uint8_t *buf, uint16_t count);
    void write_bit(uint8_t v);
    uint8_t read_bit(void);
    void depower(void);
#if ONEWIRE_SEARCH
    void reset_search();
    void target_search(uint8_t family_code);
    // The next device's ROM (the Maxim search, or with search_mode false the alarm search); false when none is left.
    bool search(uint8_t *newAddr, bool search_mode = true);
#endif
#if ONEWIRE_CRC
    static uint8_t crc8(const uint8_t *addr, uint8_t len);
#if ONEWIRE_CRC16
    static bool check_crc16(const uint8_t *input, uint16_t len, const uint8_t *inverted_crc, uint16_t crc = 0);
    static uint16_t crc16(const uint8_t *input, uint16_t len, uint16_t crc = 0);
#endif
#endif

private:
    int _pin = -1;
    uint8_t _rom[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t _lastDiscrepancy = 0;
    uint8_t _lastFamilyDiscrepancy = 0;
    bool _lastDevice = false;
};

#endif // __cplusplus
#endif // OneWire_h

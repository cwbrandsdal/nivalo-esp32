// The I2C bus of the virtual board (Wire.h) and the chips on it in check mode, as their real libraries see them:
// register by register, or command by command (checks/grammar.md, "Parts, fields and units"). Outside check mode
// only a device run's wiring is (CheckInputs.h), on the board's clock: every other address is unanswered.
#ifndef NIVALO_CHECK_WIRE_H
#define NIVALO_CHECK_WIRE_H

#include <stddef.h>
#include <stdint.h>

#include <string>

// A chip of the file, at its address.
void nivaloCheckWireAttach(const std::string &sensor, const std::string &part, int address);
// A field's new value, in its unit (checks/grammar.md), from that moment of the sketch's time.
void nivaloCheckWireSet(const std::string &sensor, const std::string &field, double value, uint64_t now);

// The bus, for TwoWire: a write transaction (false when nothing acknowledges it) and a read (the bytes read, 0 when
// nothing acknowledges it). bus is 0 for Wire, 1 for Wire1.
bool nivaloVirtualI2cWrite(int bus, uint8_t address, const uint8_t *data, size_t length);
size_t nivaloVirtualI2cRead(int bus, uint8_t address, uint8_t *data, size_t length);

// The Bosch compensation the Adafruit libraries use (integer forms of the datasheet), for the model and its test.
struct NivaloBoschTrims
{
    uint16_t t1;
    int16_t t2, t3;
    uint16_t p1;
    int16_t p2, p3, p4, p5, p6, p7, p8, p9;
    uint8_t h1;
    int16_t h2;
    uint8_t h3;
    int16_t h4, h5;
    int8_t h6;
};
extern const NivaloBoschTrims NivaloBoschModelTrims;
int32_t nivaloBoschTemperature(const NivaloBoschTrims &trims, int32_t adcT, int32_t *tFine); // centi-degrees
double nivaloBoschPressure(const NivaloBoschTrims &trims, int32_t adcP, int32_t tFine);       // Pa
double nivaloBoschHumidity(const NivaloBoschTrims &trims, int32_t adcH, int32_t tFine);       // %RH
// The raw codes the compensation turns into the values closest to these (C, hPa, %RH).
void nivaloBoschRaw(const NivaloBoschTrims &trims, double celsius, double hectopascal, double humidity, int32_t *adcT,
                    int32_t *adcP, int32_t *adcH);

#endif

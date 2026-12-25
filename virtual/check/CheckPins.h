// The sensors on a pin of their own in check mode (checks/grammar.md, "Parts, fields and units"): a DS18B20 on the
// virtual board's 1-Wire bus (OneWire.h) and a DHT22 answering the board's start signal with levels that
// digitalRead() counts. Outside check mode only a device run's wiring is (CheckInputs.h), on the board's clock: every
// other 1-Wire reset goes unanswered, and one serial line says so per pin.
#ifndef NIVALO_CHECK_PINS_H
#define NIVALO_CHECK_PINS_H

#include <stdint.h>

#include <string>

// A sensor of the file, on its pin.
void nivaloCheckPinsAttach(const std::string &sensor, const std::string &part, int pin);
// A field's new value, in its unit (checks/grammar.md), from that moment of the sketch's time.
void nivaloCheckPinsSet(const std::string &sensor, const std::string &field, double value, uint64_t now);
// What the board shows on a pin, at every change (driven low: an output at 0).
void nivaloCheckPinsShown(int pin, bool drivenLow, uint64_t now);
// A digital read of a pin the board doesn't drive: the sensor's level, or false when no sensor is on the pin.
bool nivaloCheckPinsLevel(int pin, int *level, uint64_t now);
// An analog read of a pin: on a sensor's pin, whose voltage isn't simulated, the check ends, naming pin and sensor.
void nivaloCheckPinsAnalog(int pin);

// The 1-Wire bus, for OneWire: a reset (true when a device answers with its presence pulse), and one time slot in
// which the board writes bit (1 also reads it): the line's level in the slot.
bool nivaloVirtualOneWireReset(int pin);
int nivaloVirtualOneWireSlot(int pin, int bit);

#endif

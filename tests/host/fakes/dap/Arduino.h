// Host stand-in for <Arduino.h> as the Adafruit DAP fork's driver uses it (test_dap_transfer.cpp): a
// clock that only delay() moves. yield() doesn't sleep (on the ESP32 it leaves the idle task starved), so a
// wait that only yields never times out here and the test hangs.
#ifndef NIVALO_HOST_FAKE_DAP_ARDUINO_H
#define NIVALO_HOST_FAKE_DAP_ARDUINO_H

#include <algorithm>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

using std::min;

inline uint32_t &nivaloFakeMillis()
{
    static uint32_t now = 0U;
    return now;
}

inline uint32_t millis() { return nivaloFakeMillis(); }
inline void delay(uint32_t ms) { nivaloFakeMillis() += ms; }
inline void yield() {}
inline void noInterrupts() {}
inline void interrupts() {}

// The pin functions dap_config.h names; the fake transport never drives a pin.
#define LOW 0
#define HIGH 1
#define INPUT 0x01
#define OUTPUT 0x03
#define INPUT_PULLUP 0x05
#define LED_BUILTIN 2
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
inline int digitalRead(int) { return 0; }

#endif

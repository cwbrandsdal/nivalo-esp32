#ifndef NIVALO_STATUS_PIXEL_H
#define NIVALO_STATUS_PIXEL_H

#include <Arduino.h>

#include "NivaloBoard.h"

// A board profile (NivaloBoard.h) has no status pixel unless the build turns one on with its pin.
// Without a profile the pixel stays on GPIO27 by default, as before.
#ifndef NIVALO_STATUS_NEOPIXEL_ENABLED
#if NIVALO_BOARD_PROFILE_SELECTED
#define NIVALO_STATUS_NEOPIXEL_ENABLED 0
#else
#define NIVALO_STATUS_NEOPIXEL_ENABLED 1
#endif
#endif

#if NIVALO_STATUS_NEOPIXEL_ENABLED && NIVALO_BOARD_PROFILE_SELECTED && !defined(NIVALO_STATUS_NEOPIXEL_PIN)
#error "The board profile has no status pixel: set NIVALO_STATUS_NEOPIXEL_PIN to the pixel's GPIO, or NIVALO_STATUS_NEOPIXEL_ENABLED=0"
#endif

#ifndef NIVALO_STATUS_NEOPIXEL_PIN
#define NIVALO_STATUS_NEOPIXEL_PIN 27
#endif

#if NIVALO_STATUS_NEOPIXEL_ENABLED
#include <Adafruit_NeoPixel.h>
#endif

class NivaloStatusPixel
{
public:
    NivaloStatusPixel();
    void begin();
    void set(uint8_t red, uint8_t green, uint8_t blue);
    void pulse();
    void rainbow(uint8_t waitMs);

private:
#if NIVALO_STATUS_NEOPIXEL_ENABLED
    uint32_t wheel(uint8_t position);
    Adafruit_NeoPixel _strip;
    uint8_t _brightness = 10U;
    uint8_t _maxBrightness = 15U;
    uint8_t _loopCount = 0U;
    bool _increasing = true;
#endif
};

#endif

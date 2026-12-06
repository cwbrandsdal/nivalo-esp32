#ifndef NIVALO_STATUS_PIXEL_H
#define NIVALO_STATUS_PIXEL_H

#include <Arduino.h>

#include "NivaloBoard.h"

// A board profile (NivaloBoard.h) has no status pixel unless the build turns one on with its pin.
// Without a profile the pixel stays on GPIO27 by default, as before, for direct NivaloDevice users;
// the build profile (nivaloApplyBuildProfile()) still switches it off at runtime unless the build
// names it (NIVALO_BUILD_STATUS_PIXEL). The _DEFAULTED markers tell the build profile which of
// these values the build set itself.
#ifndef NIVALO_STATUS_NEOPIXEL_ENABLED
#define NIVALO_STATUS_NEOPIXEL_ENABLED_DEFAULTED 1
#if NIVALO_BOARD_PROFILE_SELECTED
#define NIVALO_STATUS_NEOPIXEL_ENABLED 0
#else
#define NIVALO_STATUS_NEOPIXEL_ENABLED 1
#endif
#endif

// The virtual board has no status pixel: one layout of this class, whatever board flags a recipe sets, so a
// sketch file and the precompiled SDK always agree on NivaloDevice's size (README, "Virtual board").
#if defined(NIVALO_VIRTUAL_BOARD)
#undef NIVALO_STATUS_NEOPIXEL_ENABLED
#define NIVALO_STATUS_NEOPIXEL_ENABLED 0
#endif

#if NIVALO_STATUS_NEOPIXEL_ENABLED && NIVALO_BOARD_PROFILE_SELECTED && !defined(NIVALO_STATUS_NEOPIXEL_PIN)
#error "The board profile has no status pixel: set NIVALO_STATUS_NEOPIXEL_PIN to the pixel's GPIO, or NIVALO_STATUS_NEOPIXEL_ENABLED=0"
#endif

#ifndef NIVALO_STATUS_NEOPIXEL_PIN
#define NIVALO_STATUS_NEOPIXEL_PIN_DEFAULTED 1
#define NIVALO_STATUS_NEOPIXEL_PIN 27
#endif

#if NIVALO_STATUS_NEOPIXEL_ENABLED
#include <Adafruit_NeoPixel.h>
#endif

class NivaloStatusPixel
{
public:
    NivaloStatusPixel() {}
    ~NivaloStatusPixel();
    NivaloStatusPixel(const NivaloStatusPixel &) = delete;
    NivaloStatusPixel &operator=(const NivaloStatusPixel &) = delete;
    // false before begin(): the pixel is never constructed and its pin never touched.
    void setEnabled(bool enabled) { _enabled = enabled; }
    // Constructs the pixel on its pin, once, unless disabled. Until then the others do nothing.
    void begin();
    void set(uint8_t red, uint8_t green, uint8_t blue);
    void pulse();
    void rainbow(uint8_t waitMs);

private:
    bool _enabled = true;
#if NIVALO_STATUS_NEOPIXEL_ENABLED
    uint32_t wheel(uint8_t position);
    // Constructed in _storage by begin(); NULL until then.
    Adafruit_NeoPixel *_strip = NULL;
    alignas(Adafruit_NeoPixel) unsigned char _storage[sizeof(Adafruit_NeoPixel)];
    uint8_t _brightness = 10U;
    uint8_t _maxBrightness = 15U;
    uint8_t _loopCount = 0U;
    bool _increasing = true;
#endif
};

#endif

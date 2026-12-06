// SPI isn't available on the virtual board. Only the SDK's bridge (unused on a virtual device) includes this header:
// its own file for the declarations, with NIVALO_VIRTUAL_SDK_INTERNAL_SPI set for that one include, and its header,
// which sketches see through NivaloDevice.h, with NIVALO_VIRTUAL_SDK_HIDDEN_SPI, which declares nothing. Any other
// include gets this error at its line, before the include guard, so a sketch that includes it after the SDK has is
// refused too, while its board build still uses SPI.
#if !defined(NIVALO_VIRTUAL_SDK_HIDDEN_SPI)
#if !defined(NIVALO_VIRTUAL_SDK_INTERNAL_SPI)
#error "SPI isn't available on the virtual device; the board build still uses it"
#endif

#ifndef _SPI_H_INCLUDED
#define _SPI_H_INCLUDED

#include <Arduino.h>

#define SPI_MODE0 0
#define SPI_MODE1 1
#define SPI_MODE2 2
#define SPI_MODE3 3

class SPISettings
{
public:
    SPISettings() {}
    SPISettings(uint32_t, uint8_t, uint8_t) {}
};

class SPIClass
{
public:
    explicit SPIClass(uint8_t = 0) {}
    void begin(int8_t = -1, int8_t = -1, int8_t = -1, int8_t = -1) {}
    void end() {}
    void beginTransaction(SPISettings) {}
    void endTransaction() {}
    uint8_t transfer(uint8_t) { return 0; }
    void transferBytes(const uint8_t *, uint8_t *out, uint32_t size)
    {
        for (uint32_t i = 0; out != nullptr && i < size; ++i) out[i] = 0;
    }
    void setFrequency(uint32_t) {}
};

#ifndef FSPI
#define FSPI 1
#endif
#ifndef HSPI
#define HSPI 2
#endif
#ifndef VSPI
#define VSPI 3
#endif

extern SPIClass SPI;

#endif
#endif

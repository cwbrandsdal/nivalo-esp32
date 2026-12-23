// SPI isn't available on the virtual board. A sketch's own include of this header is refused at its line, before the
// include guard, so one that includes it after the SDK has is refused too, while its board build still uses SPI. A
// library's header may include it (Adafruit BusIO's does, for sensors it also drives over I2C): it gets the
// declarations, and in check mode any use of SPI ends the check, saying so (virtual/check/CheckMode.h); otherwise
// the serial view says once that nothing is on the bus. The SDK's bridge includes it with
// NIVALO_VIRTUAL_SDK_INTERNAL_SPI for its own file, and its header, which sketches see through NivaloDevice.h, with
// NIVALO_VIRTUAL_SDK_HIDDEN_SPI, which declares nothing.
#if !defined(NIVALO_VIRTUAL_SDK_HIDDEN_SPI)
#if !defined(NIVALO_VIRTUAL_SDK_INTERNAL_SPI) && __INCLUDE_LEVEL__ <= 1
#error "SPI isn't available on the virtual device; the board build still uses it"
#endif

#ifndef _SPI_H_INCLUDED
#define _SPI_H_INCLUDED

#include <Arduino.h>

#define SPI_MODE0 0
#define SPI_MODE1 1
#define SPI_MODE2 2
#define SPI_MODE3 3
#define SPI_LSBFIRST 0
#define SPI_MSBFIRST 1

// A use of SPI: in check mode the check ends here (Peripherals.cpp).
void nivaloVirtualSpiUsed();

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
    void begin(int8_t = -1, int8_t = -1, int8_t = -1, int8_t = -1) { nivaloVirtualSpiUsed(); }
    void end() {}
    void beginTransaction(SPISettings) { nivaloVirtualSpiUsed(); }
    void endTransaction() {}
    uint8_t transfer(uint8_t)
    {
        nivaloVirtualSpiUsed();
        return 0;
    }
    void transfer(void *data, uint32_t size)
    {
        nivaloVirtualSpiUsed();
        for (uint32_t i = 0; data != nullptr && i < size; ++i) static_cast<uint8_t *>(data)[i] = 0;
    }
    void transferBytes(const uint8_t *, uint8_t *out, uint32_t size)
    {
        nivaloVirtualSpiUsed();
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

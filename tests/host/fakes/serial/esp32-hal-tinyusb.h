// Host stand-in for Arduino-ESP32's esp32-hal-tinyusb.h: TinyUSB as the SDK's writer drives CDC
// interface 0 (NivaloSerialPorts.cpp). Mounted while USB runs, the core's task enumerates it and a host
// has it; what is written reaches the host at once.
#ifndef NIVALO_HOST_FAKE_TINYUSB_H
#define NIVALO_HOST_FAKE_TINYUSB_H

#include "Arduino.h"

inline bool tud_inited() { return board.tinyUsbRunning; }
inline bool tud_mounted() { return board.tinyUsbRunning && board.usbTask && board.hostAttached; }
inline bool tud_ready() { return tud_mounted(); }
inline uint32_t tud_cdc_n_write_available(uint8_t) { return 64U; }
inline uint32_t tud_cdc_n_write(uint8_t, const void *data, uint32_t size)
{
    board.usbWire.append(static_cast<const char *>(data), size);
    return size;
}
inline uint32_t tud_cdc_n_write_flush(uint8_t) { return 0U; }

#endif

#ifndef NIVALO_SERIAL_PORTS_H
#define NIVALO_SERIAL_PORTS_H

// The serial streams the SDK serves by default (README, "Setup over USB"). What Serial is depends
// on build-wide flags in Arduino-ESP32 2.0.17:
//
//   Chip and flags                                       Serial                 UART0
//   ESP32, or any chip with ARDUINO_USB_CDC_ON_BOOT off   UART0 (HardwareSerial)  Serial
//   S3 or C3, ARDUINO_USB_MODE=1, CDC on boot            USB Serial/JTAG (HWCDC) Serial0
//   S2 (or S3), ARDUINO_USB_MODE=0, CDC on boot          TinyUSB CDC (USBCDC)    Serial0
//
// With CDC on boot the SDK serves both: the chip's own USB, for boards whose USB connector is wired
// to it, and UART0, for a USB-to-UART bridge or a 3.3 V adapter. Without it, Serial (UART0) only.

#include <Arduino.h>

#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
#if defined(CONFIG_IDF_TARGET_ESP32S2) || defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32C3)
#define NIVALO_SERIAL_NATIVE_USB 1
#else
#error "ARDUINO_USB_CDC_ON_BOOT needs a chip with its own USB (ESP32-S2, S3 or C3); the original ESP32 has none: remove the flag"
#endif
#else
#define NIVALO_SERIAL_NATIVE_USB 0
#endif

// The protocol's speed. On USB it is only the line coding the host sets.
static const unsigned long NivaloSerialBaud = 115200UL;

// The streams, Serial first; returns how many (1 or 2).
inline size_t nivaloStockSerialStreams(Stream *streams[2])
{
    streams[0] = &Serial;
#if NIVALO_SERIAL_NATIVE_USB
    streams[1] = &Serial0;
    return 2U;
#else
    streams[1] = NULL;
    return 1U;
#endif
}

// UART0 when it is not Serial, else NULL.
inline Print *nivaloSerialUart0()
{
#if NIVALO_SERIAL_NATIVE_USB
    return &Serial0;
#else
    return NULL;
#endif
}

// Starts every stock stream; never waits for a USB host. With TinyUSB the core has started Serial
// before setup(), and this changes nothing there.
inline void nivaloBeginStockSerial()
{
    Serial.begin(NivaloSerialBaud);
#if NIVALO_SERIAL_NATIVE_USB
    Serial0.begin(NivaloSerialBaud);
#endif
}

// Sends what the stock streams hold, before a restart. Each stream bounds its own wait.
inline void nivaloFlushStockSerial()
{
    Serial.flush();
#if NIVALO_SERIAL_NATIVE_USB
    Serial0.flush();
#endif
}

#endif

#ifndef NIVALO_SERIAL_FLAGS_H
#define NIVALO_SERIAL_FLAGS_H

// Which serial ports a build has, from its build-wide flags (NivaloSerialPorts.h has the table), and
// the combinations that fail the build. Preprocessor only, after the chip's sdkconfig
// (CONFIG_IDF_TARGET_*), so the host tests compile it with each combination (serial_flags_probe.cpp).
//
// NIVALO_SDK_USB_CDC=1: the SDK starts the ESP32-S2's USB itself, after giving its CDC a receive queue
// for a whole request. That needs a core that starts no USB before setup(): CDC, MSC and DFU on boot
// off, since any of them makes the core call USB.begin() first (Arduino-ESP32 4.0.0, USB.h's
// ARDUINO_USB_ON_BOOT and main.cpp), and TinyUSB (ARDUINO_USB_MODE=0), the S2's only USB.

#if defined(NIVALO_SDK_USB_CDC) && NIVALO_SDK_USB_CDC
#if !defined(CONFIG_IDF_TARGET_ESP32S2)
#error "NIVALO_SDK_USB_CDC is for the ESP32-S2: the SDK starts its TinyUSB CDC"
#elif defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
#error "NIVALO_SDK_USB_CDC needs ARDUINO_USB_CDC_ON_BOOT=0: the SDK, not the core, starts the S2's USB"
#elif defined(ARDUINO_USB_MSC_ON_BOOT) && ARDUINO_USB_MSC_ON_BOOT
#error "NIVALO_SDK_USB_CDC needs ARDUINO_USB_MSC_ON_BOOT=0: with it the core starts the S2's USB before setup()"
#elif defined(ARDUINO_USB_DFU_ON_BOOT) && ARDUINO_USB_DFU_ON_BOOT
#error "NIVALO_SDK_USB_CDC needs ARDUINO_USB_DFU_ON_BOOT=0: with it the core starts the S2's USB before setup()"
#elif defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE
#error "NIVALO_SDK_USB_CDC needs ARDUINO_USB_MODE=0 (TinyUSB, the S2's only USB)"
#endif
#define NIVALO_SERIAL_SDK_USB 1
#else
#define NIVALO_SERIAL_SDK_USB 0
#endif

#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
#if defined(CONFIG_IDF_TARGET_ESP32S2) || defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32C3) || \
    defined(CONFIG_IDF_TARGET_ESP32C6)
#define NIVALO_SERIAL_NATIVE_USB 1
#else
#error "ARDUINO_USB_CDC_ON_BOOT needs a chip with its own USB (ESP32-S2, S3, C3 or C6); the original ESP32 has none: remove the flag"
#endif
#else
#define NIVALO_SERIAL_NATIVE_USB 0
#endif
// Serial is the core's TinyUSB CDC.
#if NIVALO_SERIAL_NATIVE_USB && !(defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE)
#define NIVALO_SERIAL_CORE_TINYUSB 1
#else
#define NIVALO_SERIAL_CORE_TINYUSB 0
#endif
// The chip's USB is a TinyUSB CDC, the core's or the SDK's: the SDK writes it through NivaloUsbTxQueue.
#define NIVALO_SERIAL_TINYUSB (NIVALO_SERIAL_CORE_TINYUSB || NIVALO_SERIAL_SDK_USB)
// UART0 can be served besides the chip's USB.
#define NIVALO_SERIAL_TWO_PORTS (NIVALO_SERIAL_NATIVE_USB || NIVALO_SERIAL_SDK_USB)

#endif

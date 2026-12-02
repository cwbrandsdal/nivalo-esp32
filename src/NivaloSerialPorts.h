#ifndef NIVALO_SERIAL_PORTS_H
#define NIVALO_SERIAL_PORTS_H

// The serial streams the SDK serves by default (README, "Setup over USB"). What Serial is depends
// on build-wide flags in Arduino-ESP32 2.0.17:
//
//   Chip and flags                                       Serial                   UART0    The chip's USB
//   ESP32, or CDC on boot off                            UART0 (HardwareSerial)   Serial   not served
//   S3 or C3, ARDUINO_USB_MODE=1, CDC on boot            USB Serial/JTAG (HWCDC)  Serial0  Serial
//   S2, ARDUINO_USB_MODE=0, CDC on boot off,
//     NIVALO_SDK_USB_CDC=1 (the esp32s2 chip target)     UART0 (HardwareSerial)   Serial   the SDK's TinyUSB CDC
//   S2 (or S3), ARDUINO_USB_MODE=0, CDC on boot          TinyUSB CDC (USBCDC)     Serial0  Serial
//
// The SDK serves the chip's USB, for boards whose USB connector is wired to it, and UART0, for a
// USB-to-UART bridge or a 3.3 V adapter. Without either USB row, Serial (UART0) only.
//
// - Receive buffers hold a whole request (NivaloCliProvisioningPolicy::ReceiveBufferBytes):
//   nivaloBeginStockSerial() sizes each stock port it starts, before it starts it. USB Serial/JTAG
//   drops what doesn't fit its receive queue (256 bytes by default), and TinyUSB CDC drops the rest
//   of a USB packet after ten ticks without room.
// - With NIVALO_SDK_USB_CDC the SDK owns the S2's USB: nivaloBeginStockSerial() makes the CDC, sizes
//   its queue and only then starts USB (NivaloUsbStart.h), so no host can send before the queue is
//   there. With CDC on boot the core starts USB before setup() with a 256-byte queue, which the SDK
//   leaves alone (a host may be sending into it): that port is not sized.
// - TinyUSB CDC writes nothing while the host holds DTR low (USBCDC::write() and availableForWrite()
//   return 0), and the CLI and the console's installer keep DTR low: on boards with an auto-reset
//   circuit, and on the chip's own USB, DTR and RTS reset the chip or select download mode. So the
//   SDK writes to it through TinyUSB directly while the bus is ready, DTR or not, through
//   NivaloUsbTxQueue (nivaloSerialPrimary()). It is used from the SDK's service task only; a sketch
//   writes to the S2's USB through Nivalo.log().

#include <Arduino.h>

#if defined(NIVALO_SDK_USB_CDC) && NIVALO_SDK_USB_CDC
#if !defined(CONFIG_IDF_TARGET_ESP32S2)
#error "NIVALO_SDK_USB_CDC is for the ESP32-S2: the SDK starts its TinyUSB CDC"
#elif defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
#error "NIVALO_SDK_USB_CDC needs ARDUINO_USB_CDC_ON_BOOT=0: the SDK, not the core, starts the S2's USB"
#elif defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE
#error "NIVALO_SDK_USB_CDC needs ARDUINO_USB_MODE=0 (TinyUSB, the S2's only USB)"
#endif
#define NIVALO_SERIAL_SDK_USB 1
#else
#define NIVALO_SERIAL_SDK_USB 0
#endif

#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
#if defined(CONFIG_IDF_TARGET_ESP32S2) || defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32C3)
#define NIVALO_SERIAL_NATIVE_USB 1
#else
#error "ARDUINO_USB_CDC_ON_BOOT needs a chip with its own USB (ESP32-S2, S3 or C3); the original ESP32 has none: remove the flag"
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

// The protocol's speed. On USB it is only the line coding the host sets.
static const unsigned long NivaloSerialBaud = 115200UL;

// The stream the SDK reads and writes first: the chip's USB when it serves it (Serial with CDC on
// boot, or on TinyUSB the SDK's writer for it), else Serial.
Stream *nivaloSerialPrimary();
// The port behind nivaloSerialPrimary(), written directly, never queued: for a last line written
// from another task before a restart.
Print *nivaloSerialPrimaryPort();
// UART0 when it is served besides the chip's USB, else NULL.
Stream *nivaloSerialUart0();
// The stock streams, the primary first; returns how many (1 or 2).
size_t nivaloStockSerialStreams(Stream *streams[2]);
// The SDK's own stream for stream when it is one of them (Serial, Serial0, or the TinyUSB writer),
// else NULL: a stream of the sketch's.
Stream *nivaloStockStreamFor(Stream *stream);
// Starts every stock stream, each with a receive buffer for a whole request; never waits for a USB
// host. The starter API calls it; a sketch that uses NivaloProvisioning directly calls it instead of
// Serial.begin(). With NIVALO_SDK_USB_CDC it starts the S2's USB too, unless the sketch started USB
// first. False when a port isn't served as it should be; nivaloStockSerialProblem() says why.
bool nivaloBeginStockSerial();
// Why the last nivaloBeginStockSerial() returned false, as one console line; NULL when it didn't.
const char *nivaloStockSerialProblem();
// The absolute deadline of the bytes the SDK writes to stream next (NivaloCliSession.h): kept by the
// TinyUSB writer, which queues them; nothing on another stream.
void nivaloSerialWriteDeadline(Stream *stream, uint32_t deadlineMs);
// Each service pass: on TinyUSB, moves what the SDK queued into the CDC FIFO as the host reads it.
void nivaloServiceStockSerial();
// Before a restart: lets what the SDK wrote to its streams leave for at most ms. Never flush(),
// which waits without a deadline on a UART with flow control.
void nivaloSettleStockSerial(uint32_t ms);

#endif

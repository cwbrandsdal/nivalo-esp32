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
//
// - Receive buffers hold a whole request (NivaloCliProvisioningPolicy::ReceiveBufferBytes):
//   nivaloBeginStockSerial() sizes each stock port it starts, before it starts it. USB Serial/JTAG
//   drops what doesn't fit its receive queue (256 bytes by default), and TinyUSB CDC drops the rest
//   of a USB packet after ten ticks without room.
// - TinyUSB CDC writes nothing while the host holds DTR low (USBCDC::write() and availableForWrite()
//   return 0), and the CLI and the console's installer keep DTR low: on boards with an auto-reset
//   circuit, and on the chip's own USB, DTR and RTS reset the chip or select download mode. So the
//   SDK writes to it through TinyUSB directly while the bus is ready, DTR or not, through
//   NivaloUsbTxQueue (nivaloSerialPrimary()). It is used from the SDK's service task only.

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
#if NIVALO_SERIAL_NATIVE_USB && !(defined(ARDUINO_USB_MODE) && ARDUINO_USB_MODE)
#define NIVALO_SERIAL_TINYUSB 1
#else
#define NIVALO_SERIAL_TINYUSB 0
#endif

// The protocol's speed. On USB it is only the line coding the host sets.
static const unsigned long NivaloSerialBaud = 115200UL;

// The stream the SDK reads and writes for Serial: Serial itself, or on TinyUSB the SDK's writer for it.
Stream *nivaloSerialPrimary();
// UART0 when it is not Serial, else NULL.
Stream *nivaloSerialUart0();
// The stock streams, Serial's first; returns how many (1 or 2).
size_t nivaloStockSerialStreams(Stream *streams[2]);
// The SDK's own stream for stream when it is one of them (Serial, Serial0, or the TinyUSB writer),
// else NULL: a stream of the sketch's.
Stream *nivaloStockStreamFor(Stream *stream);
// Starts every stock stream, each with a receive buffer for a whole request; never waits for a USB
// host. The starter API calls it; a sketch that uses NivaloProvisioning directly calls it instead of
// Serial.begin(). On the S2, whose USB the core starts before setup(), bytes a host sent already are
// kept and read first (NivaloEarlyReceive.h). False when a buffer kept its default size: the sketch
// started the port before, or the memory wasn't there.
bool nivaloBeginStockSerial();
// The absolute deadline of the bytes the SDK writes to stream next (NivaloCliSession.h): kept by the
// S2's TinyUSB writer, which queues them; nothing on another stream.
void nivaloSerialWriteDeadline(Stream *stream, uint32_t deadlineMs);
// Each service pass: on TinyUSB, moves what the SDK queued into the CDC FIFO as the host reads it.
void nivaloServiceStockSerial();
// Before a restart: lets what the SDK wrote to its streams leave for at most ms. Never flush(),
// which waits without a deadline on a UART with flow control.
void nivaloSettleStockSerial(uint32_t ms);

#endif

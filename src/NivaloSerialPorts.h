#ifndef NIVALO_SERIAL_PORTS_H
#define NIVALO_SERIAL_PORTS_H

// The serial streams the SDK serves by default (README, "Setup over USB"). What Serial is depends
// on build-wide flags in Arduino-ESP32 2.0.17:
//
//   Chip and flags                                       Serial                   UART0    The chip's USB
//   ESP32, or CDC on boot off                            UART0 (HardwareSerial)   Serial   not served
//   S3 or C3, ARDUINO_USB_MODE=1, CDC on boot            USB Serial/JTAG (HWCDC)  Serial0  Serial
//   S2, ARDUINO_USB_MODE=0, CDC, MSC and DFU on boot
//     off, NIVALO_SDK_USB_CDC=1 (esp32s2 chip target)    UART0 (HardwareSerial)   Serial   the SDK's TinyUSB CDC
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
// - The S2's USB with a queue smaller than a whole request (the core's 256 bytes: with CDC on boot,
//   or when memory for the larger one ran short) takes no setup changes: it answers identify and
//   info, and refuses claim, provision and setup code with a reason (nivaloStockStreamTakesChanges()).
//   Without any queue, or without the core's USB task, it isn't served (with CDC on boot either, then
//   UART0 alone is); USB still runs, for the core's resets into download mode.
// - TinyUSB CDC writes nothing while the host holds DTR low (USBCDC::write() and availableForWrite()
//   return 0), and the CLI and the console's installer keep DTR low: on boards with an auto-reset
//   circuit, and on the chip's own USB, DTR and RTS reset the chip or select download mode. So the
//   SDK writes to it through TinyUSB directly while the bus is ready, DTR or not, through
//   NivaloUsbTxQueue (nivaloSerialPrimary()). It is used from the SDK's service task only; a sketch
//   writes to the S2's USB through Nivalo.log().

#include <Arduino.h>

#include "NivaloSerialFlags.h"

// The protocol's speed. On USB it is only the line coding the host sets.
static const unsigned long NivaloSerialBaud = 115200UL;

// The stream the SDK reads and writes first: the chip's USB when it serves it (Serial with CDC on
// boot, or on TinyUSB the SDK's writer for it), else Serial (Serial0, UART0, with CDC on boot).
Stream *nivaloSerialPrimary();
// Where the console writes the lines meant for the primary port: nivaloSerialPrimary(), but with CDC
// on boot on the S2 always the SDK's writer for the chip's USB, also while setup isn't served there (no
// receive queue, no USB task): it writes DTR or not, drops what it is given while no host has the port
// configured, and never waits, so a terminal opened later still gets the lines after it.
Stream *nivaloConsolePrimary();
// UART0 on a build that has the chip's USB beside it, all boot (also before the USB is started, and
// while it isn't served); NULL on a build without it. The console writes every line for UART0 through
// one queue of its own: the default output's while the SDK serves setup there
// (nivaloConsoleSetupOnUart0()) or UART0 is the primary port, and the sketch's when it names UART0.
Stream *nivaloConsoleUart0();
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
// first. Once per boot: a later call touches no port and returns what the first found (a failed USB
// start waits for the next boot). False when a port isn't served as it should be;
// nivaloStockSerialProblem() says why.
bool nivaloBeginStockSerial();
// Why the ports aren't served as they should be, as one console line (the USB port's reason first):
// since nivaloBeginStockSerial(), and nivaloStockSerialUsbLeftOut(). NULL when they are.
// NivaloProvisioning::begin() writes it to its console when it serves the stock streams; a sketch
// that serves them otherwise says it itself.
const char *nivaloStockSerialProblem();
// NivaloProvisioning had no frame buffer for the chip's USB beside UART0, so setup is served on UART0
// alone: nivaloStockSerialProblem() and nivaloUsbSetupStatus() say so from now on.
void nivaloStockSerialUsbLeftOut();
// The chip's USB setup as nivalo.cli.info.v1 reports it to any port: "read-only" (a receive queue too
// small for a whole request), "unavailable" (the build serves the S2's USB, but it couldn't start, has
// no receive queue or USB task, or is the sketch's), or NULL (served as it should be, or not served by
// this build).
const char *nivaloUsbSetupStatus();
// Whether the SDK takes setup changes (claim, provision, setup code) on stream: false on the S2's USB
// when its receive queue can't hold a whole request (NivaloCliSession.h refuses them there).
bool nivaloStockStreamTakesChanges(Stream *stream);
// The absolute deadline of the bytes the SDK writes to stream next (NivaloCliSession.h): kept by the
// TinyUSB writer, which queues them; nothing on another stream.
void nivaloSerialWriteDeadline(Stream *stream, uint32_t deadlineMs);
// Each service pass: on TinyUSB, moves what the SDK queued into the CDC FIFO as the host reads it.
void nivaloServiceStockSerial();
// After a CLI reply on stream (#115): when stream is the SDK's TinyUSB writer, moves what it queued into
// the CDC FIFO now, and says whether nothing is left (true for any other stream). Only this task moves
// those bytes, so a reply left queued while the task then blocks (a broker connect, a claim exchange)
// would pass its deadline and be lost; NivaloProvisioning pumps until it is gone or the deadline passes.
bool nivaloPumpStockStream(Stream *stream);
// Before a restart: lets what the SDK wrote to its streams leave for at most ms. Never flush(),
// which waits without a deadline on a UART with flow control.
void nivaloSettleStockSerial(uint32_t ms);

#endif

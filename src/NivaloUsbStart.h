#ifndef NIVALO_USB_START_H
#define NIVALO_USB_START_H

// How the SDK starts the ESP32-S2's own USB when it owns it (NIVALO_SDK_USB_CDC, NivaloSerialPorts.h).
// The core started no CDC and no USB before setup() (CDC, MSC and DFU on boot off: NivaloSerialFlags.h),
// so nothing is enumerated and no host can send until this runs, in this order (Arduino-ESP32 2.0.17):
// 1. the CDC is made: USBCDC's constructor registers the CDC interface, which can be added only
//    before USB starts. It is never freed: the core keeps pointing at it (and has its unplug
//    callback) even when USB then fails to start;
// 2. its receive queue is made for a whole request, before its begin() (which keeps a queue set
//    before it, and otherwise makes the core's 256-byte one) and before USB starts: no byte can
//    arrive meanwhile, and no queue is ever replaced while the USB task may be sending into it;
// 3. its begin() makes it interface 0's object: the core's 1200-baud and DTR/RTS resets to download
//    mode are per object, and work from then on;
// 4. USB.begin(): the host enumerates the CDC, whether or not anything is ever written to it. The
//    core returns true also when it couldn't create its USB task ("usbd"), without which nothing
//    enumerates and the resets into download mode never run, so the task is looked for after it.
// When USB runs already (the sketch called begin() on the core's USB or another ESPUSB, whichever
// started TinyUSB), none of this runs: an interface can't be added to a running USB, and the port is
// the sketch's. It runs once per boot (nivaloBeginStockSerial()): the core's descriptor builder keeps
// the length a failed start added, so a failed start waits for the next boot. Without Arduino, so the
// host tests run it.
//
// Usb: typedef Cdc; bool started() (the core's USB object started); bool controllerRunning() (TinyUSB
// runs, whoever started it); Cdc *makeCdc() (NULL without memory); bool begin(); bool taskRunning()
// (the core's USB task exists).
// Cdc: size_t setRxBufferSize(size_t) (the new size, 0 on failure); void begin(); int available()
// (-1 without a receive queue).

#include <stddef.h>

enum NivaloUsbStart
{
    // USB runs, and the CDC's receive queue holds a whole request.
    NIVALO_USB_START_SIZED,
    // USB runs, but the CDC has the core's 256-byte queue (no memory for the larger one): it may
    // answer what fits, and must take no changes.
    NIVALO_USB_START_SMALL_QUEUE,
    // USB runs (the resets into download mode work), but the CDC has no receive queue at all.
    NIVALO_USB_START_NO_QUEUE,
    // USB.begin() returned, but the core's USB task isn't there (no memory to create it): nothing
    // enumerates, so there is no USB setup this boot.
    NIVALO_USB_START_NO_TASK,
    // USB ran before: the port is the sketch's, and nothing was changed.
    NIVALO_USB_START_SKETCH_OWNED,
    // No memory for the CDC, or USB didn't start.
    NIVALO_USB_START_FAILED
};

// cdc: set to the CDC it made, kept whatever this returns (NULL only when none could be made).
template <typename Usb>
NivaloUsbStart nivaloStartUsbCdc(Usb &usb, typename Usb::Cdc *&cdc, size_t receiveBytes)
{
    if (usb.started() || usb.controllerRunning()) return NIVALO_USB_START_SKETCH_OWNED;
    cdc = usb.makeCdc();
    if (cdc == NULL) return NIVALO_USB_START_FAILED;
    const bool sized = cdc->setRxBufferSize(receiveBytes) == receiveBytes;
    cdc->begin();
    const bool queued = cdc->available() >= 0;
    if (!usb.begin()) return NIVALO_USB_START_FAILED;
    if (!usb.taskRunning()) return NIVALO_USB_START_NO_TASK;
    return sized ? NIVALO_USB_START_SIZED : queued ? NIVALO_USB_START_SMALL_QUEUE : NIVALO_USB_START_NO_QUEUE;
}

// What a start means for setup over the chip's USB (NivaloSerialPorts.cpp): whether the port is a
// setup stream, whether it takes changes (claim, provision, setup code), and what info's "usb" says.
struct NivaloUsbSetup
{
    bool served;
    bool takesChanges;
    // NULL (as it should be), "read-only" or "unavailable".
    const char *status;
};

inline NivaloUsbSetup nivaloUsbSetupFor(NivaloUsbStart start)
{
    switch (start)
    {
    case NIVALO_USB_START_SIZED:
        return {true, true, NULL};
    case NIVALO_USB_START_SMALL_QUEUE:
        return {true, false, "read-only"};
    default:
        return {false, false, "unavailable"};
    }
}

// The S2's USB when the core started it before setup() (CDC on boot: Serial is its CDC). Its queue is
// the core's 256 bytes, which the SDK leaves alone (a host may be sending into it), so it takes no
// changes; and the core ignores whether it created its USB task, without which nothing enumerates,
// and whether it got that queue (memory ran short), without which nothing is received. Asked after
// the SDK's own Serial.begin(), which makes the queue when the core's couldn't.
// Usb: bool taskRunning(); bool coreCdcQueued() (the CDC has a receive queue).
template <typename Usb>
NivaloUsbStart nivaloCoreStartedUsb(Usb &usb)
{
    if (!usb.taskRunning()) return NIVALO_USB_START_NO_TASK;
    return usb.coreCdcQueued() ? NIVALO_USB_START_SMALL_QUEUE : NIVALO_USB_START_NO_QUEUE;
}
#endif

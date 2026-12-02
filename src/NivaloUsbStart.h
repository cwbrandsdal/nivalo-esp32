#ifndef NIVALO_USB_START_H
#define NIVALO_USB_START_H

// How the SDK starts the ESP32-S2's own USB when it owns it (NIVALO_SDK_USB_CDC, NivaloSerialPorts.h).
// The core started neither a CDC nor USB before setup() (ARDUINO_USB_CDC_ON_BOOT=0), so nothing is
// enumerated and no host can send until this runs, in this order (Arduino-ESP32 2.0.17):
// 1. the CDC is made: USBCDC's constructor registers the CDC interface, which can be added only
//    before USB starts;
// 2. its receive queue is made for a whole request, before its begin() (which keeps a queue set
//    before it) and before USB starts: no byte can arrive meanwhile, and no queue is ever replaced
//    while the USB task may be sending into it;
// 3. its begin() makes it interface 0's object: the core's 1200-baud and DTR/RTS resets to download
//    mode are per object, and work from then on;
// 4. USB.begin(): the host enumerates the CDC, whether or not anything is ever written to it.
// When USB runs already (the sketch called USB.begin()), none of this runs: an interface can't be
// added to a running USB, and the port is the sketch's. The SDK then serves UART0 alone. Without
// Arduino, so the host tests run it.
//
// Usb: typedef Cdc; bool started(); Cdc *makeCdc() (NULL without memory); bool begin().
// Cdc: size_t setRxBufferSize(size_t) (the new size, 0 on failure); void begin().

#include <stddef.h>

enum NivaloUsbStart
{
    // USB runs, and the CDC's receive queue holds a whole request.
    NIVALO_USB_START_SIZED,
    // USB runs, but the CDC has the core's 256-byte queue: no memory for the larger one.
    NIVALO_USB_START_UNSIZED,
    // USB ran before: the port is the sketch's, and nothing was changed.
    NIVALO_USB_START_SKETCH_OWNED,
    // No memory for the CDC, or USB didn't start.
    NIVALO_USB_START_FAILED
};

// cdc is the running CDC after a start, else NULL.
template <typename Usb>
NivaloUsbStart nivaloStartUsbCdc(Usb &usb, typename Usb::Cdc *&cdc, size_t receiveBytes)
{
    cdc = NULL;
    if (usb.started()) return NIVALO_USB_START_SKETCH_OWNED;
    typename Usb::Cdc *made = usb.makeCdc();
    if (made == NULL) return NIVALO_USB_START_FAILED;
    const bool sized = made->setRxBufferSize(receiveBytes) == receiveBytes;
    made->begin();
    if (!usb.begin()) return NIVALO_USB_START_FAILED;
    cdc = made;
    return sized ? NIVALO_USB_START_SIZED : NIVALO_USB_START_UNSIZED;
}

#endif

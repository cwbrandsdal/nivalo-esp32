#include "NivaloSerialPorts.h"

#include "NivaloCliProvisioningPolicy.h"

#if NIVALO_SERIAL_TINYUSB
#include "USB.h"
#include "USBCDC.h"
#include "esp32-hal-tinyusb.h"
#include "NivaloUsbTxQueue.h"
#endif
#if NIVALO_SERIAL_SDK_USB
#include <new>

#include "NivaloUsbStart.h"
#endif

namespace
{
const size_t ReceiveBytes = NivaloCliProvisioningPolicy::ReceiveBufferBytes;

const char *problem = NULL;
// The chip's USB setup for info (nivaloUsbSetupStatus()).
const char *usbSetup = NULL;
const char UsbReadOnly[] = "read-only";
const char UsbUnavailable[] = "unavailable";

#if NIVALO_SERIAL_SDK_USB
char problems[320];

// The USB port's reason first, the other port's after it.
void reportProblems(const char *usb, const char *other)
{
    if (usb != NULL && other != NULL)
    {
        snprintf(problems, sizeof(problems), "%s; also %s", usb, other);
        problem = problems;
    }
    else
        problem = usb != NULL ? usb : other;
}
#else
void reportProblem(const char *text)
{
    if (problem == NULL) problem = text;
}
#endif

const char PortUnsized[] = "a port keeps its default receive buffer (it was started before Nivalo.begin(), or memory "
                           "ran short); a long request sent at once may be lost";

#if NIVALO_SERIAL_TINYUSB
// TinyUSB CDC interface 0, as NivaloUsbTxQueue drives it.
struct TinyUsbCdc
{
    bool mounted() { return tud_mounted(); }
    bool ready() { return tud_ready(); }
    uint32_t writeAvailable() { return tud_cdc_n_write_available(0); }
    uint32_t write(const uint8_t *data, uint32_t size) { return tud_cdc_n_write(0, data, size); }
    void flush() { (void)tud_cdc_n_write_flush(0); }
};

// The chip's TinyUSB CDC as the SDK uses it: reads its object's receive queue (filled whatever DTR
// says), and writes through NivaloUsbTxQueue, DTR or not, never while the bus is suspended. Used from
// the service task only.
class TinyUsbSerial : public Stream
{
public:
    explicit TinyUsbSerial(USBCDC *cdc) : _cdc(cdc) {}
    void attach(USBCDC *cdc) { _cdc = cdc; }
    USBCDC *cdc() { return _cdc; }
    int available() override
    {
        const int queued = _cdc != NULL ? _cdc->available() : 0;
        return queued > 0 ? queued : 0;
    }
    int read() override { return _cdc != NULL ? _cdc->read() : -1; }
    int peek() override { return _cdc != NULL ? _cdc->peek() : -1; }
    void flush() override { pump(); }
    int availableForWrite() override { return _queue.availableForWrite(_usb, millis()); }
    size_t write(uint8_t byte) override { return write(&byte, 1U); }
    size_t write(const uint8_t *data, size_t size) override { return _queue.write(_usb, millis(), data, size); }
    void pump() { _queue.pump(_usb, millis()); }
    void setNextDeadline(uint32_t deadlineMs) { _queue.setNextDeadline(deadlineMs); }

private:
    USBCDC *_cdc;
    TinyUsbCdc _usb;
    NivaloUsbTxQueue<TinyUsbCdc> _queue;
};
#endif

#if NIVALO_SERIAL_CORE_TINYUSB
// Serial is the core's CDC.
TinyUsbSerial tinyUsbSerial(&Serial);
#elif NIVALO_SERIAL_SDK_USB
// The SDK's CDC, once nivaloBeginStockSerial() started USB with it and it has a receive queue; until
// then Serial (UART0) alone.
TinyUsbSerial tinyUsbSerial(NULL);
// Made once per boot (NivaloUsbStart.h), kept also when USB then failed to start.
USBCDC *sdkCdc = NULL;
// Its queue holds a whole request.
bool sdkUsbTakesChanges = false;

// USB as NivaloUsbStart.h starts it.
struct CoreUsb
{
    typedef USBCDC Cdc;
    // ESPUSB has no started(): its setters take a value only before USB starts, and setting the VID
    // it has changes nothing.
    bool started() { return !USB.VID(USB.VID()); }
    // TinyUSB runs, also when the sketch started it through an ESPUSB of its own.
    bool controllerRunning() { return tud_inited(); }
    // Interface 0, the core's one CDC interface.
    Cdc *makeCdc() { return new (std::nothrow) USBCDC(0); }
    bool begin() { return USB.begin(); }
    // Arduino-ESP32 2.0.17's tinyusb_init() doesn't check that it created this task.
    bool taskRunning() { return xTaskGetHandle("usbd") != NULL; }
};

bool sdkUsbServed() { return tinyUsbSerial.cdc() != NULL; }
#endif
} // namespace

Stream *nivaloSerialPrimary()
{
#if NIVALO_SERIAL_SDK_USB
    if (sdkUsbServed()) return &tinyUsbSerial;
    return &Serial;
#elif NIVALO_SERIAL_CORE_TINYUSB
    return &tinyUsbSerial;
#else
    return &Serial;
#endif
}

Print *nivaloSerialPrimaryPort()
{
#if NIVALO_SERIAL_SDK_USB
    if (sdkUsbServed()) return tinyUsbSerial.cdc();
#endif
    return &Serial;
}

Stream *nivaloSerialUart0()
{
#if NIVALO_SERIAL_SDK_USB
    return sdkUsbServed() ? &Serial : NULL;
#elif NIVALO_SERIAL_NATIVE_USB
    return &Serial0;
#else
    return NULL;
#endif
}

size_t nivaloStockSerialStreams(Stream *streams[2])
{
    streams[0] = nivaloSerialPrimary();
    streams[1] = nivaloSerialUart0();
    return streams[1] != NULL ? 2U : 1U;
}

Stream *nivaloStockStreamFor(Stream *stream)
{
    if (stream == NULL) return NULL;
#if NIVALO_SERIAL_CORE_TINYUSB
    // Serial named by the sketch: the SDK's writer for it.
    if (stream == static_cast<Stream *>(&Serial)) return &tinyUsbSerial;
#endif
    if (stream == nivaloSerialPrimary() || stream == nivaloSerialUart0()) return stream;
    return NULL;
}

void nivaloSerialWriteDeadline(Stream *stream, uint32_t deadlineMs)
{
#if NIVALO_SERIAL_TINYUSB
    if (stream == &tinyUsbSerial) tinyUsbSerial.setNextDeadline(deadlineMs);
#else
    (void)stream;
    (void)deadlineMs;
#endif
}

bool nivaloBeginStockSerial()
{
    problem = NULL;
#if NIVALO_SERIAL_SDK_USB
    // Serial is UART0. A UART's receive buffer can be sized only before it starts.
    const char *uart = Serial.setRxBufferSize(ReceiveBytes) != ReceiveBytes ? PortUnsized : NULL;
    Serial.begin(NivaloSerialBaud);
    const char *usb = NULL;
    if (!sdkUsbServed())
    {
        CoreUsb controller;
        switch (nivaloStartUsbCdc(controller, sdkCdc, ReceiveBytes))
        {
        case NIVALO_USB_START_SIZED:
            tinyUsbSerial.attach(sdkCdc);
            sdkUsbTakesChanges = true;
            break;
        case NIVALO_USB_START_SMALL_QUEUE:
            tinyUsbSerial.attach(sdkCdc);
            usbSetup = UsbReadOnly;
            usb = "the USB port got only the core's 256-byte receive queue (memory ran short): it answers identify "
                  "and info but takes no claim, provision or setup code; use UART0";
            break;
        case NIVALO_USB_START_NO_QUEUE:
            usbSetup = UsbUnavailable;
            usb = "the USB port got no receive queue (memory ran short): no setup over USB, only on UART0";
            break;
        case NIVALO_USB_START_NO_TASK:
            usbSetup = UsbUnavailable;
            usb = "USB has no task (memory ran short), so it doesn't enumerate: no setup over USB, only on UART0";
            break;
        case NIVALO_USB_START_SKETCH_OWNED:
            usbSetup = UsbUnavailable;
            usb = "USB was started before the SDK (USB.begin()), so the port is the sketch's: setup is served on "
                  "UART0 only";
            break;
        case NIVALO_USB_START_FAILED:
            usbSetup = UsbUnavailable;
            usb = "the USB port could not start (memory ran short, or USB failed): setup is served on UART0 only";
            break;
        }
    }
    reportProblems(usb, uart);
#else
#if NIVALO_SERIAL_CORE_TINYUSB
    // The core started USB before setup() with a 256-byte receive queue, and a host may be sending
    // into it already: replacing the queue then can lose bytes or free it under the USB task, so it
    // stays as it is, and the port takes no changes (nivaloStockStreamTakesChanges()).
    usbSetup = UsbReadOnly;
    reportProblem("the USB port, started by the core (ARDUINO_USB_CDC_ON_BOOT), has a 256-byte receive queue: it "
                  "answers identify and info but takes no claim, provision or setup code; use UART0 (the esp32s2 "
                  "chip target builds without CDC on boot, with NIVALO_SDK_USB_CDC=1)");
#elif NIVALO_SERIAL_NATIVE_USB
    // USB Serial/JTAG (HWCDC) drops what doesn't fit its receive queue, and the queue can be resized
    // only before the port starts (its interrupt handler uses it): available() is -1 until then.
    if (!(Serial.available() < 0 && Serial.setRxBufferSize(ReceiveBytes) == ReceiveBytes)) reportProblem(PortUnsized);
#else
    // A UART's receive buffer can be sized only before it starts.
    if (Serial.setRxBufferSize(ReceiveBytes) != ReceiveBytes) reportProblem(PortUnsized);
#endif
#if NIVALO_SERIAL_NATIVE_USB
    if (Serial0.setRxBufferSize(ReceiveBytes) != ReceiveBytes) reportProblem(PortUnsized);
    Serial0.begin(NivaloSerialBaud);
#endif
    Serial.begin(NivaloSerialBaud);
#endif
    return problem == NULL;
}

const char *nivaloStockSerialProblem() { return problem; }

const char *nivaloUsbSetupStatus() { return usbSetup; }

bool nivaloStockStreamTakesChanges(Stream *stream)
{
#if NIVALO_SERIAL_CORE_TINYUSB
    if (stream == &tinyUsbSerial || stream == static_cast<Stream *>(&Serial)) return false;
#elif NIVALO_SERIAL_SDK_USB
    if (stream == &tinyUsbSerial) return sdkUsbTakesChanges;
#endif
    (void)stream;
    return true;
}

void nivaloServiceStockSerial()
{
#if NIVALO_SERIAL_CORE_TINYUSB
    tinyUsbSerial.pump();
#elif NIVALO_SERIAL_SDK_USB
    // Only the SDK's own CDC: with the sketch's USB, interface 0 is the sketch's to flush.
    if (sdkUsbServed()) tinyUsbSerial.pump();
#endif
}

void nivaloSettleStockSerial(uint32_t ms)
{
    const uint32_t started = millis();
    do
    {
        nivaloServiceStockSerial();
        delay(1);
    } while ((uint32_t)(millis() - started) < ms);
}

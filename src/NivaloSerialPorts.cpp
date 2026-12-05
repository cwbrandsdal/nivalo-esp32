#include "NivaloSerialPorts.h"

#include "NivaloCliProvisioningPolicy.h"

#if NIVALO_SERIAL_TINYUSB
#include "USB.h"
#include "USBCDC.h"
#include "esp32-hal-tinyusb.h"
#include "NivaloUsbStart.h"
#include "NivaloUsbTxQueue.h"
#endif
#if NIVALO_SERIAL_SDK_USB
#include <new>
#endif

namespace
{
const size_t ReceiveBytes = NivaloCliProvisioningPolicy::ReceiveBufferBytes;

// Why the ports aren't served as they should be: the chip's USB, and the other ports (the first).
const char *usbProblem = NULL;
const char *portProblem = NULL;
char problems[320];
// The chip's USB setup for info (nivaloUsbSetupStatus()).
const char *usbSetup = NULL;

void reportPortProblem(const char *text)
{
    if (portProblem == NULL) portProblem = text;
}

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
    bool idle() const { return _queue.empty(); }
    void setNextDeadline(uint32_t deadlineMs) { _queue.setNextDeadline(deadlineMs); }

private:
    USBCDC *_cdc;
    TinyUsbCdc _usb;
    NivaloUsbTxQueue<TinyUsbCdc> _queue;
};

// The USB controller as NivaloUsbStart.h checks and starts it.
struct CoreUsb
{
    typedef USBCDC Cdc;
    // ESPUSB has no started(): its setters take a value only before USB starts, and setting the VID
    // it has changes nothing.
    bool started() { return !USB.VID(USB.VID()); }
    // TinyUSB runs, also when the sketch started it through an ESPUSB of its own.
    bool controllerRunning() { return tud_inited(); }
    // Interface 0, the core's one CDC interface.
    Cdc *makeCdc()
    {
#if NIVALO_SERIAL_SDK_USB
        return new (std::nothrow) USBCDC(0);
#else
        return NULL;
#endif
    }
    bool begin() { return USB.begin(); }
    // Arduino-ESP32 2.0.17's tinyusb_init() doesn't check that it created this task.
    bool taskRunning() { return xTaskGetHandle("usbd") != NULL; }
#if NIVALO_SERIAL_CORE_TINYUSB
    // Serial, the core's CDC, has a receive queue (available() is -1 without one).
    bool coreCdcQueued() { return Serial.available() >= 0; }
#endif
};

const char UsbNoTask[] = "USB has no task (memory ran short), so it doesn't enumerate: no setup over USB, only on UART0";
#endif

#if NIVALO_SERIAL_CORE_TINYUSB
// Serial is the core's CDC, served while USB has its task (nivaloBeginStockSerial()).
TinyUsbSerial tinyUsbSerial(&Serial);
bool coreUsbServed = true;
#elif NIVALO_SERIAL_SDK_USB
// The SDK's CDC, once nivaloBeginStockSerial() started USB with it and it is served; until then
// Serial (UART0) alone.
TinyUsbSerial tinyUsbSerial(NULL);
// Made once per boot (NivaloUsbStart.h), kept also when USB then failed to start.
USBCDC *sdkCdc = NULL;
// Its queue holds a whole request.
bool sdkUsbTakesChanges = false;

bool sdkUsbServed() { return tinyUsbSerial.cdc() != NULL; }
#endif
} // namespace

Stream *nivaloSerialPrimary()
{
#if NIVALO_SERIAL_SDK_USB
    if (sdkUsbServed()) return &tinyUsbSerial;
    return &Serial;
#elif NIVALO_SERIAL_CORE_TINYUSB
    if (coreUsbServed) return &tinyUsbSerial;
    return &Serial0;
#else
    return &Serial;
#endif
}

Print *nivaloSerialPrimaryPort()
{
#if NIVALO_SERIAL_SDK_USB
    if (sdkUsbServed()) return tinyUsbSerial.cdc();
#elif NIVALO_SERIAL_CORE_TINYUSB
    if (!coreUsbServed) return &Serial0;
#endif
    return &Serial;
}

Stream *nivaloSerialUart0()
{
#if NIVALO_SERIAL_SDK_USB
    return sdkUsbServed() ? &Serial : NULL;
#elif NIVALO_SERIAL_CORE_TINYUSB
    return coreUsbServed ? &Serial0 : NULL;
#elif NIVALO_SERIAL_NATIVE_USB
    return &Serial0;
#else
    return NULL;
#endif
}

Stream *nivaloConsolePrimary()
{
#if NIVALO_SERIAL_CORE_TINYUSB
    // The SDK's writer, also while setup isn't served on the USB: it writes DTR or not, drops what it is
    // given while no host has the port configured, and never waits.
    return &tinyUsbSerial;
#else
    return nivaloSerialPrimary();
#endif
}

Stream *nivaloConsoleUart0()
{
    // The same port all boot, whether or not the chip's USB is served (yet), so its lines keep their
    // order (one queue).
#if NIVALO_SERIAL_NATIVE_USB
    return &Serial0;
#elif NIVALO_SERIAL_SDK_USB
    return &Serial;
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
    // Serial named by the sketch: the SDK's writer for it, while it is served.
    if (stream == static_cast<Stream *>(&Serial)) return coreUsbServed ? &tinyUsbSerial : NULL;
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
    // Once per boot: a second call touches no port and keeps what the first found. Sizing a port
    // that runs fails, so it would report a problem the port doesn't have; the core can't start the
    // S2's USB again (its descriptor builder keeps the length a failed attempt added), and USB the
    // first call started would read as the sketch's. It returns what the first call returned, also
    // after nivaloStockSerialUsbLeftOut() (nivaloStockSerialProblem() says that).
    static bool begun = false;
    static bool started = false;
    if (begun) return started;
    begun = true;
#if NIVALO_SERIAL_SDK_USB
    // Serial is UART0. A UART's receive buffer can be sized only before it starts.
    if (Serial.setRxBufferSize(ReceiveBytes) != ReceiveBytes) reportPortProblem(PortUnsized);
    Serial.begin(NivaloSerialBaud);
    CoreUsb controller;
    const NivaloUsbStart start = nivaloStartUsbCdc(controller, sdkCdc, ReceiveBytes);
    const NivaloUsbSetup setup = nivaloUsbSetupFor(start);
    if (setup.served) tinyUsbSerial.attach(sdkCdc);
    sdkUsbTakesChanges = setup.takesChanges;
    usbSetup = setup.status;
    switch (start)
    {
    case NIVALO_USB_START_SIZED:
        break;
    case NIVALO_USB_START_SMALL_QUEUE:
        usbProblem = "the USB port got only the core's 256-byte receive queue (memory ran short): it answers "
                     "identify and info but takes no claim, provision or setup code; use UART0";
        break;
    case NIVALO_USB_START_NO_QUEUE:
        usbProblem = "the USB port got no receive queue (memory ran short): no setup over USB, only on UART0";
        break;
    case NIVALO_USB_START_NO_TASK:
        usbProblem = UsbNoTask;
        break;
    case NIVALO_USB_START_SKETCH_OWNED:
        usbProblem = "USB was started before the SDK (USB.begin()), so the port is the sketch's: setup is served "
                     "on UART0 only";
        break;
    case NIVALO_USB_START_FAILED:
        usbProblem = "the USB port could not start (memory ran short, or USB failed): setup is served on UART0 only";
        break;
    }
#else
#if NIVALO_SERIAL_CORE_TINYUSB
    // Serial is the core's CDC: its receive queue stays as the core made it (below).
#elif NIVALO_SERIAL_NATIVE_USB
    // USB Serial/JTAG (HWCDC) drops what doesn't fit its receive queue, and the queue can be resized
    // only before the port starts (its interrupt handler uses it): available() is -1 until then.
    if (!(Serial.available() < 0 && Serial.setRxBufferSize(ReceiveBytes) == ReceiveBytes))
        reportPortProblem(PortUnsized);
#else
    // A UART's receive buffer can be sized only before it starts.
    if (Serial.setRxBufferSize(ReceiveBytes) != ReceiveBytes) reportPortProblem(PortUnsized);
#endif
#if NIVALO_SERIAL_NATIVE_USB
    if (Serial0.setRxBufferSize(ReceiveBytes) != ReceiveBytes) reportPortProblem(PortUnsized);
    Serial0.begin(NivaloSerialBaud);
#endif
    Serial.begin(NivaloSerialBaud);
#if NIVALO_SERIAL_CORE_TINYUSB
    // The core started USB before setup() with a 256-byte receive queue, and a host may be sending
    // into it already: replacing the queue then can lose bytes or free it under the USB task, so it
    // stays as it is, and the port takes no changes (nivaloStockStreamTakesChanges()). Without the
    // core's USB task, or without any queue (begin() above makes the 256-byte one when the core's
    // couldn't), it isn't served at all.
    CoreUsb controller;
    const NivaloUsbStart start = nivaloCoreStartedUsb(controller);
    const NivaloUsbSetup setup = nivaloUsbSetupFor(start);
    coreUsbServed = setup.served;
    usbSetup = setup.status;
    usbProblem = start == NIVALO_USB_START_SMALL_QUEUE
                     ? "the USB port, started by the core (ARDUINO_USB_CDC_ON_BOOT), has a 256-byte receive queue: it "
                       "answers identify and info but takes no claim, provision or setup code; use UART0 (the esp32s2 "
                       "chip target builds without CDC on boot, with NIVALO_SDK_USB_CDC=1)"
                 : start == NIVALO_USB_START_NO_QUEUE
                     ? "the USB port, started by the core (ARDUINO_USB_CDC_ON_BOOT), got no receive queue (memory ran "
                       "short): no setup over USB, only on UART0"
                     : UsbNoTask;
#endif
#endif
    started = usbProblem == NULL && portProblem == NULL;
    return started;
}

void nivaloStockSerialUsbLeftOut()
{
    usbSetup = "unavailable";
    usbProblem = "the USB port got no frame buffer (memory ran short): setup is served on UART0 only";
}

const char *nivaloStockSerialProblem()
{
    if (usbProblem != NULL && portProblem != NULL)
    {
        snprintf(problems, sizeof(problems), "%s; also %s", usbProblem, portProblem);
        return problems;
    }
    return usbProblem != NULL ? usbProblem : portProblem;
}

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
    // Also while setup isn't served there: the console writes to the USB through it (nivaloConsolePrimary()).
    tinyUsbSerial.pump();
#elif NIVALO_SERIAL_SDK_USB
    // Only the SDK's own CDC: with the sketch's USB, interface 0 is the sketch's to flush.
    if (sdkUsbServed()) tinyUsbSerial.pump();
#endif
}

bool nivaloPumpStockStream(Stream *stream)
{
#if NIVALO_SERIAL_CORE_TINYUSB || NIVALO_SERIAL_SDK_USB
#if NIVALO_SERIAL_CORE_TINYUSB
    const bool served = coreUsbServed;
#else
    const bool served = sdkUsbServed();
#endif
    if (!served || stream != &tinyUsbSerial) return true;
    // Moves what the FIFO has room for; a chunk past its deadline is dropped, so the queue empties by the
    // deadline of the last thing written to it at the latest.
    tinyUsbSerial.pump();
    return tinyUsbSerial.idle();
#else
    (void)stream;
    return true;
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

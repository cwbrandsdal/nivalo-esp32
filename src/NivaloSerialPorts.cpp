#include "NivaloSerialPorts.h"

#include "NivaloCliProvisioningPolicy.h"

#if NIVALO_SERIAL_TINYUSB
#include "esp32-hal-tinyusb.h"
#endif

namespace
{
#if NIVALO_SERIAL_NATIVE_USB && !NIVALO_SERIAL_TINYUSB
// USB Serial/JTAG's receive queue holds a whole request. HWCDC can resize it only before it starts
// (its interrupt handler uses the queue), so this runs before setup(), before anything can start it.
// HWCDC keeps all of its state in file statics that are set before any constructor runs, so calling
// it here doesn't depend on the order of static construction.
struct UsbReceiveQueue
{
    UsbReceiveQueue() { (void)Serial.setRxBufferSize(NivaloCliProvisioningPolicy::ReceiveBufferBytes); }
};
UsbReceiveQueue usbReceiveQueue;
#endif

#if NIVALO_SERIAL_TINYUSB
// Serial's TinyUSB CDC interface 0, written while the host has the device configured, DTR or not.
// Reads go to Serial (its receive queue is filled whatever DTR says, and it holds the host back
// when full). Used from the service task only.
class TinyUsbSerial : public Stream
{
public:
    static const size_t QueueBytes = 512U;

    int available() override { return Serial.available(); }
    int read() override { return Serial.read(); }
    int peek() override { return Serial.peek(); }
    void flush() override { pump(); }
    int availableForWrite() override
    {
        pump();
        return (int)(QueueBytes - _count);
    }
    size_t write(uint8_t byte) override { return write(&byte, 1U); }
    size_t write(const uint8_t *data, size_t size) override
    {
        pump();
        // No host: nothing to send to, as on a UART nobody listens to.
        if (!tud_mounted()) return size;
        const size_t taken = size < QueueBytes - _count ? size : QueueBytes - _count;
        for (size_t index = 0U; index < taken; ++index) _queue[(_head + _count + index) % QueueBytes] = data[index];
        _count += taken;
        pump();
        return taken;
    }
    void pump()
    {
        if (!tud_mounted())
        {
            // What was queued for a host that is gone is not sent to the next one.
            _head = 0U;
            _count = 0U;
            return;
        }
        bool wrote = false;
        while (_count > 0U)
        {
            const uint32_t room = tud_cdc_n_write_available(0);
            const size_t contiguous = _count < QueueBytes - _head ? _count : QueueBytes - _head;
            const size_t piece = room < contiguous ? (size_t)room : contiguous;
            if (piece == 0U) break;
            const uint32_t written = tud_cdc_n_write(0, _queue + _head, (uint32_t)piece);
            if (written == 0U) break;
            _head = (_head + written) % QueueBytes;
            _count -= written;
            wrote = true;
        }
        if (wrote) (void)tud_cdc_n_write_flush(0);
    }

private:
    uint8_t _queue[QueueBytes];
    size_t _head = 0U;
    size_t _count = 0U;
};

TinyUsbSerial tinyUsbSerial;
#endif
} // namespace

Stream *nivaloSerialPrimary()
{
#if NIVALO_SERIAL_TINYUSB
    return &tinyUsbSerial;
#else
    return &Serial;
#endif
}

Stream *nivaloSerialUart0()
{
#if NIVALO_SERIAL_NATIVE_USB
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
    if (stream == static_cast<Stream *>(&Serial) || stream == nivaloSerialPrimary()) return nivaloSerialPrimary();
    if (stream == nivaloSerialUart0()) return stream;
    return NULL;
}

void nivaloBeginStockSerial()
{
    // A UART's receive buffer can be sized only before it starts: if the sketch started it already,
    // it keeps the size it has.
#if NIVALO_SERIAL_NATIVE_USB
    (void)Serial0.setRxBufferSize(NivaloCliProvisioningPolicy::ReceiveBufferBytes);
    Serial0.begin(NivaloSerialBaud);
#else
    (void)Serial.setRxBufferSize(NivaloCliProvisioningPolicy::ReceiveBufferBytes);
#endif
    Serial.begin(NivaloSerialBaud);
}

void nivaloServiceStockSerial()
{
#if NIVALO_SERIAL_TINYUSB
    tinyUsbSerial.pump();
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

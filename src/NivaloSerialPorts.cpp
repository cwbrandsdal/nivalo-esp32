#include "NivaloSerialPorts.h"

#include "NivaloCliProvisioningPolicy.h"

#if NIVALO_SERIAL_TINYUSB
#include "esp32-hal-tinyusb.h"
#include "NivaloUsbTxQueue.h"
#endif

namespace
{
const size_t ReceiveBytes = NivaloCliProvisioningPolicy::ReceiveBufferBytes;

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

// Serial's TinyUSB CDC as the SDK writes it: through NivaloUsbTxQueue, DTR or not, never while the bus
// is suspended. Reads go to Serial (its receive queue is filled whatever DTR says). Used from the
// service task only.
class TinyUsbSerial : public Stream
{
public:
    int available() override { return Serial.available(); }
    int read() override { return Serial.read(); }
    int peek() override { return Serial.peek(); }
    void flush() override { pump(); }
    int availableForWrite() override { return _queue.availableForWrite(_cdc, millis()); }
    size_t write(uint8_t byte) override { return write(&byte, 1U); }
    size_t write(const uint8_t *data, size_t size) override { return _queue.write(_cdc, millis(), data, size); }
    void pump() { _queue.pump(_cdc, millis()); }
    void setNextDeadline(uint32_t deadlineMs) { _queue.setNextDeadline(deadlineMs); }

private:
    TinyUsbCdc _cdc;
    NivaloUsbTxQueue<TinyUsbCdc> _queue;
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
    bool sized = true;
#if NIVALO_SERIAL_TINYUSB
    // The core started TinyUSB CDC before setup(), with a 256-byte receive queue. USBCDC replaces the
    // queue while the TinyUSB task may use it, so this resizes it only while it is empty and with the
    // scheduler suspended: on the single-core S2 the TinyUSB task (the highest priority) is then not
    // in the middle of using it. Elsewhere it keeps its size.
#if CONFIG_FREERTOS_UNICORE
    vTaskSuspendAll();
    sized = Serial.available() == 0 && Serial.setRxBufferSize(ReceiveBytes) == ReceiveBytes;
    (void)xTaskResumeAll();
#else
    sized = false;
#endif
#elif NIVALO_SERIAL_NATIVE_USB
    // USB Serial/JTAG (HWCDC) drops what doesn't fit its receive queue, and the queue can be resized
    // only before the port starts (its interrupt handler uses it): available() is -1 until then.
    sized = Serial.available() < 0 && Serial.setRxBufferSize(ReceiveBytes) == ReceiveBytes;
#else
    // A UART's receive buffer can be sized only before it starts.
    sized = Serial.setRxBufferSize(ReceiveBytes) == ReceiveBytes;
#endif
#if NIVALO_SERIAL_NATIVE_USB
    sized = Serial0.setRxBufferSize(ReceiveBytes) == ReceiveBytes && sized;
    Serial0.begin(NivaloSerialBaud);
#endif
    Serial.begin(NivaloSerialBaud);
    return sized;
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

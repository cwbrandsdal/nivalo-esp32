// The SDK's serial ports on the virtual board (NivaloSerialPorts.h): one port, Serial, which writes to the
// board channel's serial stream. There is no UART0 beside a USB port, no USB, and no setup protocol to serve.
#include "NivaloSerialPorts.h"

Stream *nivaloSerialPrimary() { return &Serial; }
Stream *nivaloConsolePrimary() { return &Serial; }
Stream *nivaloConsoleUart0() { return NULL; }
Print *nivaloSerialPrimaryPort() { return &Serial; }
Stream *nivaloSerialUart0() { return NULL; }

size_t nivaloStockSerialStreams(Stream *streams[2])
{
    streams[0] = &Serial;
    streams[1] = NULL;
    return 1U;
}

Stream *nivaloStockStreamFor(Stream *stream) { return stream == &Serial ? &Serial : NULL; }

bool nivaloBeginStockSerial()
{
    Serial.begin(NivaloSerialBaud);
    return true;
}

const char *nivaloStockSerialProblem() { return NULL; }
void nivaloStockSerialUsbLeftOut() {}
const char *nivaloUsbSetupStatus() { return NULL; }
bool nivaloStockStreamTakesChanges(Stream *) { return false; }
void nivaloSerialWriteDeadline(Stream *, uint32_t) {}
void nivaloServiceStockSerial() {}
bool nivaloPumpStockStream(Stream *) { return true; }
void nivaloSettleStockSerial(uint32_t) {}

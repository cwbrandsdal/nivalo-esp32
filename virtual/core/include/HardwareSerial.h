// Serial ports on the virtual board: every one writes to the board channel's serial stream (the editor's
// serial monitor). Nothing arrives on them yet.
#ifndef HardwareSerial_h
#define HardwareSerial_h

#include <inttypes.h>

#include "Stream.h"

#define SERIAL_8N1 0x800001c

class HardwareSerial : public Stream
{
public:
    explicit HardwareSerial(int uart_nr) : _uart_nr(uart_nr) {}
    void begin(unsigned long baud, uint32_t config = SERIAL_8N1, int8_t rxPin = -1, int8_t txPin = -1,
               bool invert = false, unsigned long timeout_ms = 20000UL, uint8_t rxfifo_full_thrhd = 112);
    void end(bool fullyTerminate = true);
    void updateBaudRate(unsigned long baud) { _baud = baud; }
    uint32_t baudRate() { return _baud; }
    size_t setRxBufferSize(size_t new_size) { return new_size; }
    size_t setTxBufferSize(size_t new_size) { return new_size; }
    void setDebugOutput(bool) {}
    int available(void) override { return 0; }
    int availableForWrite(void) override { return 4096; }
    int peek(void) override { return -1; }
    int read(void) override { return -1; }
    size_t read(uint8_t *, size_t) { return 0U; }
    size_t read(char *buffer, size_t size) { return read((uint8_t *)buffer, size); }
    void flush(void) override {}
    void flush(bool) {}
    size_t write(uint8_t c) override { return write(&c, 1); }
    size_t write(const uint8_t *buffer, size_t size) override;
    using Print::write;
    operator bool() const { return true; }

private:
    int _uart_nr;
    unsigned long _baud = 115200UL;
};

// The stock objects of an ESP32 build: Serial everywhere, Serial0 where USB CDC is on boot, Serial1.
extern HardwareSerial Serial;
extern HardwareSerial Serial0;
extern HardwareSerial Serial1;

#endif

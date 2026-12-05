// Host stand-in for <Arduino.h> as the SDK's serial adapter (NivaloSerialPorts.cpp) and console
// (NivaloConsole.cpp) use it on an ESP32-S2, after Arduino-ESP32 2.0.17: Print and Stream, a UART,
// the core's TinyUSB CDC and USB object, and Serial and Serial0 as the build flags make them
// (NivaloSerialFlags.h). test_serial_ports.cpp defines the objects and sets the board's state.
#ifndef NIVALO_HOST_FAKE_SERIAL_ARDUINO_H
#define NIVALO_HOST_FAKE_SERIAL_ARDUINO_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <string>

// What the core and the USB controller do, as the test sets it, and what reached the USB host.
struct FakeBoard
{
    // The core created its USB task ("usbd") when USB began.
    bool usbTask = true;
    // A CDC's receive queue larger than the core's 256 bytes can't be made; nor the 256-byte one.
    bool cdcQueueFails = false;
    bool cdcDefaultQueueFails = false;
    // USB.begin() fails.
    bool usbBeginFails = false;
    // TinyUSB runs (some USB object began).
    bool tinyUsbRunning = false;
    // A host has the port configured (a terminal is open, or the CLI's link).
    bool hostAttached = true;
    unsigned usbBegins = 0U;
    unsigned cdcsMade = 0U;
    // What TinyUSB CDC interface 0 sent to the host.
    std::string usbWire;
};
extern FakeBoard board;

unsigned long millis();
void delay(unsigned long ms);
// FreeRTOS: the core's USB task, once USB began and the core could create it.
inline void *xTaskGetHandle(const char *name)
{
    return board.tinyUsbRunning && board.usbTask && strcmp(name, "usbd") == 0 ? &board : NULL;
}

struct EspClass
{
    const char *getChipModel() const { return "ESP32-S2"; }
};
extern EspClass ESP;

class Print
{
public:
    virtual ~Print() {}
    virtual size_t write(uint8_t byte) { return write(&byte, 1U); }
    virtual size_t write(const uint8_t *data, size_t size) = 0;
    virtual int availableForWrite() { return 0; }
    virtual void flush() {}
};

class Stream : public Print
{
public:
    virtual int available() = 0;
    virtual int read() = 0;
    virtual int peek() = 0;
};

// A UART (HardwareSerial): its receive buffer can be sized only before it starts, and once it runs it
// has room for room bytes in its TX FIFO; its write() takes whatever it is given (the core's waits for
// room).
class HardwareSerial : public Stream
{
public:
    void begin(unsigned long)
    {
        ++begins;
        running = true;
    }
    size_t setRxBufferSize(size_t bytes)
    {
        ++sizings;
        if (running) return 0U;
        capacity = bytes;
        return bytes;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    int availableForWrite() override { return running ? room : 0; }
    using Print::write;
    size_t write(const uint8_t *data, size_t size) override
    {
        ++writeCalls;
        if (!running) return 0U;
        wire.append(reinterpret_cast<const char *>(data), size);
        return size;
    }

    bool running = false;
    int room = 4096;
    unsigned writeCalls = 0U;
    unsigned begins = 0U;
    unsigned sizings = 0U;
    size_t capacity = 0U;
    std::string wire;
};

// The core's TinyUSB CDC (USBCDC): begin() makes the 256-byte receive queue when none was set before
// it, available() is -1 without one, and with no host holding DTR high it writes nothing.
class USBCDC : public Stream
{
public:
    explicit USBCDC(uint8_t) { ++board.cdcsMade; }
    void begin(unsigned long = 115200UL)
    {
        if (capacity == 0U) (void)setRxBufferSize(256U);
    }
    size_t setRxBufferSize(size_t bytes)
    {
        if (bytes > 256U ? board.cdcQueueFails : board.cdcDefaultQueueFails) return 0U;
        capacity = bytes;
        return bytes;
    }
    int available() override { return capacity == 0U ? -1 : 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    int availableForWrite() override { return 0; }
    using Print::write;
    size_t write(const uint8_t *, size_t) override
    {
        ++writes;
        return 0U;
    }

    size_t capacity = 0U;
    unsigned writes = 0U;
};

// The core's USB object (ESPUSB): its setters take a value only before it starts.
class ESPUSB
{
public:
    uint16_t VID() const { return 0x303AU; }
    bool VID(uint16_t) { return !started; }
    bool begin()
    {
        ++board.usbBegins;
        if (started) return true;
        if (board.usbBeginFails) return false;
        started = true;
        board.tinyUsbRunning = true;
        return true;
    }

    bool started = false;
};
extern ESPUSB USB;

#if defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
extern USBCDC Serial;
extern HardwareSerial Serial0;
#else
extern HardwareSerial Serial;
#endif

#endif

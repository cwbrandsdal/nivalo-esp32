// TwoWire on the virtual board's I2C bus (Wire.h).
#include <Wire.h>

#include "../../check/CheckMode.h"
#include "../../check/CheckWire.h"

#include <NivaloVirtualBoard.h>
#include <pins_arduino.h>

#include <stdio.h>
#include <string.h>

#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace
{
// A bus as Arduino-ESP32 4.0.0's TwoWire locks it in a device run, whose tasks are threads: from beginTransmission(),
// or from requestFrom(), through the endTransmission() that stops or fails, or through the requestFrom() after one
// that doesn't (a repeated start). So two tasks' transactions never interleave. A task that begins again while it
// holds the bus keeps it, where the board's would wait for itself. Check mode runs every task on one thread, and
// doesn't take it.
struct Bus
{
    std::mutex guard;
    std::condition_variable freed;
    bool held = false;
    std::thread::id holder;
};
Bus buses[2];

// What a requestFrom() received, kept for the task that asked. The board's TwoWire keeps one buffer per bus, which a
// task reads after the request has let the bus go: another task's transaction takes the bus's time (100 us and more
// for a byte at 100 kHz) before it could touch that buffer, so on the board each task reads its own bytes. Here a
// transaction takes no time, so each task has its own. Check mode's tasks share its one thread, and so one buffer per
// TwoWire, as before.
struct Received
{
    uint8_t bytes[I2C_BUFFER_LENGTH];
    size_t length = 0U;
    size_t index = 0U;
};

Received &received(const TwoWire *wire)
{
    thread_local std::map<const TwoWire *, Received> each;
    return each[wire];
}

void take(uint8_t bus)
{
    if (nivaloCheckMode()) return;
    Bus &each = buses[bus & 1U];
    std::unique_lock<std::mutex> lock(each.guard);
    if (each.held && each.holder == std::this_thread::get_id()) return;
    each.freed.wait(lock, [&each]() { return !each.held; });
    each.held = true;
    each.holder = std::this_thread::get_id();
}

void give(uint8_t bus)
{
    if (nivaloCheckMode()) return;
    Bus &each = buses[bus & 1U];
    {
        std::lock_guard<std::mutex> lock(each.guard);
        if (!each.held || each.holder != std::this_thread::get_id()) return;
        each.held = false;
    }
    each.freed.notify_one();
}
} // namespace

TwoWire Wire(0);
#if SOC_I2C_NUM > 1
TwoWire Wire1(1);
#endif

// The C6's second bus is its LP I2C, whose pins are fixed: it starts only on GPIO6 and GPIO7 (SDA1, SCL1), as
// ESP-IDF's driver allows, and says so once otherwise. Its pins resolve as Arduino's initPins() does: the ones given,
// else the ones set before, else SDA1 and SCL1. Every other bus starts on any pins, as before.
bool TwoWire::begin(int sda, int scl, uint32_t frequency)
{
#if defined(CONFIG_IDF_TARGET_ESP32C6)
    if (_bus == 1U)
    {
        if (sda < 0) sda = _sda >= 0 ? _sda : SDA1;
        if (scl < 0) scl = _scl >= 0 ? _scl : SCL1;
        _sda = sda;
        _scl = scl;
        if (sda != SDA1 || scl != SCL1)
        {
            static bool said = false;
            if (!said)
            {
                said = true;
                char line[128];
                snprintf(line, sizeof(line),
                         "[virtual board] Wire1: the ESP32-C6's LP I2C is on SDA %d and SCL %d only, not %d and %d\r\n",
                         SDA1, SCL1, sda, scl);
                nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(line), strlen(line));
            }
            return false;
        }
    }
#else
    (void)sda;
    (void)scl;
#endif
    if (frequency > 0U) _clock = frequency;
    return true;
}

bool TwoWire::end() { return true; }

void TwoWire::beginTransmission(uint8_t address)
{
    take(_bus);
    _transmitting = true;
    _txAddress = address;
    _txLength = 0U;
    _txOverflow = false;
}

size_t TwoWire::write(uint8_t value) { return write(&value, 1U); }

size_t TwoWire::write(const uint8_t *data, size_t size)
{
    if (!_transmitting || data == nullptr) return 0U;
    size_t taken = 0U;
    while (taken < size && _txLength < sizeof(_tx)) _tx[_txLength++] = data[taken++];
    if (taken < size) _txOverflow = true;
    return taken;
}

uint8_t TwoWire::endTransmission(bool sendStop)
{
    if (!_transmitting) return 4U;
    _transmitting = false;
    const uint8_t result = _txOverflow ? 1U : (nivaloVirtualI2cWrite(_bus, _txAddress, _tx, _txLength) ? 0U : 2U);
    // Without a stop the bus stays this task's for the read that follows. A write that failed gives it back: on the
    // board endTransmission(false) sends nothing and answers 0, so the sketch always goes on to the requestFrom() that
    // lets the bus go; here a sketch that stops at the error mustn't keep it from every other task.
    if (sendStop || result != 0U) give(_bus);
    return result;
}

size_t TwoWire::requestFrom(uint16_t address, size_t size, bool)
{
    take(_bus);
    Received &into = received(this);
    into.index = 0U;
    into.length = 0U;
    if (size > sizeof(into.bytes)) size = sizeof(into.bytes);
    into.length = nivaloVirtualI2cRead(_bus, (uint8_t)address, into.bytes, size);
    give(_bus);
    return into.length;
}

int TwoWire::available()
{
    const Received &from = received(this);
    return (int)(from.length - from.index);
}

int TwoWire::read()
{
    Received &from = received(this);
    return from.index < from.length ? from.bytes[from.index++] : -1;
}

int TwoWire::peek()
{
    const Received &from = received(this);
    return from.index < from.length ? from.bytes[from.index] : -1;
}

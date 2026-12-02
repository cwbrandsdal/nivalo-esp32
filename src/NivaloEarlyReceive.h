#ifndef NIVALO_EARLY_RECEIVE_H
#define NIVALO_EARLY_RECEIVE_H

// The ESP32-S2's TinyUSB CDC receive queue (Arduino-ESP32 2.0.17's USBCDC) holds 256 bytes, and the
// core starts it, and USB, before setup(), so a host can send before the SDK runs. The SDK replaces it
// with one for a whole request (NivaloSerialPorts.cpp): the bytes already queued are taken out first
// and read back before anything else, so nothing is lost or reordered by the replacement. Without
// Arduino, so the host tests run it on a simulated queue.
//
// The caller suspends the scheduler around each attempt: on the single-core S2 the TinyUSB task, which
// fills the queue, can't run meanwhile. A full queue may have that task waiting for room in it (the core
// waits ten ticks, then drops the rest of the packet), so it is only emptied, not replaced; the caller
// lets the task finish into it and tries again.
//
// Receiver: int available() (-1 without a queue), int read(), size_t setRxBufferSize(size_t) (the new
// size, 0 on failure).

#include <stddef.h>
#include <stdint.h>

// Bytes taken out of the replaced queue, read back first.
class NivaloEarlyBytes
{
public:
    static const size_t Capacity = 512U;

    int available() const { return (int)(_count - _read); }
    int read() { return _read < _count ? _bytes[_read++] : -1; }
    int peek() const { return _read < _count ? _bytes[_read] : -1; }

    // Takes everything receiver holds; false when it holds more than there is room for.
    template <typename Receiver>
    bool takeAll(Receiver &receiver)
    {
        while (receiver.available() > 0)
        {
            if (_count == Capacity) return false;
            const int next = receiver.read();
            if (next < 0) break;
            _bytes[_count++] = (uint8_t)next;
        }
        return true;
    }

private:
    uint8_t _bytes[Capacity];
    size_t _count = 0U;
    size_t _read = 0U;
};

enum NivaloEnlargeResult
{
    // The queue holds a whole request now; what it held before is in the early bytes.
    NIVALO_ENLARGE_DONE,
    // It was full: emptied into the early bytes, not replaced. Try again once the USB task is done.
    NIVALO_ENLARGE_RETRY,
    // No queue, no room for its bytes, or no memory for the new one: it keeps its size.
    NIVALO_ENLARGE_FAILED
};

// One attempt, with the scheduler suspended: currentBytes is the queue's size now (the core's 256).
template <typename Receiver>
NivaloEnlargeResult nivaloEnlargeReceiveQueue(Receiver &receiver, NivaloEarlyBytes &early, size_t bytes,
                                              size_t currentBytes)
{
    const int waiting = receiver.available();
    if (waiting < 0) return NIVALO_ENLARGE_FAILED;
    const bool full = (size_t)waiting >= currentBytes;
    if (!early.takeAll(receiver)) return NIVALO_ENLARGE_FAILED;
    if (full) return NIVALO_ENLARGE_RETRY;
    return receiver.setRxBufferSize(bytes) == bytes ? NIVALO_ENLARGE_DONE : NIVALO_ENLARGE_FAILED;
}

#endif

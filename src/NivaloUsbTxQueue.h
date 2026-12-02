#ifndef NIVALO_USB_TX_QUEUE_H
#define NIVALO_USB_TX_QUEUE_H

// What the SDK writes to TinyUSB CDC (the ESP32-S2's own USB; NivaloSerialPorts.h), queued in front
// of TinyUSB's 64-byte FIFO. Without Arduino, so the host tests run it on a simulated bus that mounts,
// suspends and resumes.
//
// - Bytes go to the FIFO only while the bus is ready (mounted and not suspended), DTR or not. While it
//   is suspended they wait here; a transfer is started (flush) on every pump(), so bytes the FIFO took
//   before a suspend leave after the resume even when nothing new is written.
// - Each write is a chunk with an absolute deadline: the one setNextDeadline() gave it (a CLI reply's
//   own deadline, NivaloCliSession.h), else DefaultDeadlineMs from now. A chunk past its deadline is
//   dropped before anything more of it goes to the FIFO, also while the bus is suspended.
// - Unmounted (no host), nothing is queued: what is written is dropped, as on a UART nobody listens to,
//   and what was queued is dropped, so a new host never gets an old one's bytes.
//
// Usb: bool mounted(), bool ready(), uint32_t writeAvailable(), uint32_t write(const uint8_t *, uint32_t),
// void flush().

#include <stddef.h>
#include <stdint.h>

template <typename Usb>
class NivaloUsbTxQueue
{
public:
    static const size_t Capacity = 512U;
    static const size_t MaxChunks = 8U;
    static const uint32_t DefaultDeadlineMs = 250U;

    // The deadline (absolute ms) of the next write only.
    void setNextDeadline(uint32_t deadlineMs)
    {
        _hint = deadlineMs;
        _hinted = true;
    }

    int availableForWrite(Usb &usb, uint32_t now)
    {
        pump(usb, now);
        return _chunks == MaxChunks ? 0 : (int)(Capacity - _count);
    }

    // What of data the queue took (all of it while unmounted, where it is dropped).
    size_t write(Usb &usb, uint32_t now, const uint8_t *data, size_t size)
    {
        const bool hinted = _hinted;
        _hinted = false;
        pump(usb, now);
        if (!usb.mounted()) return size;
        if (_chunks == MaxChunks || size == 0U) return 0U;
        const size_t taken = size < Capacity - _count ? size : Capacity - _count;
        if (taken == 0U) return 0U;
        for (size_t index = 0U; index < taken; ++index) _bytes[(_head + _count + index) % Capacity] = data[index];
        Chunk &chunk = _chunk[(_firstChunk + _chunks) % MaxChunks];
        chunk.length = taken;
        chunk.deadline = hinted ? _hint : now + DefaultDeadlineMs;
        ++_chunks;
        _count += taken;
        pump(usb, now);
        return taken;
    }

    void pump(Usb &usb, uint32_t now)
    {
        if (!usb.mounted())
        {
            clear();
            return;
        }
        // Past their deadline: gone before any more of them reaches the FIFO.
        while (_chunks > 0U && (int32_t)(now - _chunk[_firstChunk].deadline) >= 0) dropFirstChunk();
        if (!usb.ready()) return;
        while (_chunks > 0U)
        {
            Chunk &first = _chunk[_firstChunk];
            if ((int32_t)(now - first.deadline) >= 0)
            {
                dropFirstChunk();
                continue;
            }
            const uint32_t room = usb.writeAvailable();
            size_t piece = first.length;
            if (piece > Capacity - _head) piece = Capacity - _head;
            if (piece > room) piece = room;
            if (piece == 0U) break;
            const uint32_t written = usb.write(_bytes + _head, (uint32_t)piece);
            if (written == 0U) break;
            consume(written);
        }
        // Starts a transfer of whatever the FIFO holds, also bytes it took before a suspend.
        usb.flush();
    }

    bool empty() const { return _chunks == 0U; }
    size_t queued() const { return _count; }
    // Chunks dropped at their deadline since the last call.
    uint32_t takeExpired()
    {
        const uint32_t expired = _expired;
        _expired = 0U;
        return expired;
    }

private:
    struct Chunk
    {
        size_t length;
        uint32_t deadline;
    };

    void consume(size_t bytes)
    {
        Chunk &first = _chunk[_firstChunk];
        _head = (_head + bytes) % Capacity;
        _count -= bytes;
        first.length -= bytes;
        if (first.length == 0U)
        {
            _firstChunk = (_firstChunk + 1U) % MaxChunks;
            --_chunks;
        }
    }
    void dropFirstChunk()
    {
        const size_t length = _chunk[_firstChunk].length;
        _head = (_head + length) % Capacity;
        _count -= length;
        _chunk[_firstChunk].length = 0U;
        _firstChunk = (_firstChunk + 1U) % MaxChunks;
        --_chunks;
        ++_expired;
    }
    void clear()
    {
        _head = _count = 0U;
        _firstChunk = _chunks = 0U;
    }

    uint8_t _bytes[Capacity];
    Chunk _chunk[MaxChunks] = {};
    size_t _head = 0U;
    size_t _count = 0U;
    size_t _firstChunk = 0U;
    size_t _chunks = 0U;
    uint32_t _hint = 0U;
    bool _hinted = false;
    uint32_t _expired = 0U;
};

#endif

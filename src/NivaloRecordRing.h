#ifndef NIVALO_RECORD_RING_H
#define NIVALO_RECORD_RING_H

// A bounded queue of records of their real length between two tasks: one posting, one taking (the sketch's task and
// the Nivalo service task, Nivalo.cpp). Without Arduino, so the host tests run it on real threads (test_record_ring).
// It keeps what NivaloMailbox does for records of one size, with Bytes of storage shared by up to Records records
// instead of one slot of the largest size each (nivalo-esp32#190, #184):
//
// - Its storage is inside the object: Bytes for the records and a small index of where each one lies. Nothing is
//   allocated later.
// - Nothing waits: reserve() and post() answer NULL or false at once when the record doesn't fit, front() NULL when
//   the ring is empty. A record that doesn't fit is refused; one posted is never overwritten or dropped, except by
//   discard().
// - Records come out whole, once each and in the order they were posted, each in one piece: a record that doesn't
//   fit before the end of the storage goes to its start, when that part is free. An empty ring starts at the beginning
//   again, so a record of up to Bytes always fits into an empty ring.
// - The poster writes a record and its index entry before it publishes them, and the taker reads them before it frees
//   them. Each reads the other's counter with acquire and writes its own with release. The poster reads the index
//   entries of the oldest and the newest record, which only it writes.
// - Exactly one task posts and one task takes, never an interrupt. discard() belongs to the taker.

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <atomic>

template <uint32_t Bytes, uint32_t Records>
class NivaloRecordRing
{
    // The counters count records and run freely, wrapping at 2^32: the index entry (counter % Records) stays in step
    // across the wrap only when Records divides 2^32. An entry's offset and length are 16-bit.
    static_assert(Records > 0U && (Records & (Records - 1U)) == 0U, "NivaloRecordRing: Records must be a power of two");
    static_assert(Bytes > 0U && Bytes <= 0xFFFFU, "NivaloRecordRing: Bytes must fit an index entry");

public:
    // The longest record: the whole storage.
    static const uint32_t MaxRecord = Bytes;

    // start: where both counters begin (the tests start near the wrap).
    explicit NivaloRecordRing(uint32_t start = 0U) : _bytes(), _index(), _posted(start), _taken(start) {}
    NivaloRecordRing(const NivaloRecordRing &) = delete;
    NivaloRecordRing &operator=(const NivaloRecordRing &) = delete;

    // --- The posting task -------------------------------------------------------------------------------------------

    // A record of length bytes (1 to MaxRecord) would be taken now.
    bool fits(size_t length) const { return place(length) != NoRoom; }

    // For a record built in place: room for one of up to capacity bytes (NULL when it doesn't fit), which commit()
    // then publishes at its real length. Nothing else writes there until the taker frees it. A reservation that is
    // never committed leaves the ring as it was.
    uint8_t *reserve(size_t capacity)
    {
        const uint32_t offset = place(capacity);
        if (offset == NoRoom) return nullptr;
        _reserved = offset;
        _reservedCapacity = static_cast<uint32_t>(capacity);
        return _bytes + offset;
    }
    // Publishes the reserved record with length bytes, 1 up to the capacity reserved; false (and nothing published)
    // for another length or without a reservation.
    bool commit(size_t length)
    {
        if (_reservedCapacity == 0U || length == 0U || length > _reservedCapacity) return false;
        const uint32_t posted = _posted.load(std::memory_order_relaxed);
        Entry &entry = _index[posted % Records];
        entry.offset = static_cast<uint16_t>(_reserved);
        entry.length = static_cast<uint16_t>(length);
        _reservedCapacity = 0U;
        _posted.store(posted + 1U, std::memory_order_release);
        return true;
    }
    // A record copied in whole.
    bool post(const void *data, size_t length)
    {
        uint8_t *at = reserve(length);
        if (at == nullptr) return false;
        memcpy(at, data, length);
        return commit(length);
    }

    // --- The taking task --------------------------------------------------------------------------------------------

    // The oldest record and its length (NULL when empty), which stays put until pop() frees it.
    const uint8_t *front(size_t *length) const
    {
        const uint32_t taken = _taken.load(std::memory_order_relaxed);
        if (_posted.load(std::memory_order_acquire) == taken) return nullptr;
        const Entry &entry = _index[taken % Records];
        if (length != nullptr) *length = entry.length;
        return _bytes + entry.offset;
    }
    void pop()
    {
        const uint32_t taken = _taken.load(std::memory_order_relaxed);
        if (_posted.load(std::memory_order_acquire) != taken) _taken.store(taken + 1U, std::memory_order_release);
    }
    // Drops every record posted before this call.
    void discard() { _taken.store(_posted.load(std::memory_order_acquire), std::memory_order_release); }
    bool empty() const { return _posted.load(std::memory_order_acquire) == _taken.load(std::memory_order_relaxed); }

    // --- Either task ------------------------------------------------------------------------------------------------

    // How many records were posted, and taken (or discarded), so far. They run freely and wrap; compare them as
    // (int32_t)(a - b).
    uint32_t postedCount() const { return _posted.load(std::memory_order_acquire); }
    uint32_t takenCount() const { return _taken.load(std::memory_order_acquire); }

private:
    struct Entry
    {
        uint16_t offset;
        uint16_t length;
    };
    static const uint32_t NoRoom = 0xFFFFFFFFU;

    // The posting task: where a record of length bytes goes now, or NoRoom. The records in the ring lie in order from
    // the oldest's offset (read) to the newest's end (write), wrapping at most once to the start: what is free is
    // [write, read) after a wrap, or [write, Bytes) and [0, read) before one.
    uint32_t place(size_t length) const
    {
        if (length == 0U || length > Bytes) return NoRoom;
        const uint32_t posted = _posted.load(std::memory_order_relaxed);
        const uint32_t taken = _taken.load(std::memory_order_acquire);
        const uint32_t queued = posted - taken;
        if (queued == 0U) return 0U;
        if (queued >= Records) return NoRoom;
        const Entry &newest = _index[(posted - 1U) % Records];
        const uint32_t write = static_cast<uint32_t>(newest.offset) + newest.length;
        const uint32_t read = _index[taken % Records].offset;
        if (write > read)
        {
            if (Bytes - write >= length) return write;
            return read >= length ? 0U : NoRoom;
        }
        return read - write >= length ? write : NoRoom;
    }

    uint8_t _bytes[Bytes];
    Entry _index[Records];
    // The poster's reservation: where it lies and how long it may be (0: none).
    uint32_t _reserved = 0U;
    uint32_t _reservedCapacity = 0U;
    std::atomic<uint32_t> _posted;
    std::atomic<uint32_t> _taken;
};

#endif

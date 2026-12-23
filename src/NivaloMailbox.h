#ifndef NIVALO_MAILBOX_H
#define NIVALO_MAILBOX_H

// A bounded mailbox between two tasks: the sketch task and the Nivalo service task (Nivalo.cpp),
// one posting and the other taking. Without Arduino, so the host tests run it on real threads.
//
// - Its storage is Capacity records inside the object. Nothing is allocated later.
// - Nothing waits: post() returns false at once when the mailbox is full, take() when it is empty.
// - A full mailbox refuses the new record. A posted record is never overwritten or dropped, except
//   by discard().
// - Records come out whole, once each and in the order they were posted. The poster copies a record
//   into its slot before it publishes the slot, and the taker copies it out before it frees the
//   slot. Each reads the other's counter with acquire and writes its own with release.
// - Exactly one task posts and one task takes, never an interrupt. discard() belongs to the taker:
//   it drops what was posted before the call, such as work queued for an identity that has ended.
// - Records are plain data (trivially copyable), so no copy allocates or can fail.

#include <stdint.h>

#include <atomic>
#include <type_traits>

template <typename Record, uint32_t Capacity>
class NivaloMailbox
{
    // The counters run freely and wrap at 2^32. The slot (counter % Capacity) stays in step across
    // the wrap only when Capacity divides 2^32.
    static_assert(Capacity > 0U && (Capacity & (Capacity - 1U)) == 0U, "NivaloMailbox: Capacity must be a power of two");
    static_assert(std::is_trivially_copyable<Record>::value, "NivaloMailbox: a record must be plain data");

public:
    // start: where both counters begin (the tests start near the wrap).
    explicit NivaloMailbox(uint32_t start = 0U) : _slots(), _posted(start), _taken(start) {}
    NivaloMailbox(const NivaloMailbox &) = delete;
    NivaloMailbox &operator=(const NivaloMailbox &) = delete;

    // The posting task only: count more records would fit now.
    bool room(uint32_t count) const
    {
        return static_cast<uint32_t>(_posted.load(std::memory_order_relaxed) - _taken.load(std::memory_order_acquire)) +
                   count <=
               Capacity;
    }

    // The posting task only, for a large record built in place: the next free slot (NULL when full),
    // which commit() then publishes. Nothing else writes that slot until the taker frees it again.
    Record *reserve()
    {
        const uint32_t posted = _posted.load(std::memory_order_relaxed);
        if (static_cast<uint32_t>(posted - _taken.load(std::memory_order_acquire)) >= Capacity) return nullptr;
        return &_slots[posted % Capacity];
    }
    void commit() { _posted.store(_posted.load(std::memory_order_relaxed) + 1U, std::memory_order_release); }

    // The posting task only.
    bool post(const Record &record)
    {
        const uint32_t posted = _posted.load(std::memory_order_relaxed);
        if (static_cast<uint32_t>(posted - _taken.load(std::memory_order_acquire)) >= Capacity) return false;
        _slots[posted % Capacity] = record;
        _posted.store(posted + 1U, std::memory_order_release);
        return true;
    }

    // The taking task only.
    bool take(Record &record)
    {
        const uint32_t taken = _taken.load(std::memory_order_relaxed);
        if (_posted.load(std::memory_order_acquire) == taken) return false;
        record = _slots[taken % Capacity];
        _taken.store(taken + 1U, std::memory_order_release);
        return true;
    }

    // The taking task only, for a large record read in place: the oldest record (NULL when empty),
    // which stays put until pop() frees it.
    const Record *front() const
    {
        const uint32_t taken = _taken.load(std::memory_order_relaxed);
        if (_posted.load(std::memory_order_acquire) == taken) return nullptr;
        return &_slots[taken % Capacity];
    }
    void pop()
    {
        const uint32_t taken = _taken.load(std::memory_order_relaxed);
        if (_posted.load(std::memory_order_acquire) != taken) _taken.store(taken + 1U, std::memory_order_release);
    }

    // The taking task only: drops every record posted before this call.
    void discard() { _taken.store(_posted.load(std::memory_order_acquire), std::memory_order_release); }

    // The taking task only: nothing posted waits to be taken.
    bool empty() const { return _posted.load(std::memory_order_acquire) == _taken.load(std::memory_order_relaxed); }

    // Either task: how many records were posted, and taken (or discarded), so far. They run freely and wrap; compare
    // them as (int32_t)(a - b).
    uint32_t postedCount() const { return _posted.load(std::memory_order_acquire); }
    uint32_t takenCount() const { return _taken.load(std::memory_order_acquire); }

private:
    Record _slots[Capacity];
    std::atomic<uint32_t> _posted;
    std::atomic<uint32_t> _taken;
};

#endif

// The ring of records between two tasks (NivaloRecordRing.h): the reporter's outbox and the queue in front of the
// flash (nivalo-esp32#190, #184). Records of every length come out whole, once and in order; a full ring refuses and
// overwrites nothing; a record that doesn't fit before the end goes to the start; an empty ring takes the longest
// record wherever the last one ended; the counters cross the wrap; and the same on two real threads.
#include "NivaloRecordRing.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <thread>

namespace
{
void require(bool condition, const char *message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    std::exit(1);
}

// A record's bytes follow from its sequence number and length, so a torn, moved or overwritten record shows.
uint8_t byteOf(uint32_t sequence, size_t length, size_t at)
{
    return static_cast<uint8_t>(sequence * 131U + length * 7U + at * 29U + 1U);
}
void fill(uint8_t *data, uint32_t sequence, size_t length)
{
    for (size_t at = 0U; at < length; ++at) data[at] = byteOf(sequence, length, at);
}
bool whole(const uint8_t *data, size_t length, uint32_t sequence, size_t expected)
{
    if (length != expected) return false;
    for (size_t at = 0U; at < length; ++at)
        if (data[at] != byteOf(sequence, length, at)) return false;
    return true;
}

// The ring with what the test knows of it: each queued record and where it lies (from what reserve() gave). Every
// post is checked against the ring's rule, worked out here by brute force: a record goes right after the newest one,
// or at the start of the storage when that is free and right after the newest isn't, or at the start when the ring is
// empty; it never lies on a queued record; and the ring refuses only when it holds Records already or neither place
// is free.
template <uint32_t Bytes, uint32_t Records>
class Checked
{
public:
    explicit Checked(uint32_t start) : _ring(start)
    {
        // An empty ring places a record at the start of its storage; a reservation not committed changes nothing.
        _base = _ring.reserve(1U);
        require(_base != nullptr, "an empty ring gives room");
    }

    bool post(size_t length)
    {
        size_t expected = NoPlace;
        if (length >= 1U && length <= Bytes && _queued.size() < Records)
        {
            const size_t after = _queued.empty() ? 0U : _queued.back().offset + _queued.back().length;
            if (isFree(after, length))
                expected = after;
            else if (isFree(0U, length))
                expected = 0U;
        }
        require(_ring.fits(length) == (expected != NoPlace), "fits() says what reserve() does");
        uint8_t *at = _ring.reserve(length);
        if (at == nullptr)
        {
            require(expected == NoPlace, "a ring with room for a record refused it");
            return false;
        }
        require(expected != NoPlace, "a ring took a record it has no room for");
        const size_t offset = static_cast<size_t>(at - _base);
        require(offset == expected, "a record went elsewhere than after the newest, or the start");
        fill(at, _next, length);
        require(_ring.commit(length), "a reserved record is committed");
        _queued.push_back(Queued{_next++, offset, length});
        return true;
    }

    // Takes the oldest record and checks it; false when the ring is (and should be) empty.
    bool take()
    {
        size_t length = 0U;
        const uint8_t *record = _ring.front(&length);
        if (record == nullptr)
        {
            require(_queued.empty() && _ring.empty(), "a ring with records gave none");
            return false;
        }
        require(!_queued.empty(), "a record came out that was not posted");
        const Queued &oldest = _queued.front();
        require(record == _base + oldest.offset && whole(record, length, oldest.sequence, oldest.length),
                "a record came out torn, moved, overwritten or out of order");
        _ring.pop();
        _queued.pop_front();
        return true;
    }
    void takeAll()
    {
        while (take())
        {
        }
    }

    NivaloRecordRing<Bytes, Records> &ring() { return _ring; }
    size_t queued() const { return _queued.size(); }
    // Where the next record goes after the newest one.
    size_t end() const { return _queued.empty() ? 0U : _queued.back().offset + _queued.back().length; }

private:
    struct Queued
    {
        uint32_t sequence;
        size_t offset;
        size_t length;
    };
    static const size_t NoPlace = static_cast<size_t>(-1);

    bool isFree(size_t offset, size_t length) const
    {
        if (offset + length > Bytes) return false;
        for (const Queued &queued : _queued)
            if (offset < queued.offset + queued.length && queued.offset < offset + length) return false;
        return true;
    }

    NivaloRecordRing<Bytes, Records> _ring;
    const uint8_t *_base = nullptr;
    std::deque<Queued> _queued;
    uint32_t _next = 0U;
};

// Records of every length: as many of one length as the ring takes (full by bytes or by records, refused), one taken
// and one more posted (wrapped to the start when it fits there), then all of them out.
void everyLength()
{
    Checked<256U, 8U> checked(UINT32_MAX - 3U);
    require(!checked.post(0U) && !checked.post(257U), "an empty record and one longer than the ring are refused");
    for (size_t length = 1U; length <= 256U; ++length)
    {
        size_t posted = 0U;
        while (checked.post(length)) ++posted;
        require(posted == std::min<size_t>(256U / length, 8U),
                "an empty ring takes as many records of one length as its bytes and its index hold");
        require(checked.take(), "a full ring gives its oldest record");
        checked.post(length);
        checked.takeAll();
        // Mixed with the next length, so the newest record ends somewhere else each time.
        require(checked.post(length) && (length == 256U || checked.post(256U - length)),
                "an empty ring takes two records that fill it");
        checked.takeAll();
        require(checked.post(1U), "an empty ring takes a short record");
        checked.take();
    }
}

// The deadlock a plain ring of bytes has: the last record ended near the end, the ring is empty, and the longest record
// fits neither after it nor before it. This ring starts at the beginning again.
void emptyRingTakesTheLongest()
{
    Checked<64U, 8U> checked(0U);
    require(checked.post(40U) && checked.end() == 40U, "a record of 40 bytes");
    checked.takeAll();
    require(checked.post(64U), "an empty ring takes a record of its whole size");
    require(!checked.post(1U), "a ring filled by one record refuses the next");
    checked.takeAll();
    require(checked.post(30U) && checked.post(30U) && checked.take() && checked.post(20U) && checked.end() == 20U,
            "a record that doesn't fit before the end goes to the start");
    require(!checked.post(11U) && checked.post(10U), "after a wrap, only what lies between the newest and the oldest");
    checked.takeAll();
}

// Random lengths and random runs of takes, every step against the rule, with the counters crossing the wrap.
void randomRuns()
{
    Checked<512U, 16U> checked(UINT32_MAX - 1000U);
    uint32_t state = 12345U;
    const auto next = [&state]() {
        state = state * 1664525U + 1013904223U;
        return state >> 8;
    };
    for (int step = 0; step < 200000; ++step)
    {
        const uint32_t choice = next() % 8U;
        if (choice < 5U)
        {
            // Mostly short records, now and then one up to the whole ring.
            const uint32_t roll = next();
            const size_t length = roll % 10U == 0U ? 1U + next() % 512U : 1U + next() % 64U;
            checked.post(length);
        }
        else
        {
            for (uint32_t take = next() % 4U; take > 0U && checked.take(); --take)
            {
            }
        }
    }
    checked.takeAll();
    require(checked.ring().postedCount() == checked.ring().takenCount(), "everything posted was taken");
}

void reservations()
{
    NivaloRecordRing<64U, 4U> ring;
    uint8_t *first = ring.reserve(30U);
    require(first != nullptr, "an empty ring gives room");
    require(!ring.commit(31U) && !ring.commit(0U), "a record longer than its reservation, or empty, isn't published");
    require(ring.empty() && ring.reserve(64U) == first, "a reservation not committed leaves the ring as it was");
    require(ring.commit(64U) && !ring.commit(1U), "a reservation is committed once");
    require(ring.reserve(1U) == nullptr, "a full ring gives no room");
    size_t length = 0U;
    require(ring.front(&length) == first && length == 64U, "the committed record");
    ring.pop();
    require(ring.empty() && ring.front(&length) == nullptr, "each record comes out once");
    ring.pop();
    require(ring.postedCount() == 1U && ring.takenCount() == 1U, "pop() on an empty ring frees nothing");

    const uint8_t data[3] = {1U, 2U, 3U};
    require(ring.post(data, 3U) && ring.post(data, 2U), "records copied in");
    ring.discard();
    require(ring.empty(), "discard() drops what was posted before it");
    require(ring.post(data, 1U) && ring.front(&length) != nullptr && length == 1U, "and the ring takes records after");
}

// One task posts, the other takes, as the sketch's task and the service task do.
void twoThreads()
{
    static NivaloRecordRing<1024U, 32U> ring(UINT32_MAX - 100U);
    const uint32_t count = 300000U;
    const auto lengthOf = [](uint32_t sequence) {
        const uint32_t mixed = sequence * 2654435761U;
        return static_cast<size_t>(mixed % 16U == 0U ? 1U + (mixed >> 8) % 1024U : 1U + (mixed >> 8) % 96U);
    };
    std::thread poster([&]() {
        for (uint32_t sequence = 0U; sequence < count;)
        {
            const size_t length = lengthOf(sequence);
            uint8_t *at = ring.reserve(length);
            if (at == nullptr)
            {
                std::this_thread::yield();
                continue;
            }
            fill(at, sequence, length);
            if (!ring.commit(length)) std::abort();
            ++sequence;
        }
    });
    uint32_t expected = 0U;
    bool inOrder = true;
    while (expected < count)
    {
        size_t length = 0U;
        const uint8_t *record = ring.front(&length);
        if (record == nullptr)
        {
            std::this_thread::yield();
            continue;
        }
        inOrder = inOrder && whole(record, length, expected, lengthOf(expected));
        ring.pop();
        ++expected;
    }
    poster.join();
    require(inOrder, "between two threads every record comes out whole, once and in order");
    require(ring.empty(), "nothing comes out that was not posted");
}
} // namespace

int main()
{
    everyLength();
    emptyRingTakesTheLongest();
    randomRuns();
    reservations();
    twoThreads();
    std::cout << "record ring tests passed\n";
    return 0;
}

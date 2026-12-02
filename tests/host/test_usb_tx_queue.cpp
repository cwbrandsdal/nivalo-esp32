// The ESP32-S2's TinyUSB CDC as the SDK writes it (NivaloUsbTxQueue.h), on a simulated bus: bytes reach
// the host while the bus is ready, DTR or not; a suspend keeps them, and a transfer the FIFO held
// before it leaves after the resume even when nothing new is written; a chunk past its deadline never
// reaches the FIFO; a host that goes away takes nothing of the next one's.

#include "NivaloUsbTxQueue.h"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace
{
void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

// TinyUSB CDC's 64-byte TX FIFO: write() fills it whatever the bus state (as tud_cdc_n_write() does);
// flush() starts a transfer of what it holds only while the bus is ready, and the host takes a
// started transfer whole when it reads.
struct FakeUsb
{
    bool isMounted = true;
    bool suspended = false;
    std::string fifo;
    std::string inTransfer;
    std::string host;
    unsigned flushes = 0U;

    bool mounted() { return isMounted; }
    bool ready() { return isMounted && !suspended; }
    uint32_t writeAvailable() { return (uint32_t)(64U - fifo.size()); }
    uint32_t write(const uint8_t *data, uint32_t size)
    {
        const uint32_t taken = size < writeAvailable() ? size : writeAvailable();
        fifo.append(reinterpret_cast<const char *>(data), taken);
        return taken;
    }
    void flush()
    {
        ++flushes;
        if (!ready() || !inTransfer.empty()) return;
        inTransfer = fifo;
        fifo.clear();
    }
    void hostReads()
    {
        host += inTransfer;
        inTransfer.clear();
    }
};

typedef NivaloUsbTxQueue<FakeUsb> Queue;

std::string text(size_t length, char fill)
{
    std::string line(length, fill);
    line[length - 1U] = '\n';
    return line;
}

size_t write(Queue &queue, FakeUsb &usb, uint32_t now, const std::string &bytes)
{
    return queue.write(usb, now, reinterpret_cast<const uint8_t *>(bytes.data()), bytes.size());
}

// Drives the bus: pump, the host reads, a millisecond passes.
void run(Queue &queue, FakeUsb &usb, uint32_t &now, int passes)
{
    for (int pass = 0; pass < passes; ++pass, ++now)
    {
        queue.pump(usb, now);
        usb.hostReads();
    }
}

void longLinesThroughTheFifo()
{
    Queue queue;
    FakeUsb usb;
    uint32_t now = 1000U;
    const std::string line = text(128U, 'a');
    require(queue.availableForWrite(usb, now) >= 128 && write(queue, usb, now, line) == line.size(),
            "a 128-byte console line didn't fit the queue");
    run(queue, usb, now, 10);
    require(usb.host == line && queue.empty(), "a line longer than the FIFO didn't arrive whole");
}

void suspendAndResume()
{
    Queue queue;
    FakeUsb usb;
    uint32_t now = 1000U;
    // The FIFO took 64 bytes, then the bus suspended before the transfer started.
    usb.suspended = true;
    const std::string first = text(64U, 'a');
    usb.write(reinterpret_cast<const uint8_t *>(first.data()), 64U);
    const std::string reply = text(100U, 'b');
    require(write(queue, usb, now, reply) == reply.size(), "a write during a suspend wasn't queued");
    run(queue, usb, now, 20);
    require(usb.host.empty() && queue.queued() == reply.size() && usb.fifo.size() == 64U,
            "bytes went to the FIFO or the host while the bus was suspended");
    // Resumed: the FIFO's own bytes leave first, without anything new written, then the queue.
    usb.suspended = false;
    run(queue, usb, now, 20);
    require(usb.host == first + reply && queue.empty(), "after the resume the host didn't get everything, in order: " +
                                                            std::to_string(usb.host.size()) + " bytes");
    // The case of the review: only the FIFO holds bytes when the bus resumes; the queue is empty.
    usb.host.clear();
    usb.suspended = true;
    usb.write(reinterpret_cast<const uint8_t *>(first.data()), 64U);
    run(queue, usb, now, 5);
    usb.suspended = false;
    run(queue, usb, now, 3);
    require(usb.host == first, "a transfer left in the FIFO by a suspend wasn't started after the resume");
}

void deadlines()
{
    Queue queue;
    FakeUsb usb;
    uint32_t now = 1000U;
    usb.suspended = true;
    // A reply with its own deadline, then a console line with the default one.
    queue.setNextDeadline(now + 100U);
    const std::string reply = text(80U, 'r');
    const std::string line = text(60U, 'l');
    require(write(queue, usb, now, reply) == reply.size() && write(queue, usb, now, line) == line.size(), "test setup");
    now += 100U;
    usb.suspended = false;
    run(queue, usb, now, 10);
    require(usb.host == line && queue.takeExpired() == 1U, "a reply past its deadline reached the host: " + usb.host);
    // Unhinted chunks expire DefaultDeadlineMs after they were written, also while suspended.
    usb.host.clear();
    usb.suspended = true;
    require(write(queue, usb, now, line) == line.size(), "test setup");
    now += Queue::DefaultDeadlineMs;
    queue.pump(usb, now);
    require(queue.empty() && queue.takeExpired() == 1U, "a chunk outlived its deadline while the bus was suspended");
    usb.suspended = false;
    run(queue, usb, now, 5);
    require(usb.host.empty(), "an expired chunk reached the host after the resume");
}

void noHost()
{
    Queue queue;
    FakeUsb usb;
    uint32_t now = 1000U;
    usb.suspended = true;
    require(write(queue, usb, now, text(50U, 'o')) == 50U, "test setup");
    usb.isMounted = false;
    require(write(queue, usb, now, text(70U, 'x')) == 70U && queue.empty(), "with no host, bytes were kept");
    usb.isMounted = true;
    usb.suspended = false;
    run(queue, usb, now, 5);
    require(usb.host.empty(), "a new host got the old host's bytes");
    const std::string fresh = text(30U, 'n');
    require(write(queue, usb, now, fresh) == fresh.size(), "test setup");
    run(queue, usb, now, 5);
    require(usb.host == fresh, "the new host didn't get its own bytes");
}
} // namespace

int main()
{
    longLinesThroughTheFifo();
    suspendAndResume();
    deadlines();
    noHost();
    std::cout << "USB TX queue: written while ready, DTR or not; kept across a suspend and flushed after it; never past "
                 "a deadline; nothing for a new host\n";
    return 0;
}

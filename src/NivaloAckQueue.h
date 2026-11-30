#ifndef NIVALO_ACK_QUEUE_H
#define NIVALO_ACK_QUEUE_H

// The ACKs a device could not send yet (NivaloDevice), oldest first. Without Arduino, so the host
// tests run it. Nothing queued is ever pushed out, and nothing is sent twice from it:
// - a new operation is consumed only while there is room for both its ACKs (roomForOperation():
//   accepted, then its result);
// - while an operation's result is still owed, the last free slot is kept for that result, so a
//   repeat (running, an answer from the journal) never takes it;
// - an ACK already queued is not queued again; the drain sends it once.

#include <stddef.h>
#include <stdint.h>

#include "NivaloExecutor.h"
#include "NivaloUplink.h"
#include "NivaloWire.h"

class NivaloAckQueue
{
public:
    static const size_t Capacity = 6U;
    struct Entry
    {
        NivaloAck ack;
        // The message chosen when the ACK was queued, for an envelope built later.
        char message[NivaloV11::MaxAckMessageBytes + 1U] = {0};
        // The envelope once built: a retry sends identical bytes (section 3).
        uint16_t length = 0U;
        char bytes[NivaloAckEnvelopeCapacity] = {0};
    };

    bool roomForOperation() const { return _count + 2U <= Capacity; }
    // The same ACK (operation, sequence, status and code) is queued.
    bool holds(const NivaloAck &ack) const;
    // Queues ack behind the others, with its message and, when built already, its envelope. True
    // when it is queued (or was already). False when it is not: the queue is full, or only the slot
    // kept for an owed result is free (resultOwed: an operation is active, and ack is not its
    // result).
    bool keep(const NivaloAck &ack, const char *message, const char *bytes, uint16_t length, bool resultOwed);
    size_t count() const { return _count; }
    Entry &front() { return _entries[0]; }
    void popFront();

private:
    Entry _entries[Capacity];
    size_t _count = 0U;
};

#endif

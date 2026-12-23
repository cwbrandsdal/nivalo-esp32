#include "NivaloAckQueue.h"

#include <string.h>

bool NivaloAckQueue::holds(const NivaloAck &ack) const
{
    for (size_t i = 0U; i < _count; i++)
    {
        const NivaloAck &queued = _entries[i].ack;
        if (queued.seq == ack.seq && queued.operationClass == ack.operationClass &&
            queued.result.status == ack.result.status && queued.result.code == ack.result.code &&
            queued.result.reason == ack.result.reason && queued.result.confirmed == ack.result.confirmed &&
            strcmp(queued.id, ack.id) == 0)
        {
            return true;
        }
    }
    return false;
}

bool NivaloAckQueue::keep(const NivaloAck &ack, const char *message, const char *bytes, uint16_t length,
                          bool resultOwed)
{
    if (holds(ack))
    {
        return true;
    }
    if (_count >= (resultOwed ? Capacity - 1U : Capacity))
    {
        return false;
    }
    Entry &entry = _entries[_count++];
    entry.ack = ack;
    entry.message[0] = '\0';
    if (message != NULL && strlen(message) < sizeof(entry.message))
    {
        memcpy(entry.message, message, strlen(message) + 1U);
    }
    entry.length = bytes != NULL && length < sizeof(entry.bytes) ? length : 0U;
    if (entry.length > 0U)
    {
        memcpy(entry.bytes, bytes, entry.length);
        entry.bytes[entry.length] = '\0';
    }
    return true;
}

void NivaloAckQueue::popFront()
{
    if (_count == 0U)
    {
        return;
    }
    for (size_t i = 1U; i < _count; i++)
    {
        _entries[i - 1U] = _entries[i];
    }
    _count--;
}

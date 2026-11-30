#ifndef NIVALO_MQTT_FRAMER_H
#define NIVALO_MQTT_FRAMER_H

// Follows the MQTT 3.1.1 framing of the inbound byte stream (fixed header, Remaining Length,
// body) so the session state counts only complete packets from the broker as evidence that it is
// still there. Arduino-free; the host tests drive it directly.

#include <stdint.h>

class NivaloMqttFramer
{
public:
    // A new connection: the next byte is a fixed header.
    void reset()
    {
        _state = Header;
        _remaining = 0U;
        _multiplier = 1U;
        _lengthBytes = 0U;
        _broken = false;
    }

    // One inbound byte. True when it completed a packet. After a malformed Remaining Length the
    // stream is no longer followed and nothing counts until reset().
    bool feed(uint8_t byte)
    {
        if (_broken)
        {
            return false;
        }
        switch (_state)
        {
        case Header:
            _state = Length;
            _remaining = 0U;
            _multiplier = 1U;
            _lengthBytes = 0U;
            return false;
        case Length:
            _remaining += (uint32_t)(byte & 0x7FU) * _multiplier;
            _multiplier *= 128U;
            _lengthBytes++;
            if ((byte & 0x80U) != 0U)
            {
                // At most four Remaining Length bytes (MQTT 3.1.1 section 2.2.3).
                _broken = _lengthBytes >= 4U;
                return false;
            }
            if (_remaining == 0U)
            {
                _state = Header;
                return true;
            }
            _state = Body;
            return false;
        default:
            if (--_remaining == 0U)
            {
                _state = Header;
                return true;
            }
            return false;
        }
    }

private:
    enum State
    {
        Header,
        Length,
        Body
    };
    State _state = Header;
    uint32_t _remaining = 0U;
    uint32_t _multiplier = 1U;
    uint8_t _lengthBytes = 0U;
    bool _broken = false;
};

#endif

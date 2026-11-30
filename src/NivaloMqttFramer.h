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
        _subackCodes = 0U;
        _subackGranted = false;
        _state = Header;
        _remaining = 0U;
        _multiplier = 1U;
        _lengthBytes = 0U;
        _broken = false;
    }

    static constexpr uint8_t Suback = 9U;

    // One inbound byte. Returns the MQTT packet type (1-15, the fixed header's upper four bits)
    // when it completed a packet, else 0. After a malformed Remaining Length the stream is no
    // longer followed and nothing counts until reset().
    uint8_t feed(uint8_t byte)
    {
        if (_broken)
        {
            return 0U;
        }
        switch (_state)
        {
        case Header:
            _type = (uint8_t)(byte >> 4);
            _bodyIndex = 0U;
            _subackCodes = 0U;
            _subackGranted = true;
            _state = Length;
            _remaining = 0U;
            _multiplier = 1U;
            _lengthBytes = 0U;
            return 0U;
        case Length:
            _remaining += (uint32_t)(byte & 0x7FU) * _multiplier;
            _multiplier *= 128U;
            _lengthBytes++;
            if ((byte & 0x80U) != 0U)
            {
                // At most four Remaining Length bytes (MQTT 3.1.1 section 2.2.3).
                _broken = _lengthBytes >= 4U;
                return 0U;
            }
            if (_remaining == 0U)
            {
                _state = Header;
                return complete();
            }
            _state = Body;
            return 0U;
        default:
            // SUBACK: a 2-byte packet identifier, then one return code per filter. Only 0x00-0x02
            // (the granted QoS) are success; 0x80 refuses and anything else is reserved, so it
            // counts as refused too (MQTT 3.1.1 section 3.9.3).
            if (_type == Suback && _bodyIndex++ >= 2U)
            {
                _subackCodes++;
                _subackGranted = _subackGranted && byte <= 0x02U;
            }
            if (--_remaining == 0U)
            {
                _state = Header;
                return complete();
            }
            return 0U;
        }
    }

    // Right after feed() returned Suback: every return code of it granted its subscription.
    bool subackGranted() const { return _type == Suback && _subackCodes > 0U && _subackGranted; }

private:
    // Type 0 is reserved in MQTT 3.1.1: such a packet still ends, but reports nothing.
    uint8_t complete() const { return _type; }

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
    uint8_t _type = 0U;
    uint32_t _bodyIndex = 0U;
    uint32_t _subackCodes = 0U;
    bool _subackGranted = false;
    bool _broken = false;
};

#endif

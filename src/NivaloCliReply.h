#ifndef NIVALO_CLI_REPLY_H
#define NIVALO_CLI_REPLY_H

// The provisioning CLI's replies on its port, without Arduino so the host tests run them on a port
// that loses bytes (NivaloProvisioning.cpp is the device's use).
//
// - A reply is "\n", its JSON and "\n", in one write. The leading "\n" ends whatever the port left
//   of anything before it, so every reply is a line of its own; the CLI skips the empty line.
// - USB Serial/JTAG (HWCDC, Arduino-ESP32 2.0.17) loses bytes while the host is not reading: a
//   write keeps what fits in its 256-byte buffer, a write while it thinks the host is gone drops the
//   oldest queued bytes for the new ones, and a flush() that gets no progress drops everything
//   queued. What a write returns says nothing about the bytes it reported written and later lost,
//   so no reply can rely on how the one before it ended. A reply that lost bytes is a line the CLI
//   skips (it does not parse, or it carries another request's ID) or, mostly, refuses by its field
//   checks; a line has no checksum.
// - Nothing else is written to the port between replies: the console writes nothing there once a
//   CLI request has started on it (NivaloConsoleQueue.h), and every reply answers one.

#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>

class NivaloCliReplyWriter
{
public:
    // The longest reply (a claim's, 173 bytes), with the "\n" before and after it, and room to spare.
    static const size_t Capacity = 256U;

    // Writes reply as one line to port (anything with size_t write(const uint8_t *, size_t)). False
    // when the port reported taking less than all of it, or (never for the CLI's replies) it does
    // not fit, in which case nothing is written.
    template <typename Port>
    static bool write(Port &port, JsonVariantConst reply)
    {
        char frame[Capacity];
        frame[0] = '\n';
        // The JSON, then its "\n".
        const size_t room = Capacity - 2U;
        const size_t json = measureJson(reply);
        if (json == 0U || json > room || serializeJson(reply, frame + 1U, room) != json) return false;
        frame[json + 1U] = '\n';
        const size_t length = json + 2U;
        return port.write(reinterpret_cast<const uint8_t *>(frame), length) >= length;
    }
};

#endif

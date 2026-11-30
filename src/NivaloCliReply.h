#ifndef NIVALO_CLI_REPLY_H
#define NIVALO_CLI_REPLY_H

// The provisioning CLI's replies on its port, without Arduino so the host tests run them on a port
// that cuts writes short (NivaloProvisioning.cpp is the device's use).
//
// - A reply is one line, its JSON and "\n", in one write. Arduino-ESP32's ports take a prefix of
//   what a write gives them, so the host gets a reply whole or cut off, never with a piece missing
//   from its middle. (serializeJson() straight to the port writes it a piece at a time, and USB
//   Serial/JTAG drops any piece it has no room for within 100 ms.)
// - A port that takes less than all of a reply (USB Serial/JTAG while the host is not reading)
//   leaves that reply's line open, so the next reply starts with "\n". The cut reply is then a line
//   of its own, which the CLI skips (it is not JSON, or it answers a request no longer waited for),
//   and the next reply is a whole line again: a cut reply costs only itself.
// - Nothing else is written to the port while its line is open: the console writes nothing there
//   once a CLI request has started on it (NivaloConsoleQueue.h), and every reply answers one.

#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>

class NivaloCliReplyWriter
{
public:
    // The longest reply (a claim's, 173 bytes), with the "\n" before and after it, and room to spare.
    static const size_t Capacity = 256U;

    // Writes reply as one line to port (anything with size_t write(const uint8_t *, size_t)). False
    // when the port took less than all of it, or (never for the CLI's replies) it does not fit, in
    // which case nothing is written.
    template <typename Port>
    bool write(Port &port, JsonVariantConst reply)
    {
        char frame[Capacity];
        size_t length = 0U;
        if (_open) frame[length++] = '\n';
        // The JSON, then its "\n".
        const size_t room = Capacity - length - 1U;
        const size_t json = measureJson(reply);
        if (json == 0U || json > room || serializeJson(reply, frame + length, room) != json) return false;
        length += json;
        frame[length++] = '\n';
        const size_t taken = port.write(reinterpret_cast<const uint8_t *>(frame), length);
        // Nothing taken leaves the line as it was.
        if (taken >= length)
            _open = false;
        else if (taken > 0U)
            _open = true;
        return taken >= length;
    }

private:
    // The last reply was cut short: its line has no end yet.
    bool _open = false;
};

#endif

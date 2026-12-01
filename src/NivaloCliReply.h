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
#include <string.h>

// What nivalo.cli.identify.v1 reports after schema, requestId and ok, in this order.
struct NivaloCliIdentity
{
    const char *macAddress;  // the factory MAC, "24:6F:28:AB:CD:EF"
    const char *hardwareId;  // "esp32-" and 12 hex digits
    const char *environment; // what the image is built for: staging, production or developer
    const char *session;     // ok (a saved session in use), none, other-environment or unknown-environment
    const char *guard;       // the claim guard's cause (NivaloClaimGuard::describe()), NULL while it doesn't hold
    const char *deviceId;    // the device ID a USB provision would be admitted for (the journal's), NULL for none
};

// The first 8 hex digits of a canonical device ID ("7c9e6679" of 7c9e6679-7425-...): 36 characters,
// lower-case hex digits with dashes at 8, 13, 18 and 23, and nothing after them. False for anything
// else, which then gives no prefix. It stops at the first character out of place, so it never reads
// past the end of a shorter string.
inline bool nivaloCliDevicePrefix(const char *deviceId, char (&prefix)[9])
{
    if (deviceId == NULL) return false;
    for (size_t i = 0U; i < 36U; i++)
    {
        const char c = deviceId[i];
        const bool dash = i == 8U || i == 13U || i == 18U || i == 23U;
        if (dash ? c != '-' : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    if (deviceId[36] != '\0') return false;
    memcpy(prefix, deviceId, 8U);
    prefix[8] = '\0';
    return true;
}

// The identify reply's members. Older CLIs ignore the optional ones; the console's installer checks
// each: environment and session; guard only while the claim guard holds the board (#88); device
// (#48) whenever a USB provision would be admitted for a device ID, whatever the session, so the CLI
// can refuse to provision another device's board. That ID is the journal's
// (NivaloDeviceStore::provisionableDeviceId()), which provision compares a request's against; the
// caller passes NULL when provision is off, and a guard holding the board refuses provision too.
// device is the first 8 hex digits of that ID: a check against provisioning mistakes, not security
// (the ID isn't secret, and two devices share a prefix with probability 2^-32), at a third of the
// whole ID's bytes. An idle reply is as before. The longest is 251 bytes with both newlines
// (unknown-environment, unreadable:pendingV2); with a device, 240 (unknown-environment); within
// Capacity. The other strings are referenced, not copied: they must outlive the reply's serialisation.
inline void nivaloCliIdentityMembers(JsonObject reply, const NivaloCliIdentity &identity)
{
    reply["macAddress"] = identity.macAddress;
    reply["hardwareId"] = identity.hardwareId;
    reply["environment"] = identity.environment;
    reply["session"] = identity.session;
    char device[9];
    if (identity.guard != NULL)
        reply["guard"] = identity.guard;
    else if (nivaloCliDevicePrefix(identity.deviceId, device))
        reply["device"] = device; // a char array: the document keeps a copy
}

class NivaloCliReplyWriter
{
public:
    // The longest reply (an identify's with a guard, 251 bytes) with the "\n" before and after it.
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

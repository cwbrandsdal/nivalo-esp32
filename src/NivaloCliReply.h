#ifndef NIVALO_CLI_REPLY_H
#define NIVALO_CLI_REPLY_H

// The provisioning CLI's replies on its port, without Arduino so the host tests run them on a port
// that loses bytes (NivaloProvisioning.cpp is the device's use).
//
// - A reply is a frame: "\n", its JSON, "*" and its check, and "\n", in one write. The leading "\n"
//   ends whatever the port left of anything before it, so every reply is a line of its own; the
//   CLI skips the empty line.
// - The check (#49) is the CRC-16/CCITT-FALSE of the JSON, as 4 lower-case hex digits: the line is
//   {"schema":...}*xxxx. The CLI verifies it before it reads any member, so a line that lost a
//   piece of its middle, and is still JSON with the right request ID but a wrong value (a wrong MAC
//   in an identify reply), is refused like any other damaged line.
// - USB Serial/JTAG (HWCDC, Arduino-ESP32 2.0.17) loses bytes while the host is not reading: a
//   write keeps what fits in its 256-byte buffer, a write while it thinks the host is gone drops the
//   oldest queued bytes for the new ones, and a flush() that gets no progress drops everything
//   queued. What a write returns says nothing about the bytes it reported written and later lost,
//   so no reply can rely on how the one before it ended. A reply that lost bytes is a line the CLI
//   skips: its check fails, or it carries another request's ID.
// - Nothing else is written to the port between replies: the console writes nothing there once a
//   CLI request has started on it (NivaloConsoleQueue.h), and every reply answers one.
// - Every member is set here, so the host tests build each reply at its longest
//   (test_cli_reply.cpp, worstCaseFrames()): one more member that doesn't fit fails them.

#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// The replies, each named as the request it answers.
static const char NivaloCliIdentifySchema[] = "nivalo.cli.identify.v1";
static const char NivaloCliProvisionSchema[] = "nivalo.cli.provision.v1";
static const char NivaloCliClaimSchema[] = "nivalo.cli.claim.v1";
static const char NivaloCliSetupCodeSchema[] = "nivalo.cli.setup-code.v1";

// The members every reply starts with. requestId is 32 hex digits (isRequestId()).
inline void nivaloCliReplyHead(JsonObject reply, const char *schema, const char *requestId, bool ok)
{
    reply["schema"] = schema;
    reply["requestId"] = requestId;
    reply["ok"] = ok;
}

// What nivalo.cli.identify.v1 reports after schema, requestId and ok, in this order.
struct NivaloCliIdentity
{
    const char *macAddress;  // the factory MAC, "24:6F:28:AB:CD:EF"
    const char *hardwareId;  // "esp32-" and 12 hex digits
    const char *environment; // what the image is built for: staging, production or developer
    const char *session;     // ok (a saved session in use), none, other-environment or unknown-environment
    const char *guard;       // the claim guard's cause (NivaloClaimGuard::describe()), NULL while it doesn't hold
    const char *deviceId;    // the saved session's device ID, NULL without one
};

// The first 8 hex digits of a canonical device ID ("7c9e6679" of 7c9e6679-7425-...), or false
// for anything that doesn't start like one.
inline bool nivaloCliDevicePrefix(const char *deviceId, char (&prefix)[9])
{
    if (deviceId == NULL) return false;
    for (size_t i = 0U; i < 8U; i++)
    {
        const char c = deviceId[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        prefix[i] = c;
    }
    prefix[8] = '\0';
    return deviceId[8] == '-';
}

// The identify reply's members. Older CLIs ignore the optional ones; the console's installer checks
// each: environment and session; guard only while the claim guard holds the board (#88); device
// (#48) only while a saved session is in use and the guard doesn't hold the board, the one state in
// which the board takes a USB provision, so the CLI can refuse to provision another device's board.
// device is the first 8 hex digits of the session's device ID: a check against provisioning
// mistakes, not security (the ID isn't secret, and two devices share a prefix with probability
// 2^-32), at a third of the whole ID's bytes. An idle reply is as before. The longest frame is
// exactly Capacity, 256 bytes (production, unknown-environment and a guard of 20 characters, the
// most NivaloClaimGuard::DescribeCapacity holds); with a device, 228.
// The other strings are referenced, not copied: they must outlive the reply's serialisation.
inline void nivaloCliIdentityMembers(JsonObject reply, const NivaloCliIdentity &identity)
{
    reply["macAddress"] = identity.macAddress;
    reply["hardwareId"] = identity.hardwareId;
    reply["environment"] = identity.environment;
    reply["session"] = identity.session;
    char device[9];
    if (identity.guard != NULL)
        reply["guard"] = identity.guard;
    else if (strcmp(identity.session, "ok") == 0 && nivaloCliDevicePrefix(identity.deviceId, device))
        reply["device"] = device; // a char array: the document keeps a copy
}

// The claim reply's members once it succeeded: the hardware ID and the device ID it committed.
// Referenced, not copied, like the identify reply's.
inline void nivaloCliClaimMembers(JsonObject reply, const char *hardwareId, const char *deviceId)
{
    reply["hardwareId"] = hardwareId;
    reply["deviceId"] = deviceId;
}

// CRC-16/CCITT-FALSE: polynomial 0x1021, initial value 0xFFFF, input and output not reflected, no
// final XOR. Its check value, of "123456789", is 0x29B1.
inline uint16_t nivaloCliCrc16(const char *data, size_t length)
{
    uint16_t crc = 0xFFFFU;
    for (size_t index = 0U; index < length; ++index)
    {
        crc = (uint16_t)(crc ^ (uint16_t)((uint16_t)(uint8_t)data[index] << 8));
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000U) != 0U ? (uint16_t)((uint16_t)(crc << 1) ^ 0x1021U) : (uint16_t)(crc << 1);
    }
    return crc;
}

class NivaloCliReplyWriter
{
public:
    // The longest frame, "\n", JSON, check and "\n" (an identify's with a guard, exactly 256 bytes).
    static const size_t Capacity = 256U;
    // "*" and 4 hex digits.
    static const size_t CheckLength = 5U;
    static const size_t MaxJson = Capacity - 2U - CheckLength;

    // Writes reply as one frame to port (anything with size_t write(const uint8_t *, size_t)). False
    // when the port reported taking less than all of it, or (never for the CLI's replies) it does
    // not fit, in which case nothing is written.
    template <typename Port>
    static bool write(Port &port, JsonVariantConst reply)
    {
        static const char Digits[] = "0123456789abcdef";
        char frame[Capacity];
        frame[0] = '\n';
        // The JSON; serializeJson() ends it with a NUL, which the check's "*" replaces.
        const size_t json = measureJson(reply);
        if (json == 0U || json > MaxJson || serializeJson(reply, frame + 1U, json + 1U) != json) return false;
        const uint16_t check = nivaloCliCrc16(frame + 1U, json);
        char *end = frame + 1U + json;
        end[0] = '*';
        end[1] = Digits[(check >> 12) & 15U];
        end[2] = Digits[(check >> 8) & 15U];
        end[3] = Digits[(check >> 4) & 15U];
        end[4] = Digits[check & 15U];
        end[5] = '\n';
        const size_t length = json + 2U + CheckLength;
        return port.write(reinterpret_cast<const uint8_t *>(frame), length) >= length;
    }
};

#endif

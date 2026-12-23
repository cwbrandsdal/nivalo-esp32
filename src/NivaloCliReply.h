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
// - USB Serial/JTAG (HWCDC, Arduino-ESP32 4.0.0) loses bytes while the host is not reading: a
//   write keeps what fits in its 256-byte buffer and reports a short write once the host stops
//   taking bytes, a write while it thinks the host is gone drops the oldest queued bytes for the
//   new ones, and a flush() that finds the host gone drops everything queued. What a write
//   returns says nothing about the bytes it reported written and later lost, so no reply can
//   rely on how the one before it ended. A reply that lost bytes is a line the CLI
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
static const char NivaloCliInfoSchema[] = "nivalo.cli.info.v1";
static const char NivaloCliWifiScanSchema[] = "nivalo.cli.wifi-scan.v1";

// A port that takes no changes (NivaloCliSession::refuseChanges()): the reason its refusals give, and
// what info's state part says of it.
static const char NivaloCliReasonReadOnlyPort[] = "read-only-port";
static const char NivaloCliPortReadOnly[] = "read-only";
// Another change holds the board (a claim, a provision, the setup page's Wi-Fi change), or it is about
// to restart: a mutation, or a Wi-Fi scan, is refused with this reason.
static const char NivaloCliReasonBusy[] = "busy";
// A request longer than the frame limit (NivaloCliProvisioningPolicy::MaximumLineLength), refused on its
// first byte past it (NivaloCliSession.h).
static const char NivaloCliReasonTooLarge[] = "too-large";

// Why a claim was refused or didn't finish (#113): the claim reply's reason, and info's state part's
// claimFailure until the next claim starts. One word a client maps to its own message; the board's
// console says more.
// - wifi-not-found: the board saw no 2.4 GHz network of that name.
// - wifi-refused: the network refused the board, which mostly means a wrong password.
// - wifi-failed: no connection to the network within the claim's Wi-Fi window, for another reason.
// - wifi-lost: the board joined the network and lost it before the claim finished.
// - time: no network time (NTP, UDP port 123), which TLS needs.
// - unreachable: Nivalo's claim service couldn't be reached (DNS, TCP, an HTTP 5xx, 408 or 429).
// - tls: the secure connection to Nivalo failed (a certificate, the board's memory).
// - too-slow: no complete answer from the claim service within 40 s.
// - refused: the claim service refused the code (unknown, expired, used, locked, or the plan is full).
// - broker: the code was accepted, but Nivalo's MQTT broker refused the new identity.
// - storage: the board couldn't store the claim, may hold one its storage can't confirm, or takes no USB claims.
// - invalid: the request doesn't fit this board (another hardware ID, a field out of bounds).
// - interrupted: the setup button, the setup page or an erase ended the claim.
// - failed: anything else.
// A claim refused before it started may also give busy (another change holds the board) or claimed
// (the board is claimed already, with another code or other Wi-Fi details); those never become
// claimFailure.
static const char NivaloClaimFailureWifiNotFound[] = "wifi-not-found";
static const char NivaloClaimFailureWifiRefused[] = "wifi-refused";
static const char NivaloClaimFailureWifiFailed[] = "wifi-failed";
static const char NivaloClaimFailureWifiLost[] = "wifi-lost";
static const char NivaloClaimFailureTime[] = "time";
static const char NivaloClaimFailureUnreachable[] = "unreachable";
static const char NivaloClaimFailureTls[] = "tls";
static const char NivaloClaimFailureTooSlow[] = "too-slow";
static const char NivaloClaimFailureRefused[] = "refused";
static const char NivaloClaimFailureBroker[] = "broker";
static const char NivaloClaimFailureStorage[] = "storage";
static const char NivaloClaimFailureInvalid[] = "invalid";
static const char NivaloClaimFailureInterrupted[] = "interrupted";
static const char NivaloClaimFailureFailed[] = "failed";
static const char NivaloClaimRefusedClaimed[] = "claimed";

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
// whole ID's bytes. An idle reply is as before. The longest frame is exactly Capacity, 256 bytes
// (production, unknown-environment and a guard of 20 characters, the most
// NivaloClaimGuard::DescribeCapacity holds); with a device, 245 (unknown-environment).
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
    else if (nivaloCliDevicePrefix(identity.deviceId, device))
        reply["device"] = device; // a char array: the document keeps a copy
}

// The claim reply's members once it succeeded: the hardware ID and the device ID it committed.
// Referenced, not copied, like the identify reply's.
inline void nivaloCliClaimMembers(JsonObject reply, const char *hardwareId, const char *deviceId)
{
    reply["hardwareId"] = hardwareId;
    reply["deviceId"] = deviceId;
}

// nivalo.cli.wifi-scan.v1 (README, "Setup over USB"): {"schema","requestId"} scans and answers how
// many networks it kept; {"schema","requestId","index"} answers one of them, strongest first. A
// network's SSID is printable UTF-8 of 1 to 32 bytes (NivaloWifiScan.h), so the longest frame, every
// SSID byte a quote, is well under Capacity (test_cli_reply.cpp).
inline void nivaloCliWifiScanCountMembers(JsonObject reply, size_t count) { reply["count"] = count; }
inline void nivaloCliWifiScanNetworkMembers(JsonObject reply, size_t index, const char *ssid, int rssi, bool secure)
{
    reply["index"] = index;
    reply["ssid"] = ssid;
    reply["rssi"] = rssi;
    reply["secure"] = secure;
}

// nivalo.cli.info.v1 (README, "Setup over USB"): read-only facts about the running image, one part
// per request, {"schema","requestId","part"} with part image, hardware, origin or state. Each reply
// repeats part and the board's hardware ID, so a client can tell that every part came from the same
// board. A member the image doesn't know is left out. The longest frames are well under Capacity
// (test_cli_reply.cpp builds each at its longest).
static const char NivaloCliInfoImage[] = "image";
static const char NivaloCliInfoHardware[] = "hardware";
static const char NivaloCliInfoOrigin[] = "origin";
static const char NivaloCliInfoState[] = "state";
// claim (#113): why the last claim since boot failed. Its own part, so clients that check the state part's
// members (the console's installer) read boards that failed a claim as before.
static const char NivaloCliInfoClaim[] = "claim";

// The part a request names, as the SDK's constant, or NULL for anything else.
inline const char *nivaloCliInfoPart(const char *part)
{
    static const char *const Parts[] = {NivaloCliInfoImage, NivaloCliInfoHardware, NivaloCliInfoOrigin,
                                        NivaloCliInfoState, NivaloCliInfoClaim};
    for (size_t index = 0U; part != NULL && index < sizeof(Parts) / sizeof(Parts[0]); ++index)
        if (strcmp(part, Parts[index]) == 0) return Parts[index];
    return NULL;
}

struct NivaloCliInfo
{
    const char *hardwareId = NULL; // "esp32-" and 12 hex digits
    // image: the running image's descriptor; productId NULL for an image that installs over USB only.
    const char *productId = NULL;
    uint32_t securityVersion = 0U;
    // hardware: the chip target the image was built for (esp32, esp32s2, esp32s3 or esp32c3) and the
    // flash layout measured at boot (NULL until measured).
    const char *chipTarget = NULL;
    const char *layoutId = NULL;
    // origin: what the image is built for (staging, production or developer) and the canonical origin
    // a claim is sent to; NULL when it has none, or it is longer than MaxInfoOriginLength.
    const char *environment = NULL;
    const char *apiOrigin = NULL;
    // state: a valid setup code is stored; claim is claimed, claiming (a claim attempt is pending)
    // or none; port is NivaloCliPortReadOnly when the port the request came on takes no changes,
    // else NULL (left out); usb is the chip's USB setup when it isn't as it should be ("read-only"
    // or "unavailable", nivaloUsbSetupStatus()), else NULL (left out).
    bool setupCode = false;
    const char *claim = NULL;
    const char *port = NULL;
    const char *usb = NULL;
    // claim: why the last claim since boot failed (a NivaloClaimFailure reason, failure) while the state
    // part's claim is none, else NULL (left out).
    const char *claimFailure = NULL;
};

// The longest API origin an origin part carries; a longer one is left out.
static const size_t NivaloCliMaxInfoOriginLength = 64U;

// The members of one part (as nivaloCliInfoPart() returns it) after schema, requestId and ok.
// Referenced, not copied: the strings must outlive the reply's serialisation.
inline void nivaloCliInfoMembers(JsonObject reply, const char *part, const NivaloCliInfo &info)
{
    reply["part"] = part;
    reply["hardwareId"] = info.hardwareId;
    if (strcmp(part, NivaloCliInfoImage) == 0)
    {
        if (info.productId != NULL)
        {
            reply["firmwareProductId"] = info.productId;
            reply["securityVersion"] = info.securityVersion;
        }
    }
    else if (strcmp(part, NivaloCliInfoHardware) == 0)
    {
        if (info.chipTarget != NULL) reply["chipTarget"] = info.chipTarget;
        if (info.layoutId != NULL) reply["layoutId"] = info.layoutId;
    }
    else if (strcmp(part, NivaloCliInfoOrigin) == 0)
    {
        if (info.environment != NULL) reply["environment"] = info.environment;
        if (info.apiOrigin != NULL && strlen(info.apiOrigin) <= NivaloCliMaxInfoOriginLength)
            reply["apiOrigin"] = info.apiOrigin;
    }
    else if (strcmp(part, NivaloCliInfoState) == 0)
    {
        reply["setupCode"] = info.setupCode;
        if (info.claim != NULL) reply["claim"] = info.claim;
        if (info.port != NULL) reply["port"] = info.port;
        if (info.usb != NULL) reply["usb"] = info.usb;
    }
    else if (strcmp(part, NivaloCliInfoClaim) == 0)
    {
        if (info.claimFailure != NULL) reply["failure"] = info.claimFailure;
    }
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

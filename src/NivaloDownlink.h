#ifndef NIVALO_DOWNLINK_H
#define NIVALO_DOWNLINK_H

// Receiver for commands/{id} and ota/{id} (specs/cloud-mqtt-v1.1.md sections 3, 4, 10.4, 11), and for
// v1.2's x/down (section 18).

#include <ArduinoJson.h>
#include <stddef.h>
#include <stdint.h>

#include "NivaloWire.h"

struct NivaloOtaManifest
{
    char productId[37] = {0};
    uint32_t securityVersion = 0U;
    uint32_t sizeBytes = 0U;
    char sha256[65] = {0};
};

// One identified operation. Everything the executor needs is copied out of the MQTT buffer.
struct NivaloOperation
{
    NivaloOperationClass operationClass = NIVALO_OPERATION_COMMAND;
    char id[37] = {0};
    uint32_t seq = 0U;
    // SHA-256 of the exact bytes of the envelope's payload value as received.
    uint8_t fingerprint[32] = {0};
    // Payload schema, lifetime and (OTA) strict DER signature encoding all pass.
    bool valid = false;
    int64_t issuedAtMs = 0;
    int64_t expiresAtMs = 0;
    // This delivery's envelope sentAt: when the platform published it (server UTC, ms). It changes
    // with every republication; 0 when it could not be read.
    int64_t sentAtMs = 0;
    // This delivery's envelope session (nivalo-protocol#7): the session epoch the platform published
    // it for, after it had processed that session's birth. Changes with every republication; read
    // only for the application's session check (NivaloInvocation), it decides nothing here.
    bool sessionStamped = false;
    uint32_t stampBoot = 0U;
    uint32_t stampConnection = 0U;
    // Generic command. arguments holds the exact bytes of payload.arguments as received (a JSON
    // object, NUL-terminated); they are parsed once, by the handler's preparation, never
    // re-serialized.
    char command[65] = {0};
    char arguments[NivaloV11::MaxCommandBytes] = {0};
    size_t argumentsLength = 0U;
    // OTA job.
    NivaloOtaManifest manifest;
    char url[513] = {0};
    char keyId[65] = {0};
    char signature[97] = {0};
};

enum NivaloDownlinkOutcome
{
    // Not identified: dropped without an ACK.
    NIVALO_DOWNLINK_DROPPED = 0,
    // Identified: topic, size, encoding, JSON, complexity, envelope, device ID, correlation and
    // commandSeq are valid. operation->valid tells whether the rest is: the payload schema and
    // lifetime, firmware placement (no envelope firmware on an operation route) and, for OTA, the
    // strict DER signature encoding.
    NIVALO_DOWNLINK_IDENTIFIED = 1
};

// Parses one downlink without modifying payload. topics must be configured for this device.
NivaloDownlinkOutcome nivaloParseDownlink(const NivaloTopics &topics, const char *topic, const uint8_t *payload,
                                          size_t length, NivaloOperation *operation);

// --- x/down (v1.2) -----------------------------------------------------------------------------

// work in a welcome (section 18.1). A value the device doesn't know means wait.
enum NivaloWork : uint8_t
{
    NIVALO_WORK_NONE = 0,
    NIVALO_WORK_WAIT = 1,
    NIVALO_WORK_SLEEP = 2
};

// A welcome as the device acts on it: names it doesn't know are left out.
struct NivaloWelcome
{
    // The envelope's session: the connection it was published for.
    NivaloEpoch session;
    uint32_t q = 0U;
    // The known features it lists (NivaloFeature bits).
    uint8_t features = 0U;
    NivaloWork work = NIVALO_WORK_NONE;
    // With work sleep: the poll's backBy (UTC ms).
    int64_t backByMs = 0;
    // The id of the birth's crash, which the server has stored; empty when absent.
    char crash[37] = {0};
    // send lists definitions: the whole catalog again before the next poll.
    bool sendDefinitions = false;
    // A receipt for stored readings (kind saved, section 19.1): its stream and through. Only the session above and
    // these two are set for it.
    char savedStream[37] = {0};
    uint32_t savedThrough = 0U;
};

// A setting's value on the wire (section 20.1).
enum NivaloSettingType : uint8_t
{
    NIVALO_SETTING_BOOL = 1,
    NIVALO_SETTING_NUMBER = 2,
    NIVALO_SETTING_TEXT = 3
};
// At most 16 settings in a set, a poll and a sketch; a set's values take at most 1,024 bytes as sent
// (settings-bytes).
static const size_t NivaloSettingsMax = 16U;
static const size_t NivaloSettingsValuesBytes = 1024U;

// A set (section 20.2) as the device checks it: valid on the wire, every number exact. Names and texts point into
// the buffer the parser was given (the MQTT buffer, inside its callback), so they live only as long as it does.
struct NivaloSettingsSet
{
    // The envelope's session: the connection it was published for.
    NivaloEpoch session;
    uint32_t cat = 0U;
    uint32_t rev = 0U;
    uint8_t count = 0U;
    struct Entry
    {
        const char *name = NULL;
        uint8_t type = NIVALO_SETTING_BOOL;
        // A number in millionths (nivaloParseMicro()); a bool as 1 or 0.
        int64_t number = 0;
        // A text: settingText, NUL-terminated.
        const char *text = NULL;
        size_t textLength = 0U;
    } entries[NivaloSettingsMax];
};

enum NivaloXDownOutcome
{
    // Fails a check of section 4.4: no effect.
    NIVALO_XDOWN_DROPPED = 0,
    // Valid, of a kind this version doesn't take: no effect and no answer (section 1).
    NIVALO_XDOWN_IGNORED,
    NIVALO_XDOWN_WELCOME,
    // A valid set, in *set (only when set isn't NULL; otherwise a set is IGNORED).
    NIVALO_XDOWN_SETTINGS,
    // A `saved` (section 19.1): *welcome holds its session, stream and through.
    NIVALO_XDOWN_SAVED
};

// Parses one message on x/down (sections 1, 3, 4.4, 18.1, 20.2) in place: payload's bytes are changed (strings are
// cut in it), so it is called on the MQTT buffer once. A welcome is copied into *welcome; a set's names and texts
// stay in payload (NivaloSettingsSet).
NivaloXDownOutcome nivaloParseXDown(const NivaloTopics &topics, const char *topic, uint8_t *payload, size_t length,
                                    NivaloWelcome *welcome, NivaloSettingsSet *set = NULL);
bool nivaloValidWelcomePayload(JsonVariantConst payload);
// The settings payload's schema (settings.schema.json). Numbers are checked by type only here: a set on x/down has
// each number's text read exactly (nivaloParseMicro()), for its range and decimals, which a double can't tell.
bool nivaloValidSettingsPayload(JsonVariantConst payload);

// Schema checks, exposed for the conformance tests.
bool nivaloValidEnvelope(JsonVariantConst envelope);
bool nivaloValidFirmware(JsonVariantConst firmware);
// The envelope's session (nivalo-protocol#7): exactly boot and connection, each 1-4294967295.
bool nivaloValidSessionStamp(JsonVariantConst session);
bool nivaloValidCommandPayload(JsonVariantConst payload);
bool nivaloValidOtaPayload(JsonVariantConst payload);
bool nivaloValidOtaManifest(JsonVariantConst manifest);
bool nivaloValidPositiveUint32(JsonVariantConst value);
bool nivaloValidUtcValue(JsonVariantConst value);
bool nivaloValidUuidValue(JsonVariantConst value);
bool nivaloValidNameValue(JsonVariantConst value);
bool nivaloValidFunctionNameValue(JsonVariantConst value);
bool nivaloValidTextValue(JsonVariantConst value, size_t maxBytes);
// Command arguments: an object without null at any depth.
bool nivaloValidCommandArguments(JsonVariantConst arguments);

#endif

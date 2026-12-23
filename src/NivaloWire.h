#ifndef NIVALO_WIRE_H
#define NIVALO_WIRE_H

// Wire primitives of Nivalo cloud MQTT v1.1 and v1.2 (nivalo-protocol specs/cloud-mqtt-v1.1.md).
// Arduino-free so the host tests drive the same code as the firmware.

#include <stddef.h>
#include <stdint.h>

namespace NivaloV11
{
static const char SchemaMarker[] = "nivalo.iot.v1.1";
static const char TopicRoot[] = "nivalo/v1.1/devices/";

// Section 4.2.
static const size_t MaxUplinkBytes = 3072U;
static const size_t MaxCommandBytes = 1536U;
static const size_t MaxOtaBytes = 2048U;
// v1.2's routes: the poll on x/up, the welcome on x/down.
static const size_t MaxXUpBytes = 2304U;
static const size_t MaxXDownBytes = 1536U;
static const unsigned MaxFeatures = 16U;
static const unsigned MaxDepth = 8U;
static const unsigned MaxValues = 192U;
static const unsigned MaxSamples = 8U;
static const unsigned MaxReadings = 24U;
static const size_t MaxRawBytes = 512U;
static const size_t MaxUnitBytes = 32U;
static const size_t MaxEventRawBytes = 1024U;
static const size_t MaxAckMessageBytes = 95U;
static const int64_t GenericLifetimeMs = 900000;
static const int64_t OtaLifetimeMs = 7200000;
// Section 3: firmware.otaSlotBytes on a birth (nivalo-protocol#12), whole 4 KiB sectors.
static const uint32_t MinOtaSlotBytes = 65536U;
static const uint32_t MaxOtaSlotBytes = 16777216U;
static const uint32_t OtaSlotSectorBytes = 4096U;
// Section 10.4 step 2.
static const int64_t IssuedAheadMs = 2000;
// Section 8.1.
static const uint32_t HeartbeatIntervalMs = 600000UL;
static const uint32_t HeartbeatJitterMs = 30000UL;

static const size_t UuidLength = 36U;
static const size_t MaxNameLength = 64U;
static const size_t UtcCapacity = 25U; // YYYY-MM-DDTHH:MM:SS.mmmZ plus NUL
// Section 4.1: every timestamp is a date in 2020-2099 (common#/$defs/utc2099), in 64-bit time.
static const int MaxYear = 2099;
} // namespace NivaloV11

// --- Text and identifiers ----------------------------------------------------------------------

// Canonical lowercase hyphenated UUID, never all zeros (common#/$defs/uuid).
bool nivaloIsUuid(const char *value);
bool nivaloIsUuid(const char *value, size_t length);
// Name pattern ^[A-Za-z][A-Za-z0-9_.-]{0,63}$ (common#/$defs/name).
bool nivaloIsName(const char *value);
// flash, requestDefinitions, firmware.* and ota.* in any letter case.
bool nivaloIsReservedFunctionName(const char *value);
// A reported function name: a name that is not reserved.
bool nivaloIsFunctionName(const char *value);
// Text (common#/$defs/text) of at most maxBytes UTF-8 bytes: valid UTF-8, no leading or
// trailing space, no C0 control or DEL anywhere.
bool nivaloIsText(const char *value, size_t maxBytes);
// firmware.chipTarget (nivalo-protocol#14): esp32, esp32s2, esp32s3, esp32c3 or esp32c6 (in the C6's own build
// and a host build; NivaloWire.cpp).
bool nivaloIsChipTarget(const char *value);
// firmware.layoutId: 1-32 bytes of lowercase letters, digits and inner hyphens.
bool nivaloIsLayoutId(const char *value);
// Well-formed UTF-8 (RFC 3629) without U+0000.
bool nivaloIsUtf8(const char *value, size_t length);
// Decodes one well-formed UTF-8 sequence at *index and advances it.
bool nivaloUtf8Next(const char *value, size_t length, size_t *index, uint32_t *codePoint);
// Two names that differ only in ASCII letter case.
bool nivaloAsciiCaseEqual(const char *left, const char *right);
// Lowercase hex digits only, exactly length characters.
bool nivaloIsLowerHex(const char *value, size_t length);
// v1.2's open value (common#/$defs/token): 1-16 bytes of lowercase letters, digits and inner hyphens,
// starting with a letter.
bool nivaloIsToken(const char *value);
// A payload kind on x/up or x/down (common#/$defs/kind): ^[a-z][A-Za-z0-9]{0,31}$.
bool nivaloIsKind(const char *value);
// v1.2: a setting's name (common#/$defs/settingName): the name grammar, at most 24 bytes.
bool nivaloIsSettingName(const char *value);
// v1.2: a text setting's value (common#/$defs/settingText): 0-64 bytes of UTF-8 without U+0000, C0 controls or DEL.
bool nivaloIsSettingText(const char *value, size_t length);

// --- Time --------------------------------------------------------------------------------------

// common#/$defs/utc2099: YYYY-MM-DDTHH:MM:SS[.mmm]Z on a real calendar date in 2020-2099.
bool nivaloParseUtc(const char *value, int64_t *epochMs);
// Formats epochMs with exactly three fractional digits. False outside 2020-2099.
bool nivaloFormatUtc(int64_t epochMs, char *output, size_t capacity);

// --- Identifiers -------------------------------------------------------------------------------

// Random UUID v4 from 16 random bytes, canonical lowercase.
void nivaloFormatUuidV4(const uint8_t random[16], char output[37]);
// The last eight hex digits of an operation ID encode commandSeq (section 4.3).
bool nivaloSeqMatchesId(uint32_t seq, const char *operationId);

// --- Bounded JSON writer -----------------------------------------------------------------------

// Writes compact JSON into a caller buffer. Any overflow or misuse sets failed(); the output is
// then incomplete and must not be published.
class NivaloJsonWriter
{
public:
    NivaloJsonWriter(char *buffer, size_t capacity);
    void beginObject();
    void endObject();
    void beginArray();
    void endArray();
    void key(const char *name);
    void string(const char *value);
    void string(const char *value, size_t length);
    void uint(uint64_t value);
    void integer(int64_t value);
    void boolean(bool value);
    // Inserts already-validated JSON text verbatim as one value.
    void raw(const char *json, size_t length);
    // Exact decimal with at most six fractional digits; false if not finite or out of range.
    bool decimal(double value);
    // An exact decimal in millionths, in the writers' one form (nivaloFormatMicro()); false out of range.
    bool micro(int64_t value);

    bool failed() const { return _failed; }
    size_t length() const { return _length; }
    const char *c_str() const { return _buffer; }

private:
    void separator();
    void quoted(const char *value, size_t length);
    void put(char c);
    void put(const char *text, size_t length);
    char *_buffer;
    size_t _capacity;
    size_t _length = 0U;
    bool _failed = false;
    bool _needComma = false;
    bool _afterKey = false;
    unsigned _depth = 0U;
};

// Formats value as an exact decimal (no exponent, at most six fractional digits, trailing zeros
// trimmed) within +-4294967295.999999 (telemetry value, section 4.2).
bool nivaloFormatDecimal(double value, char *output, size_t capacity);

// --- Exact decimals in millionths (sections 4.1 and 20.1) --------------------------------------
// A setting's number, kept exactly: 0.1 is 100000, never a binary fraction.

// +-4294967295.999999, the telemetry value's range.
static const int64_t NivaloMaxMicro = 4294967295999999LL;
// The text of one JSON number token (2.1125e1, 0.10, -0) as millionths: false when it has more than six decimals
// or lies outside +-4294967295.999999.
bool nivaloParseMicro(const char *text, size_t length, int64_t *micro);
// The writers' one form (section 20.1): plain decimal, no exponent, no leading zeros, no trailing zeros after the
// point, no point for a whole number, and zero of either sign as 0. The length written, 0 when micro is out of range
// or capacity too small (21 bytes always do).
size_t nivaloFormatMicro(int64_t micro, char *output, size_t capacity);

// --- Features (section 18.1, v1.2) -------------------------------------------------------------

// As a set of bits: what a birth offers and a welcome agrees.
enum NivaloFeature : uint8_t
{
    NIVALO_FEATURE_SETTINGS = 1U,
    NIVALO_FEATURE_SLEEP = 2U,
    NIVALO_FEATURE_STORE = 4U,
    NIVALO_FEATURE_TRIAL = 8U
};
static const uint8_t NivaloFeatureCount = 4U;
// The feature's bit for a name this version knows, 0 for any other; its name for one bit.
uint8_t nivaloFeatureBit(const char *name);
const char *nivaloFeatureName(uint8_t bit);

// --- Session epoch (section 8.1) ---------------------------------------------------------------

struct NivaloEpoch
{
    uint32_t boot = 0U;
    uint32_t connection = 0U;
};

inline bool operator==(const NivaloEpoch &left, const NivaloEpoch &right)
{
    return left.boot == right.boot && left.connection == right.connection;
}
inline bool operator!=(const NivaloEpoch &left, const NivaloEpoch &right) { return !(left == right); }

// --- Topics ------------------------------------------------------------------------------------

enum NivaloOperationClass
{
    NIVALO_OPERATION_COMMAND = 0,
    NIVALO_OPERATION_OTA = 1
};

class NivaloTopics
{
public:
    // deviceId must be a canonical UUID.
    bool configure(const char *deviceId);
    const char *deviceId() const { return _deviceId; }
    const char *telemetry() const { return _telemetry; }
    const char *events() const { return _events; }
    const char *state() const { return _state; }
    const char *definitions() const { return _definitions; }
    const char *availability() const { return _availability; }
    const char *commandsFilter() const { return _commandsFilter; }
    const char *otaFilter() const { return _otaFilter; }
    // v1.2: the poll goes up on x/up, the welcome comes down on x/down (a filter of its own exact topic).
    const char *xUp() const { return _xUp; }
    const char *xDown() const { return _xDown; }
    // v1.2: stored readings go up on x/stored (section 19).
    const char *xStored() const { return _xStored; }
    // commands/{id}/ack or ota/{id}/ack.
    bool ack(NivaloOperationClass operationClass, const char *operationId, char *output, size_t capacity) const;
    // Exactly nivalo/v1.1/devices/{deviceId}/commands/{uuid} or .../ota/{uuid}.
    bool parseDownlink(const char *topic, NivaloOperationClass *operationClass, char operationId[37]) const;

private:
    char _deviceId[37] = {0};
    char _prefix[64] = {0};
    char _telemetry[80] = {0};
    char _events[80] = {0};
    char _state[80] = {0};
    char _definitions[80] = {0};
    char _availability[80] = {0};
    char _commandsFilter[80] = {0};
    char _otaFilter[80] = {0};
    char _xUp[80] = {0};
    char _xDown[80] = {0};
    char _xStored[80] = {0};
};

#endif

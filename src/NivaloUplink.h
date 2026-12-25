#ifndef NIVALO_UPLINK_H
#define NIVALO_UPLINK_H

// Builders for every message the device publishes (specs/cloud-mqtt-v1.1.md sections 3-8, 10.5
// and 12). Each complete envelope is re-scanned with the strict scanner and checked against the
// 3072-byte limit before it is handed to MQTT, so an application value can never produce a
// message the gateway would reject as a whole.

#include <stddef.h>
#include <stdint.h>

#include "NivaloJournal.h"
#include "NivaloWire.h"

struct NivaloFirmwareInfo
{
    // Text of 1-64 bytes each. targets is always ["esp32"] in this profile.
    const char *version = NULL;
    const char *hardware = NULL;
    // The inactive OTA slot's size in bytes (firmware.otaSlotBytes, nivalo-protocol#12), or 0, which
    // leaves the field out: then the birth is byte for byte what it was before the field existed.
    uint32_t otaSlotBytes = 0U;
    // nivalo-protocol#14, each left out when NULL (or 0): the chip target the image runs on
    // (nivaloIsChipTarget()), the flash layout measured at boot (only with a chip target), and the
    // running image's firmware product ID with its security version (both or neither).
    const char *chipTarget = NULL;
    const char *layoutId = NULL;
    const char *firmwareProductId = NULL;
    uint32_t securityVersion = 0U;
    // nivalo-protocol#7: firmware.acceptsSessionStamp, sent last and only when true. The image takes the
    // envelope's session on its downlinks (NivaloDownlink), so the platform stamps them.
    bool acceptsSessionStamp = false;
};

bool nivaloValidFirmwareInfo(const NivaloFirmwareInfo &firmware);

// The birth's x (section 3, v1.2). Every member but features is left out when unknown: a NULL text,
// hasCmd false, trial 0, crash NULL.
struct NivaloBirthExtension
{
    uint8_t features = 0U;
    bool hasCmd = false;
    uint32_t cmd = 0U;
    // Tokens and texts the builder checks: reset (power-on, software, ...), the SDK's version and
    // commit, the running program's ELF SHA-256, the flash family (quad or octal).
    const char *reset = NULL;
    const char *sdk = NULL;
    const char *commit = NULL;
    const char *image = NULL;
    const char *flash = NULL;
    uint32_t trial = 0U;
    const NivaloCrashRecord *crash = NULL;
};

// What a birth may report as firmware.otaSlotBytes for an OTA partition of partitionBytes: the size
// itself when the protocol's bounds take it (whole 4 KiB sectors, 64 KiB to 16 MiB), otherwise 0,
// so an odd partition table leaves the field out rather than make the birth invalid.
uint32_t nivaloReportableOtaSlot(uint32_t partitionBytes);

// What only some envelopes carry (v1.2): the birth's x, and the session of a message on x/up.
struct NivaloEnvelopeExtras
{
    const NivaloBirthExtension *x = NULL;
    const NivaloEpoch *session = NULL;
};

// Envelope around payload (an object). correlationId, firmware and extras may be NULL. Returns the
// envelope length, or 0 if it is invalid, over maxBytes (the route's limit) or does not fit output.
size_t nivaloBuildEnvelope(const char *deviceId, const char *messageId, int64_t sentAtMs, const char *correlationId,
                           const NivaloFirmwareInfo *firmware, const char *payload, size_t payloadLength,
                           char *output, size_t capacity, const NivaloEnvelopeExtras *extras = NULL,
                           size_t maxBytes = NivaloV11::MaxUplinkBytes);
// Whether the envelope nivaloBuildEnvelope() makes around payload (without correlationId or
// firmware) is within the message limits: the whole message's bytes, depth and values. Exact: the
// envelope's own bytes and values are fixed, so this is the check the build makes, before it.
bool nivaloUplinkFits(const char *payload, size_t payloadLength);

// --- Availability (section 8.1) ----------------------------------------------------------------

struct NivaloHealth
{
    uint32_t uptimeS = 0U;
    uint32_t heapFreeB = 0U;
    uint32_t heapTotalB = 0U;
    bool hasRssi = false;
    int32_t wifiRssiDbm = 0;
    uint32_t droppedBatches = 0U;
};

size_t nivaloBirthPayload(const NivaloEpoch &epoch, char *output, size_t capacity);
size_t nivaloHeartbeatPayload(const NivaloEpoch &epoch, uint32_t seq, const NivaloHealth &health, char *output,
                              size_t capacity);
// A graceful end (shutdown) before a sleep carries backBy, when the device will be back (UTC ms, 8.5); the Will never
// does. 0: none.
size_t nivaloEndPayload(const NivaloEpoch &epoch, bool shutdown, char *output, size_t capacity, int64_t backByMs = 0);
// The largest end, with its NUL: both epoch numbers at 4294967295 and a backBy (132 bytes).
static const size_t NivaloEndPayloadCapacity = 136U;

// --- Poll (section 18, v1.2) --------------------------------------------------------------------

// The value of a poll's settings (section 20.3), written by whoever holds them (NivaloSettings.h).
class NivaloPollSettings
{
public:
    virtual ~NivaloPollSettings() {}
    // One object: cat, rev, values and, after a refusal, refused. False when it wasn't written.
    virtual bool writePollSettings(NivaloJsonWriter &writer) const = 0;
};

// A poll as the device sends it on x/up: q numbers the connection's polls from 1; settings, when the device offers
// them and has a catalog revision, are its present settings; spool: where the stored readings are (19.2 step 8), once
// a stream exists; backBy, the sleep it asks for (8.5).
struct NivaloPoll
{
    uint32_t q = 0U;
    const NivaloPollSettings *settings = NULL;
    bool hasSpool = false;
    char spoolStream[37] = {0};
    uint32_t spoolErased = 0U;
    uint64_t spoolTotal = 0U;
    // The sleep it asks for: when the device will be back (UTC ms, 8.5), 0 for none. 5 s to 7 days after the
    // poll's sentAt (back-by), which NivaloSleep keeps.
    int64_t backByMs = 0;
};

// The largest poll this SDK builds, with its NUL: q 4294967295, settings at their largest (cat and rev 2147483647,
// values of 1,024 bytes, a refusal naming 16 settings of 24 bytes), a spool with the largest erased and total, and a
// backBy (36 bytes of it).
static const size_t NivaloPollPayloadCapacity = 1880U;
size_t nivaloPollPayload(const NivaloPoll &poll, char *output, size_t capacity);

// --- ACK (section 10.5) ------------------------------------------------------------------------

// message (<= 95 bytes of text) and progress (0-100, running only; -1 for none) are optional.
// Buffers for one ACK carrying the largest message (95 bytes, each escaped to two) and its
// envelope.
static const size_t NivaloAckPayloadCapacity = 320U;
static const size_t NivaloAckEnvelopeCapacity = 640U;

size_t nivaloAckPayload(uint32_t seq, const NivaloResult &result, const char *message, int progress, char *output,
                        size_t capacity);

// --- Telemetry batch (section 5) ---------------------------------------------------------------

class NivaloTelemetryBatch
{
public:
    // Payload budget that leaves room for the envelope within the 3072-byte limit.
    static const size_t PayloadCapacity = 2880U;

    NivaloTelemetryBatch();
    void reset();
    bool empty() const { return _samples == 0U; }
    unsigned samples() const { return _samples; }
    unsigned readings() const { return _readings; }

    // Opens a sample observed at atMs. False when the batch has eight samples or atMs is not
    // after the previous sample: publish the batch first.
    bool beginSample(int64_t atMs);
    // Adds one metric to the open sample. False (and the batch unchanged) for an invalid name,
    // unit or value, a duplicate or case-twin name in the sample, or a full batch; *full (when
    // given) tells the last case apart, the only one a fresh batch can cure.
    bool addValue(const char *name, double value, const char *unit, bool *full = NULL);
    bool addRaw(const char *name, const char *raw, const char *unit, bool *full = NULL);
    // {"samples":[...]}; NULL when empty.
    const char *payload(size_t *length);
    // At most what payload() gives: the length once closed.
    size_t closedLength() const { return _closed ? _length : _length + 4U; }
    // Drops the open sample if it has no metrics yet (beginSample() then an add that failed), so the
    // batch is as it was before beginSample().
    void dropEmptySample();

private:
    bool addMetric(const char *name, const char *valueText, const char *raw, const char *unit, bool *full);
    char _buffer[PayloadCapacity + 1U];
    size_t _length = 0U;
    unsigned _samples = 0U;
    unsigned _readings = 0U;
    unsigned _sampleMetrics = 0U;
    uint8_t _sampleCounts[NivaloV11::MaxSamples] = {0};
    // Time of the newest sample with metrics, and of the open one.
    int64_t _lastAtMs = 0;
    int64_t _openAtMs = 0;
    char _names[NivaloV11::MaxReadings][65];
    bool _closed = false;
};

// --- Events and state (section 6) --------------------------------------------------------------

// data is strict JSON text (any value, including null) or NULL; raw is text of at most 1024
// bytes or NULL; at most one of them. severity is debug, info, warning, error or critical.
size_t nivaloEventPayload(const char *name, const char *severity, const char *dataJson, const char *raw,
                          char *output, size_t capacity);
// value is strict JSON text (any value, including null).
size_t nivaloStatePayload(const char *name, const char *valueJson, char *output, size_t capacity);

#endif

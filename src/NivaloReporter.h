#ifndef NIVALO_REPORTER_H
#define NIVALO_REPORTER_H

// The starter API's reporting (Nivalo.h, design "Reporting and cost"): variables, readings, events,
// state and logs from the sketch's task. Without Arduino apart from the registry's String, so the
// host tests run it.
//
// What a helper admits is copied and built on the sketch's task with the uplink builders
// (NivaloUplink.h), straight into a fixed outbox of four messages that the service alone publishes,
// in order, on the identity it was admitted for. A helper reports local admission:
// - true: queued (or, for reportChanges(), nothing changed);
// - false at once: an invalid value, no usable session or a full outbox. Nothing is kept for later
//   except a refused snapshot (offline or a full outbox), which service() retries with the latest
//   values at a bounded backoff on the same identity.
//
// The sketch's variables are read on its task only. A snapshot holds the first or changed wire
// value of each valid variable as one sample, in messages of its own (more than one only when its
// readings need it): no reading of one snapshot mixes with another's or with telemetry()'s. A
// value becomes the baseline only once its message is posted, so a refused snapshot never hides a
// change and an older one never clears a newer. telemetry() and telemetryRaw() add one reading to
// a pending batch, as a sample of its own (or of the same millisecond's), posted at the batch
// limits (8 samples, 24 readings, bytes) or FlushAfterMs after its first reading. A new identity
// (device start) drops what an earlier one left: the pending batch, the retry and the baseline, so
// its first snapshot offers every variable again; the service drops its queued messages. Only a
// snapshot refused before the first device start (reportChanges() in setup()) is kept for it.

#include <stddef.h>
#include <stdint.h>

#include "NivaloMailbox.h"
#include "NivaloSdkRegistry.h"
#include "NivaloUplink.h"

enum NivaloUplinkKind : uint8_t
{
    NIVALO_UPLINK_TELEMETRY = 1,
    NIVALO_UPLINK_EVENT = 2,
    NIVALO_UPLINK_STATE = 3
};

struct NivaloUplinkRecord
{
    uint8_t kind;
    // The device start (identity) the sketch saw when it admitted this.
    uint32_t generation;
    uint16_t length;
    // The payload object, built by the uplink builders; the service wraps it in an envelope.
    char payload[NivaloTelemetryBatch::PayloadCapacity + 1U];
};

struct NivaloLogLine
{
    char text[121];
};

// The sketch's view of the service when a helper runs (Nivalo.cpp fills it).
struct NivaloReporterSession
{
    // A confirmed MQTT session with a valid clock (Nivalo.connected()).
    bool usable = false;
    // The current device start; 0 before the first.
    uint32_t generation = 0U;
    // The trusted clock now: what readings are stamped with.
    bool clockValid = false;
    int64_t utcMs = 0;
    uint32_t nowMs = 0U;
};

class NivaloReporter
{
public:
    static const uint32_t FlushAfterMs = 5000U;
    static const uint32_t RetryFirstMs = 1000U;
    static const uint32_t RetryMaxMs = 30000U;
    static const uint32_t OutboxCapacity = 4U;
    typedef NivaloMailbox<NivaloUplinkRecord, OutboxCapacity> Outbox;
    typedef NivaloMailbox<NivaloLogLine, 4U> LogBox;
    // The service's publisher: true once the message is published (or, for telemetry, buffered).
    typedef bool (*Publish)(void *context, NivaloUplinkKind kind, const char *payload, size_t length);

    NivaloReporter() {}
    NivaloReporter(const NivaloReporter &) = delete;
    NivaloReporter &operator=(const NivaloReporter &) = delete;

    // --- The sketch's task ---------------------------------------------------------------------
    bool reportChanges(const NivaloSdkRegistry &variables, const NivaloReporterSession &session);
    bool telemetry(const char *name, double value, const char *unit, const NivaloReporterSession &session);
    bool telemetryRaw(const char *name, const char *raw, const char *unit, const NivaloReporterSession &session);
    // data that is strict JSON becomes the event's data, anything else its literal raw text.
    bool publish(const char *name, const char *data, const char *severity, const NivaloReporterSession &session);
    bool state(const char *name, const char *valueJson, const NivaloReporterSession &session);
    // Event "log" with text as literal raw text, whatever it looks like ("42", "null").
    bool logToConsole(const char *text, const char *severity, const NivaloReporterSession &session);
    // A local console line (at most 120 bytes, cut at a character); a full line queue drops it.
    void log(const char *text);
    // Each Nivalo.loop(): posts a pending batch that is due, and retries a refused snapshot once its
    // backoff has passed.
    void service(const NivaloSdkRegistry &variables, const NivaloReporterSession &session);

    // --- The service's task --------------------------------------------------------------------
    // Publishes queued messages in order while connected, at most OutboxCapacity per call; drops
    // one admitted for another generation (identity) than the current one. A message the publisher
    // refuses stays first, for the next call.
    void deliver(uint32_t generation, bool connected, Publish publish, void *context);
    // The next local console line, if any.
    bool takeLogLine(NivaloLogLine *line) { return line != NULL && _logs.take(*line); }

private:
    enum Snapshot
    {
        SNAPSHOT_POSTED,
        SNAPSHOT_UNCHANGED,
        SNAPSHOT_NO_ROOM,
        // A reading that does not fit a message even alone: never retried.
        SNAPSHOT_TOO_LARGE
    };

    // A new generation drops what the old one left.
    void follow(const NivaloReporterSession &session);
    Snapshot snapshot(const NivaloSdkRegistry &variables, const NivaloReporterSession &session);
    bool postBatch();
    bool addReading(const char *name, const double *value, const char *raw, const char *unit,
                    const NivaloReporterSession &session);
    bool postEvent(const char *name, const char *severity, const char *dataJson, const char *raw,
                   const NivaloReporterSession &session);
    void scheduleRetry(uint32_t nowMs);

    Outbox _outbox;
    LogBox _logs;
    // telemetry()'s pending readings, or the snapshot being built (after those were posted).
    NivaloTelemetryBatch _batch;
    uint32_t _batchSinceMs = 0U;
    // The time of the batch's open sample.
    int64_t _sampleAtMs = 0;
    uint32_t _generation = 0U;
    // The last posted wire value of each variable.
    String _baseline[NIVALO_MAX_REGISTERED_VARIABLES];
    bool _hasBaseline[NIVALO_MAX_REGISTERED_VARIABLES] = {};
    bool _retry = false;
    uint32_t _retryAtMs = 0U;
    uint32_t _retryDelayMs = RetryFirstMs;
};

#endif

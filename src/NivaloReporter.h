#ifndef NIVALO_REPORTER_H
#define NIVALO_REPORTER_H

// The starter API's reporting (Nivalo.h, design "Reporting and cost"): variables, readings, events,
// state and logs from the sketch's task. Without Arduino apart from the registry's String, so the
// host tests run it.
//
// What a helper admits is copied and built on the sketch's task with the uplink builders
// (NivaloUplink.h), straight into a fixed outbox that the service alone publishes, in order, on the
// identity it was admitted for. The outbox keeps each message at its real length in one ring of
// OutboxBytes (NivaloRecordRing.h), up to OutboxRecords of them, about 5 KB where four slots of the
// largest message took 11.5 (nivalo-esp32#190). A message leaves the outbox only once it has been
// published, or when its identity has ended. A helper reports local admission:
// - true: queued (or, for reportChanges(), nothing changed);
// - false at once: an invalid value, a message over the protocol's limits (envelope included), no
//   usable session or a full outbox. Nothing is kept for later except a refused snapshot (offline
//   or a full outbox), which service() retries with the latest values at a bounded backoff on the
//   same identity.
//
// The sketch's variables are read in place on its task only; a snapshot copies no String and
// allocates nothing. It holds the first or changed wire value of each valid variable as one sample,
// in messages of its own (more than one only when its readings need it): no reading of one snapshot
// mixes with another's or with telemetry()'s. What it compares against is a SHA-256 digest of each
// variable's last queued wire value (16 bytes kept per variable), updated only once its message is
// queued, so a refused snapshot never hides a change and an older one never clears a newer.
// telemetry() and telemetryRaw() add one reading to a pending batch, as a sample of its own (or of
// the same millisecond's), posted at the batch limits (8 samples, 24 readings, bytes) or
// FlushAfterMs after its first reading. A refused reading leaves the batch as it was. After each welcome
// (protocol v1.2) the next service() snapshots every variable, changed or not. A new identity
// (device start) drops what an earlier one left: the pending batch, the retry and the baseline, so
// its first snapshot offers every variable again; the service drops its queued messages. Only a
// snapshot refused before the first device start (reportChanges() in setup()) is kept for it.
//
// Sleep (protocol v1.2 section 8.5, Nivalo.sleepFor()): what was reported before the sketch asked to sleep goes
// before the sleep poll. Each call posts the pending batch at once (it would otherwise wait FlushAfterMs for
// company); the first call of a request also marks the outbox as it is then. The poll waits for that mark and for
// the snapshot that follows the connection's first welcome, both delivered (sleepHeld()); what the sketch reports on
// later passes goes out before the end if it is in the outbox by then, and never holds the board.

#include <stddef.h>
#include <stdint.h>

#include <atomic>

#include "NivaloMailbox.h"
#include "NivaloRecordRing.h"
#include "NivaloSdkRegistry.h"
#include "NivaloUplink.h"

enum NivaloUplinkKind : uint8_t
{
    NIVALO_UPLINK_TELEMETRY = 1,
    NIVALO_UPLINK_EVENT = 2,
    NIVALO_UPLINK_STATE = 3
};

// A message in the outbox, as a record of the ring: its kind (one byte), the device start (identity) the sketch saw
// when it admitted it (four bytes), then the payload object the uplink builders wrote, which the service wraps in an
// envelope, with its NUL.
struct NivaloUplinkRecord
{
    static const size_t HeaderBytes = 5U;
    // The longest record: the largest payload the builders write, its header and its NUL.
    static const size_t MaxBytes = HeaderBytes + NivaloTelemetryBatch::PayloadCapacity + 1U;
    uint8_t kind = 0U;
    uint32_t generation = 0U;
    const char *payload = nullptr;
    size_t length = 0U;
    // The record ring holds at record (length bytes): false for one shorter than a header and a NUL.
    static bool read(const uint8_t *record, size_t length, NivaloUplinkRecord *out);
    // Writes the header in front of a payload built at record + HeaderBytes.
    static void writeHeader(uint8_t *record, NivaloUplinkKind kind, uint32_t generation);
};

struct NivaloLogLine
{
    char text[121];
};

// The sketch's local console lines (Nivalo.log()), for the service's console: at most 120 bytes
// each, cut at a character; a full queue drops the line. Apart from the reporter, so a sketch that
// only logs never allocates one.
class NivaloLogLines
{
public:
    static const uint32_t Capacity = 4U;
    // The sketch's task.
    void post(const char *text);
    // The service's task: the next line, if any.
    bool take(NivaloLogLine *line) { return line != NULL && _lines.take(*line); }

private:
    NivaloMailbox<NivaloLogLine, Capacity> _lines;
};

// Where a reading goes that can't go live (protocol v1.2, section 19): true when it is kept (NivaloSpool::offer()).
typedef bool (*NivaloOfflineStore)(void *context, const char *name, const double *value, const char *raw,
                                   const char *unit, bool clockValid, int64_t utcMs);

// The sketch's view of the service when a helper runs (Nivalo.cpp fills it).
struct NivaloReporterSession
{
    // A confirmed MQTT session with a valid clock (Nivalo.connected()).
    bool usable = false;
    // The current device start; 0 before the first.
    uint32_t generation = 0U;
    // The welcomes the device has counted (NivaloDevice::welcomes()). After each one the next service()
    // offers every variable again (protocol v1.2 section 12.6).
    uint32_t welcomes = 0U;
    // The trusted clock now: what readings are stamped with.
    bool clockValid = false;
    int64_t utcMs = 0;
    uint32_t nowMs = 0U;
    // Offline (not usable): a valid reading of telemetry() or a changed variable goes here instead of being refused.
    NivaloOfflineStore offline = nullptr;
    void *offlineContext = nullptr;
    // The sketch asked for a sleep (Nivalo.sleepFor()): a reading goes into the outbox at once, as a message of its
    // own, not after FlushAfterMs, so the last pass before the sleep or the flash sees it. One with no room there is
    // refused (telemetry() is false) and can be offered again.
    bool sleepAsked = false;
};

class NivaloReporter
{
public:
    static const uint32_t FlushAfterMs = 5000U;
    static const uint32_t RetryFirstMs = 1000U;
    static const uint32_t RetryMaxMs = 30000U;
    // The outbox: OutboxBytes shared by up to OutboxRecords messages. The largest message fits into an empty one.
    static const uint32_t OutboxBytes = 5120U;
    static const uint32_t OutboxRecords = 32U;
    // deliver() publishes at most this many messages per call.
    static const uint32_t DeliverPerCall = 4U;
    static const size_t DigestBytes = 16U;
    typedef NivaloRecordRing<OutboxBytes, OutboxRecords> Outbox;
    static_assert(NivaloUplinkRecord::MaxBytes <= Outbox::MaxRecord, "NivaloReporter: the largest message must fit the outbox");
    // The service's publisher: true only once the message has been published. Anything else keeps
    // it first in line.
    typedef bool (*Publish)(void *context, NivaloUplinkKind kind, const char *payload, size_t length);

    NivaloReporter() {}
    NivaloReporter(const NivaloReporter &) = delete;
    NivaloReporter &operator=(const NivaloReporter &) = delete;

    // --- The sketch's task ---------------------------------------------------------------------
    bool reportChanges(const NivaloSdkRegistry &variables, const NivaloReporterSession &session);
    bool telemetry(const char *name, double value, const char *unit, const NivaloReporterSession &session);
    bool telemetryRaw(const char *name, const char *raw, const char *unit, const NivaloReporterSession &session);
    // data that is JSON becomes the event's data (refused when the message is over the protocol's
    // limits), anything else its literal raw text.
    bool publish(const char *name, const char *data, const char *severity, const NivaloReporterSession &session);
    bool state(const char *name, const char *valueJson, const NivaloReporterSession &session);
    // Event "log" with text as literal raw text, whatever it looks like ("42", "null").
    bool logToConsole(const char *text, const char *severity, const NivaloReporterSession &session);
    // Each Nivalo.loop(): posts a pending batch that is due, and retries a refused snapshot once its
    // backoff has passed.
    void service(const NivaloSdkRegistry &variables, const NivaloReporterSession &session);
    // Nivalo.sleepFor() with a value: the pending batch is posted now. first: the call that started this request,
    // whose outbox the sleep poll waits for (a batch the full outbox refused is posted, and marked, by service()).
    void sleepCalled(bool first, const NivaloReporterSession &session);

    // --- The service's task --------------------------------------------------------------------
    // Publishes queued messages in order while connected: at most DeliverPerCall per call, or, with
    // everything (the last pass before a sleep), all that were posted when it began. Drops one
    // admitted for another generation (identity) than the current one. A message the publisher
    // refuses stays first, for the next call, and ends this one.
    void deliver(uint32_t generation, bool connected, Publish publish, void *context, bool everything = false);
    // The service's task: a message waits in the outbox.
    bool waiting() const { return _outbox.front(nullptr) != nullptr; }
    // What holds the sleep poll (section 8.5): the outbox as the request's first call left it isn't delivered yet,
    // or the snapshot after the connection's first welcome (firstWelcome: its count of welcomes, 0 before it)
    // isn't taken or delivered yet.
    bool sleepHeld(uint32_t firstWelcome) const;
    // The service's task, before a sleep that leaves the outbox undelivered (section 19.2 step 1): each reading of
    // generation's telemetry still in it, in order, with its own time, goes to keep (the store); every message
    // leaves the outbox. A message the socket took whole was handed over, and is gone from it already.
    typedef bool (*KeepReading)(void *context, const char *name, const double *value, const char *raw,
                                const char *unit, int64_t atUtcMs);
    struct Undelivered
    {
        // Readings the store took, and those it didn't; events and states, which have no store.
        uint32_t kept = 0U;
        uint32_t lost = 0U;
        uint32_t messages = 0U;
    };
    Undelivered keepUndelivered(uint32_t generation, KeepReading keep, void *context);

private:
    enum Snapshot
    {
        SNAPSHOT_POSTED,
        SNAPSHOT_UNCHANGED,
        // Retried: no room in the outbox (or no usable session), or a digest that failed.
        SNAPSHOT_REFUSED,
        // A reading that does not fit a message even alone: never retried.
        SNAPSHOT_TOO_LARGE
    };

    // A new generation drops what the old one left.
    void follow(const NivaloReporterSession &session);
    Snapshot snapshot(const NivaloSdkRegistry &variables, const NivaloReporterSession &session);
    // Offline: every changed variable to session.offline; each one kept becomes its baseline. True when all were.
    bool storeChanges(const NivaloSdkRegistry &variables, const NivaloReporterSession &session);
    bool postBatch();
    bool addReading(const char *name, const double *value, const char *raw, const char *unit,
                    const NivaloReporterSession &session);
    bool postEvent(const char *name, const char *severity, const char *dataJson, const char *raw,
                   const NivaloReporterSession &session);
    // Commits a payload built in the reserved record, if the whole message is within the limits.
    bool commit(uint8_t *record, NivaloUplinkKind kind, size_t length);
    void scheduleRetry(uint32_t nowMs);
    // A snapshot ended (posted, unchanged or too large): the one a welcome asked for is taken.
    void snapshotTaken();

    Outbox _outbox;
    // telemetry()'s pending readings, or the snapshot being built (after those were posted).
    NivaloTelemetryBatch _batch;
    uint32_t _batchSinceMs = 0U;
    // The time of the batch's open sample.
    int64_t _sampleAtMs = 0;
    uint32_t _generation = 0U;
    uint32_t _welcomes = 0U;
    // The digest of each variable's last queued wire value.
    uint8_t _digest[NIVALO_MAX_REGISTERED_VARIABLES][DigestBytes] = {};
    bool _hasBaseline[NIVALO_MAX_REGISTERED_VARIABLES] = {};
    bool _retry = false;
    uint32_t _retryAtMs = 0U;
    uint32_t _retryDelayMs = RetryFirstMs;
    // Sleep: the outbox as the request's first call left it (posted count), and whether that call's batch still
    // waits for room; the welcome count whose snapshot was taken last, and the outbox after it. Written on the
    // sketch's task, read on the service's.
    bool _snapshotOwed = false;
    std::atomic<bool> _sleepBatchWaiting{false};
    std::atomic<uint32_t> _sleepMark{0U};
    std::atomic<uint32_t> _snapshotWelcomes{0U};
    std::atomic<uint32_t> _snapshotMark{0U};
};

#endif

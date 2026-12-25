#include "NivaloReporter.h"

#include <ArduinoJson.h>
#include <string.h>

#include "NivaloSha256.h"

#include "NivaloJsonStrict.h"
#include "NivaloServiceWake.h"
#include "NivaloWire.h"

namespace
{
// Envelope root (level 1) and payload (level 2) leave six levels for event data and state values.
const unsigned EmbeddedValueDepth = NivaloV11::MaxDepth - 2U;

// A variable's current wire value, read in place: a number as its exact decimal text, a boolean or
// a String as raw text. Not copied or moved once filled: text may point into decimal.
struct WireValue
{
    bool numeric = false;
    double number = 0.0;
    const char *text = NULL;
    size_t length = 0U;
    char decimal[32];
};

// False when the variable has nothing to send now: a number that is not finite, or text over the
// raw limit, with a NUL inside, not UTF-8, or a String without a buffer.
bool readWireValue(const NivaloSdkRegistry &variables, size_t index, WireValue *value)
{
    if (!variables.viewVariable(index, &value->number, &value->text, &value->length))
    {
        return false;
    }
    value->numeric = value->text == NULL;
    if (value->numeric)
    {
        if (!nivaloFormatDecimal(value->number, value->decimal, sizeof(value->decimal)))
        {
            return false;
        }
        value->text = value->decimal;
        value->length = strlen(value->decimal);
        return true;
    }
    return value->length <= NivaloV11::MaxRawBytes && strlen(value->text) == value->length &&
           nivaloIsUtf8(value->text, value->length);
}

bool digestOf(const WireValue &value, uint8_t digest[NivaloReporter::DigestBytes])
{
    unsigned char full[32];
    if (!nivaloSha256(reinterpret_cast<const unsigned char *>(value.text), value.length, full))
    {
        return false;
    }
    memcpy(digest, full, NivaloReporter::DigestBytes);
    return true;
}

// A reading the batch would take: a valid name, unit and value. Checked first, so a reading the
// batch then refuses was refused for room (or a name its sample already has), never for itself.
bool validReading(const char *name, const double *value, const char *raw, const char *unit)
{
    char decimal[32];
    return nivaloIsName(name) && (unit == NULL || nivaloIsText(unit, NivaloV11::MaxUnitBytes)) &&
           (value != NULL ? nivaloFormatDecimal(*value, decimal, sizeof(decimal))
                          : raw != NULL && strlen(raw) <= NivaloV11::MaxRawBytes && nivaloIsUtf8(raw, strlen(raw)));
}
} // namespace

bool NivaloUplinkRecord::read(const uint8_t *record, size_t length, NivaloUplinkRecord *out)
{
    if (record == nullptr || out == nullptr || length < HeaderBytes + 1U) return false;
    out->kind = record[0];
    memcpy(&out->generation, record + 1, sizeof(out->generation));
    out->payload = reinterpret_cast<const char *>(record + HeaderBytes);
    out->length = length - HeaderBytes - 1U;
    return true;
}

void NivaloUplinkRecord::writeHeader(uint8_t *record, NivaloUplinkKind kind, uint32_t generation)
{
    record[0] = static_cast<uint8_t>(kind);
    memcpy(record + 1, &generation, sizeof(generation));
}

void NivaloLogLines::post(const char *text)
{
    if (text == NULL)
    {
        return;
    }
    NivaloLogLine *line = _lines.reserve();
    if (line == NULL)
    {
        return;
    }
    size_t length = 0U;
    while (length < sizeof(line->text) - 1U && text[length] != '\0')
    {
        length++;
    }
    // Cut at a character, never inside a UTF-8 sequence.
    if (text[length] != '\0')
    {
        while (length > 0U && (static_cast<unsigned char>(text[length]) & 0xC0U) == 0x80U)
        {
            length--;
        }
    }
    memcpy(line->text, text, length);
    line->text[length] = '\0';
    _lines.commit();
}

void NivaloReporter::follow(const NivaloReporterSession &session)
{
    if (session.welcomes != _welcomes)
    {
        // A welcome: every variable's present value goes, from the next service() (section 12.6).
        _welcomes = session.welcomes;
        _snapshotOwed = true;
        memset(_hasBaseline, 0, sizeof(_hasBaseline));
        _retry = true;
        _retryAtMs = session.nowMs;
        _retryDelayMs = RetryFirstMs;
    }
    if (session.generation == _generation)
    {
        return;
    }
    // Before the first device start nothing was admitted (no session), and a refused snapshot is
    // only a request to send the values once online: it is kept for the first identity.
    const bool firstIdentity = _generation == 0U;
    _generation = session.generation;
    _batch.reset();
    _batchSinceMs = 0U;
    memset(_hasBaseline, 0, sizeof(_hasBaseline));
    _retry = _retry && firstIdentity;
    _retryAtMs = session.nowMs;
    _retryDelayMs = RetryFirstMs;
}

bool NivaloReporter::commit(uint8_t *record, NivaloUplinkKind kind, size_t length)
{
    // The whole message, envelope included, or nothing: never a message the service cannot send.
    const char *payload = reinterpret_cast<const char *>(record + NivaloUplinkRecord::HeaderBytes);
    if (length == 0U || !nivaloUplinkFits(payload, length))
    {
        return false;
    }
    NivaloUplinkRecord::writeHeader(record, kind, _generation);
    (void)_outbox.commit(NivaloUplinkRecord::HeaderBytes + length + 1U);
    NIVALO_SERVICE_WAKE();
    return true;
}

bool NivaloReporter::postBatch()
{
    // Room first, for the batch as it will be once closed: the batch closes only when it can be posted, so a refused
    // one still takes readings.
    if (!_outbox.fits(NivaloUplinkRecord::HeaderBytes + _batch.closedLength() + 1U))
    {
        return false;
    }
    size_t length = 0U;
    const char *payload = _batch.payload(&length);
    if (payload != NULL)
    {
        // Within the message limits by construction (PayloadCapacity and the batch limits;
        // test_reporter checks the largest batch), and no longer than the room just found.
        uint8_t *record = _outbox.reserve(NivaloUplinkRecord::HeaderBytes + length + 1U);
        if (record == nullptr)
        {
            return false;
        }
        memcpy(record + NivaloUplinkRecord::HeaderBytes, payload, length + 1U);
        NivaloUplinkRecord::writeHeader(record, NIVALO_UPLINK_TELEMETRY, _generation);
        (void)_outbox.commit(NivaloUplinkRecord::HeaderBytes + length + 1U);
        NIVALO_SERVICE_WAKE();
    }
    _batch.reset();
    return true;
}

NivaloReporter::Snapshot NivaloReporter::snapshot(const NivaloSdkRegistry &variables,
                                                  const NivaloReporterSession &session)
{
    const size_t count = variables.variableCount() < NIVALO_MAX_REGISTERED_VARIABLES
                             ? variables.variableCount()
                             : NIVALO_MAX_REGISTERED_VARIABLES;
    WireValue values[NIVALO_MAX_REGISTERED_VARIABLES];
    uint8_t digests[NIVALO_MAX_REGISTERED_VARIABLES][DigestBytes];
    bool due[NIVALO_MAX_REGISTERED_VARIABLES] = {};
    size_t remaining = 0U;
    for (size_t index = 0U; index < count; ++index)
    {
        // Read now, in place, on this task; a variable with no valid value is not offered.
        if (!readWireValue(variables, index, &values[index]))
        {
            continue;
        }
        if (!digestOf(values[index], digests[index]))
        {
            return SNAPSHOT_REFUSED;
        }
        if (_hasBaseline[index] && memcmp(_digest[index], digests[index], DigestBytes) == 0)
        {
            continue;
        }
        due[index] = true;
        remaining++;
    }
    if (remaining == 0U)
    {
        return SNAPSHOT_UNCHANGED;
    }
    // Pending readings go first, as a message of their own.
    if (_batch.readings() > 0U && !postBatch())
    {
        return SNAPSHOT_REFUSED;
    }
    // The snapshot: one sample at one time, in as many messages of its own as its readings need.
    // Each value becomes the baseline once its message is posted; one not posted stays due.
    while (remaining > 0U)
    {
        _batch.reset();
        bool inMessage[NIVALO_MAX_REGISTERED_VARIABLES] = {};
        size_t added = 0U;
        if (_batch.beginSample(session.utcMs))
        {
            for (size_t index = 0U; index < count; ++index)
            {
                if (!due[index])
                {
                    continue;
                }
                const NivaloRegisteredVariable &variable = variables.variableAt(index);
                const char *unit = variable.unit.length() > 0U ? variable.unit.c_str() : NULL;
                // Names, units and values were checked: a reading refused here waits for the next message.
                inMessage[index] = values[index].numeric
                                       ? _batch.addValue(variable.name.c_str(), values[index].number, unit)
                                       : _batch.addRaw(variable.name.c_str(), values[index].text, unit);
                added += inMessage[index] ? 1U : 0U;
            }
        }
        if (added == 0U)
        {
            // What is left does not fit a message even alone (text that escapes past the byte limit).
            _batch.reset();
            return SNAPSHOT_TOO_LARGE;
        }
        if (!postBatch())
        {
            // No room for this message: its values stay due, and nothing of it is left in the batch.
            _batch.reset();
            return SNAPSHOT_REFUSED;
        }
        for (size_t index = 0U; index < count; ++index)
        {
            if (inMessage[index])
            {
                due[index] = false;
                remaining--;
                memcpy(_digest[index], digests[index], DigestBytes);
                _hasBaseline[index] = true;
            }
        }
    }
    return SNAPSHOT_POSTED;
}

void NivaloReporter::snapshotTaken()
{
    if (!_snapshotOwed)
    {
        return;
    }
    _snapshotOwed = false;
    _snapshotMark.store(_outbox.postedCount(), std::memory_order_release);
    _snapshotWelcomes.store(_welcomes, std::memory_order_release);
}

void NivaloReporter::scheduleRetry(uint32_t nowMs)
{
    _retry = true;
    _retryAtMs = nowMs + _retryDelayMs;
    _retryDelayMs = _retryDelayMs >= RetryMaxMs / 2U ? RetryMaxMs : _retryDelayMs * 2U;
}

bool NivaloReporter::storeChanges(const NivaloSdkRegistry &variables, const NivaloReporterSession &session)
{
    const size_t count = variables.variableCount() < NIVALO_MAX_REGISTERED_VARIABLES
                             ? variables.variableCount()
                             : NIVALO_MAX_REGISTERED_VARIABLES;
    bool all = true;
    for (size_t index = 0U; index < count; ++index)
    {
        WireValue value;
        uint8_t digest[DigestBytes];
        if (!readWireValue(variables, index, &value) || !digestOf(value, digest)) continue;
        if (_hasBaseline[index] && memcmp(_digest[index], digest, DigestBytes) == 0) continue;
        const NivaloRegisteredVariable &variable = variables.variableAt(index);
        const char *unit = variable.unit.length() > 0U ? variable.unit.c_str() : NULL;
        // Thinned or not kept: it stays due, and the latest value follows later (online, or offered again).
        const bool kept = value.numeric ? session.offline(session.offlineContext, variable.name.c_str(), &value.number,
                                                          NULL, unit, session.clockValid, session.utcMs)
                                        : session.offline(session.offlineContext, variable.name.c_str(), NULL,
                                                          value.text, unit, session.clockValid, session.utcMs);
        if (kept)
        {
            memcpy(_digest[index], digest, DigestBytes);
            _hasBaseline[index] = true;
        }
        all = all && kept;
    }
    return all;
}

bool NivaloReporter::reportChanges(const NivaloSdkRegistry &variables, const NivaloReporterSession &session)
{
    follow(session);
    if (!session.usable && session.offline != NULL)
    {
        // Offline: changed variables go to flash (section 19); what wasn't kept follows on this identity.
        const bool kept = storeChanges(variables, session);
        if (!kept && !_retry)
        {
            scheduleRetry(session.nowMs);
        }
        return kept;
    }
    const Snapshot result =
        session.usable && session.clockValid ? snapshot(variables, session) : SNAPSHOT_REFUSED;
    if (result == SNAPSHOT_REFUSED)
    {
        // Offline or a full outbox: the latest values follow on this identity (service()).
        if (!_retry)
        {
            scheduleRetry(session.nowMs);
        }
        return false;
    }
    _retry = false;
    _retryDelayMs = RetryFirstMs;
    snapshotTaken();
    return result != SNAPSHOT_TOO_LARGE;
}

bool NivaloReporter::addReading(const char *name, const double *value, const char *raw, const char *unit,
                                const NivaloReporterSession &session)
{
    follow(session);
    if (!session.usable || !session.clockValid || !validReading(name, value, raw, unit))
    {
        // Offline: a valid reading goes to flash instead, when the device keeps readings (section 19.2 step 1).
        if (!session.usable && session.offline != NULL && validReading(name, value, raw, unit))
        {
            return session.offline(session.offlineContext, name, value, raw, unit, session.clockValid, session.utcMs);
        }
        return false;
    }
    if (session.sleepAsked)
    {
        // With a sleep asked for, a reading goes into the outbox at once, as a message of its own after any older
        // batch: taken only once its record is there. With no room nothing of it stays, so the sketch can offer it
        // again and it is reported once.
        if (_batch.readings() > 0U && !postBatch())
        {
            return false;
        }
        const bool added = _batch.beginSample(session.utcMs) &&
                           (value != NULL ? _batch.addValue(name, *value, unit) : _batch.addRaw(name, raw, unit));
        if (!added || !postBatch())
        {
            _batch.reset();
            return false;
        }
        NIVALO_VIRTUAL_READING(name, value, raw, session.utcMs);
        return true;
    }
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        const bool fresh = _batch.readings() == 0U;
        // A reading of the same millisecond joins the open sample: one observation. The open sample
        // is always the one at _sampleAtMs, as a refused reading never leaves one of its own.
        const bool sameInstant = !fresh && session.utcMs == _sampleAtMs;
        if (sameInstant || _batch.beginSample(session.utcMs))
        {
            const bool added = value != NULL ? _batch.addValue(name, *value, unit) : _batch.addRaw(name, raw, unit);
            if (added)
            {
                NIVALO_VIRTUAL_READING(name, value, raw, session.utcMs);
                if (fresh)
                {
                    _batchSinceMs = session.nowMs;
                }
                _sampleAtMs = session.utcMs;
                // At the batch limits it goes now, or from service() once the outbox has room.
                if (_batch.samples() >= NivaloV11::MaxSamples || _batch.readings() >= NivaloV11::MaxReadings)
                {
                    (void)postBatch();
                }
                return true;
            }
            // The sample this call opened, if any, goes again: nothing of a refused reading stays.
            _batch.dropEmptySample();
        }
        // The batch is full (samples, readings or bytes), its last sample is not earlier, or its open
        // sample has this name: it goes first, and the reading opens a fresh one. A reading a fresh
        // batch refuses does not fit a message.
        if (fresh || !postBatch())
        {
            return false;
        }
    }
    return false;
}

bool NivaloReporter::telemetry(const char *name, double value, const char *unit, const NivaloReporterSession &session)
{
    return addReading(name, &value, NULL, unit, session);
}

bool NivaloReporter::telemetryRaw(const char *name, const char *raw, const char *unit,
                                  const NivaloReporterSession &session)
{
    return raw != NULL && addReading(name, NULL, raw, unit, session);
}

bool NivaloReporter::postEvent(const char *name, const char *severity, const char *dataJson, const char *raw,
                               const NivaloReporterSession &session)
{
    follow(session);
    if (!session.usable)
    {
        return false;
    }
    // Room for the event at most as long as its parts can make it: a name, the severity and data as they are, raw
    // text escaped (six bytes for a byte at most), and the JSON around them; never more than the largest payload.
    const char *level = severity == NULL ? "info" : severity;
    size_t bound = 48U + 6U * (name != NULL ? strlen(name) : 0U) + strlen(level) +
                   (dataJson != NULL ? strlen(dataJson) : 0U) + 6U * (raw != NULL ? strlen(raw) : 0U);
    bound = bound < NivaloTelemetryBatch::PayloadCapacity ? bound : NivaloTelemetryBatch::PayloadCapacity;
    uint8_t *record = _outbox.reserve(NivaloUplinkRecord::HeaderBytes + bound + 1U);
    // A record that is not committed leaves the outbox as it was.
    return record != nullptr &&
           commit(record, NIVALO_UPLINK_EVENT,
                  nivaloEventPayload(name, level, dataJson, raw,
                                     reinterpret_cast<char *>(record + NivaloUplinkRecord::HeaderBytes), bound + 1U));
}

bool NivaloReporter::publish(const char *name, const char *data, const char *severity,
                             const NivaloReporterSession &session)
{
    // JSON is the event's data, also when it is over the protocol's budget (too deep, too many
    // values): then the event is refused, never sent as text instead. Only text that is not JSON
    // (a syntax or encoding error, a repeated member) is raw. The scan stops at the budget.
    const NivaloJsonRule rule = data == NULL ? NIVALO_JSON_SYNTAX
                                             : nivaloScanJson(data, strlen(data), EmbeddedValueDepth,
                                                              NivaloV11::MaxValues, NULL);
    const bool structured =
        data != NULL && (rule == NIVALO_JSON_OK || rule == NIVALO_JSON_DEPTH || rule == NIVALO_JSON_VALUE_COUNT);
    return postEvent(name, severity, structured ? data : NULL, structured ? NULL : data, session);
}

bool NivaloReporter::logToConsole(const char *text, const char *severity, const NivaloReporterSession &session)
{
    return text != NULL && postEvent("log", severity, NULL, text, session);
}

bool NivaloReporter::state(const char *name, const char *valueJson, const NivaloReporterSession &session)
{
    follow(session);
    if (!session.usable || valueJson == NULL)
    {
        return false;
    }
    // As for an event: room for the name escaped, the value as it is and the JSON around them.
    size_t bound = 32U + 6U * (name != NULL ? strlen(name) : 0U) + strlen(valueJson);
    bound = bound < NivaloTelemetryBatch::PayloadCapacity ? bound : NivaloTelemetryBatch::PayloadCapacity;
    uint8_t *record = _outbox.reserve(NivaloUplinkRecord::HeaderBytes + bound + 1U);
    return record != nullptr &&
           commit(record, NIVALO_UPLINK_STATE,
                  nivaloStatePayload(name, valueJson, reinterpret_cast<char *>(record + NivaloUplinkRecord::HeaderBytes),
                                     bound + 1U));
}

void NivaloReporter::service(const NivaloSdkRegistry &variables, const NivaloReporterSession &session)
{
    follow(session);
    if (_sleepBatchWaiting.load(std::memory_order_relaxed) && (_batch.readings() == 0U || postBatch()))
    {
        // The request's batch is out: the sleep poll waits for the outbox as it is now.
        _sleepMark.store(_outbox.postedCount(), std::memory_order_release);
        _sleepBatchWaiting.store(false, std::memory_order_release);
    }
    const bool atLimit = _batch.samples() >= NivaloV11::MaxSamples || _batch.readings() >= NivaloV11::MaxReadings;
    if (_batch.readings() > 0U &&
        (atLimit || static_cast<uint32_t>(session.nowMs - _batchSinceMs) >= FlushAfterMs))
    {
        (void)postBatch();
    }
    if (_retry && !session.usable && session.offline != NULL && static_cast<int32_t>(session.nowMs - _retryAtMs) >= 0)
    {
        // Offline: what changed is offered to flash again, at the retry's pace.
        if (storeChanges(variables, session))
        {
            _retry = false;
            _retryDelayMs = RetryFirstMs;
        }
        else
        {
            scheduleRetry(session.nowMs);
        }
    }
    else if (_retry && session.usable && session.clockValid && static_cast<int32_t>(session.nowMs - _retryAtMs) >= 0)
    {
        if (snapshot(variables, session) == SNAPSHOT_REFUSED)
        {
            scheduleRetry(session.nowMs);
        }
        else
        {
            _retry = false;
            _retryDelayMs = RetryFirstMs;
            snapshotTaken();
        }
    }
}

void NivaloReporter::sleepCalled(bool first, const NivaloReporterSession &session)
{
    follow(session);
    const bool posted = _batch.readings() == 0U || postBatch();
    if (!first)
    {
        return;
    }
    if (posted)
    {
        _sleepMark.store(_outbox.postedCount(), std::memory_order_release);
    }
    _sleepBatchWaiting.store(!posted, std::memory_order_release);
}

NivaloReporter::Undelivered NivaloReporter::keepUndelivered(uint32_t generation, KeepReading keep, void *context)
{
    Undelivered result;
    DynamicJsonDocument document(6144);
    // What was posted when this began, and no more: a sketch that posts on the other core as fast as the store frees
    // the slots can't keep the board awake.
    const uint32_t end = _outbox.postedCount();
    size_t stored = 0U;
    for (const uint8_t *bytes = _outbox.front(&stored); bytes != nullptr && _outbox.takenCount() != end;
         bytes = _outbox.front(&stored))
    {
        NivaloUplinkRecord message;
        const NivaloUplinkRecord *record = NivaloUplinkRecord::read(bytes, stored, &message) ? &message : nullptr;
        if (record != nullptr && record->generation == generation)
        {
            if (record->kind != NIVALO_UPLINK_TELEMETRY)
            {
                result.messages++;
            }
            else if (deserializeJson(document, record->payload, record->length) != DeserializationError::Ok)
            {
                // No memory for it: each of its readings is counted (one per metric's "name" key the builder wrote).
                const char *at = record->payload;
                while ((at = strstr(at, "\"name\":")) != NULL)
                {
                    result.lost++;
                    at += 7;
                }
            }
            else
            {
                // The batch as the builder wrote it: samples in time order, each with its time and its readings.
                for (JsonObjectConst sample : document["samples"].as<JsonArrayConst>())
                {
                    int64_t atMs = 0;
                    const bool dated = nivaloParseUtc(sample["at"].as<const char *>(), &atMs);
                    for (JsonObjectConst metric : sample["metrics"].as<JsonArrayConst>())
                    {
                        const double value = metric["value"].as<double>();
                        const bool numeric = metric.containsKey("value");
                        const bool kept = dated && keep != NULL &&
                                          keep(context, metric["name"].as<const char *>(), numeric ? &value : NULL,
                                               numeric ? NULL : metric["raw"].as<const char *>(),
                                               metric["unit"].as<const char *>(), atMs);
                        if (kept)
                        {
                            result.kept++;
                        }
                        else
                        {
                            result.lost++;
                        }
                    }
                }
            }
        }
        _outbox.pop();
    }
    return result;
}

bool NivaloReporter::sleepHeld(uint32_t firstWelcome) const
{
    const uint32_t taken = _outbox.takenCount();
    if (_sleepBatchWaiting.load(std::memory_order_acquire) ||
        static_cast<int32_t>(taken - _sleepMark.load(std::memory_order_acquire)) < 0)
    {
        return true;
    }
    // Before the connection's first welcome there is no sleep poll to hold.
    if (firstWelcome == 0U)
    {
        return false;
    }
    if (static_cast<int32_t>(_snapshotWelcomes.load(std::memory_order_acquire) - firstWelcome) < 0)
    {
        return true;
    }
    return static_cast<int32_t>(taken - _snapshotMark.load(std::memory_order_acquire)) < 0;
}

void NivaloReporter::deliver(uint32_t generation, bool connected, Publish publish, void *context, bool everything)
{
    // Everything is what was posted when this began: a sketch that posts as fast as this publishes can't hold it.
    const uint32_t end = _outbox.postedCount();
    for (uint32_t sent = 0U; everything ? _outbox.takenCount() != end : sent < DeliverPerCall; ++sent)
    {
        size_t stored = 0U;
        const uint8_t *bytes = _outbox.front(&stored);
        if (bytes == nullptr)
        {
            return;
        }
        NivaloUplinkRecord record;
        if (!NivaloUplinkRecord::read(bytes, stored, &record) || record.generation != generation)
        {
            // Admitted for another identity: never published.
            _outbox.pop();
            continue;
        }
        // Only a confirmed publish frees the record; anything else keeps it first, for the next call.
        if (!connected || publish == NULL ||
            !publish(context, static_cast<NivaloUplinkKind>(record.kind), record.payload, record.length))
        {
            return;
        }
        _outbox.pop();
    }
}

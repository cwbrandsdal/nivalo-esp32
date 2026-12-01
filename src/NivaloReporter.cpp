#include "NivaloReporter.h"

#include <string.h>

#include "NivaloJsonStrict.h"
#include "NivaloWire.h"

namespace
{
// Envelope root (level 1) and payload (level 2) leave six levels for event data and state values.
const unsigned EmbeddedValueDepth = NivaloV11::MaxDepth - 2U;

// A variable's current wire value: a number as its exact decimal text, a boolean or text as raw
// text. False when it has none to report now (not a finite number, not valid text, or a copy that
// could not be made).
bool wireValue(const NivaloSdkRegistry &variables, size_t index, bool *numeric, double *number, String *text)
{
    String raw;
    if (!variables.readVariable(index, number, &raw))
    {
        return false;
    }
    *numeric = variables.variableDataType(index)[0] == 'n';
    if (*numeric)
    {
        char decimal[32];
        if (!nivaloFormatDecimal(*number, decimal, sizeof(decimal)))
        {
            return false;
        }
        *text = decimal;
        return text->length() == strlen(decimal);
    }
    // Text with a NUL inside would be sent cut short: not offered.
    if (raw.length() > NivaloV11::MaxRawBytes || strlen(raw.c_str()) != raw.length() ||
        !nivaloIsUtf8(raw.c_str(), raw.length()))
    {
        return false;
    }
    *text = raw;
    return text->length() == raw.length();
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

void NivaloReporter::follow(const NivaloReporterSession &session)
{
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
    for (size_t index = 0U; index < NIVALO_MAX_REGISTERED_VARIABLES; ++index)
    {
        _baseline[index] = "";
        _hasBaseline[index] = false;
    }
    _retry = _retry && firstIdentity;
    _retryAtMs = session.nowMs;
    _retryDelayMs = RetryFirstMs;
}

bool NivaloReporter::postBatch()
{
    // Room first: the batch closes only when it can be posted, so a refused one still takes readings.
    if (!_outbox.room(1U))
    {
        return false;
    }
    size_t length = 0U;
    const char *payload = _batch.payload(&length);
    if (payload != NULL)
    {
        NivaloUplinkRecord *record = _outbox.reserve();
        record->kind = NIVALO_UPLINK_TELEMETRY;
        record->generation = _generation;
        record->length = static_cast<uint16_t>(length);
        memcpy(record->payload, payload, length + 1U);
        _outbox.commit();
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
    String wire[NIVALO_MAX_REGISTERED_VARIABLES];
    bool numeric[NIVALO_MAX_REGISTERED_VARIABLES] = {};
    double number[NIVALO_MAX_REGISTERED_VARIABLES] = {};
    bool due[NIVALO_MAX_REGISTERED_VARIABLES] = {};
    size_t remaining = 0U;
    for (size_t index = 0U; index < count; ++index)
    {
        // Read now, on this task; a variable with no valid value is not offered.
        if (!wireValue(variables, index, &numeric[index], &number[index], &wire[index]) ||
            (_hasBaseline[index] && _baseline[index] == wire[index]))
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
    if (_batch.readings() > 0U && (!_outbox.room(2U) || !postBatch()))
    {
        return SNAPSHOT_NO_ROOM;
    }
    // The snapshot: one sample at one time, in as many messages of its own as its readings need.
    // Each value becomes the baseline once its message is posted; one not posted stays due.
    while (remaining > 0U)
    {
        if (!_outbox.room(1U))
        {
            return SNAPSHOT_NO_ROOM;
        }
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
                inMessage[index] = numeric[index] ? _batch.addValue(variable.name.c_str(), number[index], unit)
                                                  : _batch.addRaw(variable.name.c_str(), wire[index].c_str(), unit);
                added += inMessage[index] ? 1U : 0U;
            }
        }
        if (added == 0U)
        {
            // What is left does not fit a message even alone (text that escapes past the byte limit).
            _batch.reset();
            return SNAPSHOT_TOO_LARGE;
        }
        (void)postBatch();
        for (size_t index = 0U; index < count; ++index)
        {
            if (inMessage[index])
            {
                due[index] = false;
                remaining--;
                // A copy that could not be made leaves no baseline: offered again (a repeat, never a loss).
                _baseline[index] = wire[index];
                _hasBaseline[index] = _baseline[index].length() == wire[index].length();
            }
        }
    }
    return SNAPSHOT_POSTED;
}
void NivaloReporter::scheduleRetry(uint32_t nowMs)
{
    _retry = true;
    _retryAtMs = nowMs + _retryDelayMs;
    _retryDelayMs = _retryDelayMs >= RetryMaxMs / 2U ? RetryMaxMs : _retryDelayMs * 2U;
}

bool NivaloReporter::reportChanges(const NivaloSdkRegistry &variables, const NivaloReporterSession &session)
{
    follow(session);
    const Snapshot result =
        session.usable && session.clockValid ? snapshot(variables, session) : SNAPSHOT_NO_ROOM;
    if (result == SNAPSHOT_NO_ROOM)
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
    return result != SNAPSHOT_TOO_LARGE;
}

bool NivaloReporter::addReading(const char *name, const double *value, const char *raw, const char *unit,
                                const NivaloReporterSession &session)
{
    follow(session);
    if (!session.usable || !session.clockValid || !validReading(name, value, raw, unit))
    {
        return false;
    }
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        const bool fresh = _batch.readings() == 0U;
        // A reading of the same millisecond joins the open sample: one observation.
        const bool sameInstant = !fresh && session.utcMs == _sampleAtMs;
        if (sameInstant || _batch.beginSample(session.utcMs))
        {
            const bool added = value != NULL ? _batch.addValue(name, *value, unit) : _batch.addRaw(name, raw, unit);
            if (added)
            {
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
    NivaloUplinkRecord *record = _outbox.reserve();
    if (record == NULL)
    {
        return false;
    }
    const size_t length = nivaloEventPayload(name, severity == NULL ? "info" : severity, dataJson, raw, record->payload,
                                             sizeof(record->payload));
    if (length == 0U)
    {
        // The slot stays free.
        return false;
    }
    record->kind = NIVALO_UPLINK_EVENT;
    record->generation = _generation;
    record->length = static_cast<uint16_t>(length);
    _outbox.commit();
    return true;
}

bool NivaloReporter::publish(const char *name, const char *data, const char *severity,
                             const NivaloReporterSession &session)
{
    const bool structured = data != NULL && nivaloScanJson(data, strlen(data), EmbeddedValueDepth, NivaloV11::MaxValues,
                                                           NULL) == NIVALO_JSON_OK;
    return postEvent(name, severity, structured ? data : NULL, structured ? NULL : data, session);
}

bool NivaloReporter::logToConsole(const char *text, const char *severity, const NivaloReporterSession &session)
{
    return text != NULL && postEvent("log", severity, NULL, text, session);
}

bool NivaloReporter::state(const char *name, const char *valueJson, const NivaloReporterSession &session)
{
    follow(session);
    if (!session.usable)
    {
        return false;
    }
    NivaloUplinkRecord *record = _outbox.reserve();
    if (record == NULL)
    {
        return false;
    }
    const size_t length = nivaloStatePayload(name, valueJson, record->payload, sizeof(record->payload));
    if (length == 0U)
    {
        return false;
    }
    record->kind = NIVALO_UPLINK_STATE;
    record->generation = _generation;
    record->length = static_cast<uint16_t>(length);
    _outbox.commit();
    return true;
}

void NivaloReporter::log(const char *text)
{
    if (text == NULL)
    {
        return;
    }
    NivaloLogLine *line = _logs.reserve();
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
    _logs.commit();
}

void NivaloReporter::service(const NivaloSdkRegistry &variables, const NivaloReporterSession &session)
{
    follow(session);
    const bool atLimit = _batch.samples() >= NivaloV11::MaxSamples || _batch.readings() >= NivaloV11::MaxReadings;
    if (_batch.readings() > 0U &&
        (atLimit || static_cast<uint32_t>(session.nowMs - _batchSinceMs) >= FlushAfterMs))
    {
        (void)postBatch();
    }
    if (_retry && session.usable && session.clockValid && static_cast<int32_t>(session.nowMs - _retryAtMs) >= 0)
    {
        if (snapshot(variables, session) == SNAPSHOT_NO_ROOM)
        {
            scheduleRetry(session.nowMs);
        }
        else
        {
            _retry = false;
            _retryDelayMs = RetryFirstMs;
        }
    }
}

void NivaloReporter::deliver(uint32_t generation, bool connected, Publish publish, void *context)
{
    for (uint32_t sent = 0U; sent < OutboxCapacity; ++sent)
    {
        const NivaloUplinkRecord *record = _outbox.front();
        if (record == NULL)
        {
            return;
        }
        if (record->generation != generation)
        {
            // Admitted for another identity: never published.
            _outbox.pop();
            continue;
        }
        if (!connected || publish == NULL ||
            !publish(context, static_cast<NivaloUplinkKind>(record->kind), record->payload, record->length))
        {
            return;
        }
        _outbox.pop();
    }
}

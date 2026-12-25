#include "NivaloDevice.h"

#include <WiFi.h>
#include <math.h>
#include <new>
#include <stdlib.h>

#include "NivaloJsonStrict.h"
#include "NivaloMemory.h"

namespace
{
// A decimal number as written by an application ("21.5", "-3", "1e3"); anything else is raw.
bool parseNumber(const char *text, double *value)
{
    if (text == NULL || !(text[0] == '-' || (text[0] >= '0' && text[0] <= '9')))
    {
        return false;
    }
    NivaloJsonScan scan;
    if (nivaloScanJson(text, strlen(text), 1U, 1U, &scan) != NIVALO_JSON_OK)
    {
        return false;
    }
    char *end = NULL;
    *value = strtod(text, &end);
    return end != NULL && *end == '\0' && isfinite(*value);
}
} // namespace

bool NivaloDevice::publishEnvelope(const char *topic, const char *payload, size_t length, const char *correlationId,
                                   const NivaloFirmwareInfo *firmware, bool retained)
{
    // Without a valid clock there is no honest sentAt, so nothing is sent (section 3). One reading
    // checks the clock and stamps the envelope.
    const NivaloClockReading now = nivaloReadSystemClock();
    if (!_connection.connected() || !now.valid || topic == NULL)
    {
        return false;
    }
    char messageId[37];
    nextMessageId(messageId);
    const size_t envelope = nivaloBuildEnvelope(_deviceId.c_str(), messageId, now.utcMs, correlationId, firmware,
                                                payload, length, _envelope, sizeof(_envelope));
    // Each write can block up to the socket timeout; the loop's watchdog is fed before each one.
    feedWatchdog();
    return envelope > 0U && _connection.publish(topic, _envelope, retained);
}

bool NivaloDevice::publishFixedEnvelope(const char *topic, const char *messageId, int64_t sentAtMs, const char *payload,
                                        size_t length, const NivaloFirmwareInfo *firmware,
                                        const NivaloEnvelopeExtras &extras, size_t maxBytes, bool retained)
{
    // The same inputs build the same bytes: a repeat is the message it repeats (section 3).
    if (!_connection.connected() || topic == NULL)
    {
        return false;
    }
    const size_t envelope = nivaloBuildEnvelope(_deviceId.c_str(), messageId, sentAtMs, NULL, firmware, payload, length,
                                                _envelope, sizeof(_envelope), &extras, maxBytes);
    feedWatchdog();
    return envelope > 0U && _connection.publish(topic, _envelope, retained);
}

// --- ACKs ----------------------------------------------------------------------------------------

bool NivaloDevice::publishAck(const NivaloAck &ack, const char *message, char *bytes, size_t capacity,
                              uint16_t *length)
{
    char topic[128];
    // One reading checks the clock and stamps the envelope; a deferred result (clock_unsynced) waits
    // in the queue until it is valid.
    const NivaloClockReading now = nivaloReadSystemClock();
    if (!_connection.connected() || !now.valid || !_topics.ack(ack.operationClass, ack.id, topic, sizeof(topic)))
    {
        return false;
    }
    if (*length == 0U)
    {
        // First attempt: build the envelope once; a retry resends exactly these bytes.
        // Room for the handler's message (setFunctionMessage), at most 95 bytes before escaping.
        char payload[NivaloAckPayloadCapacity];
        char messageId[37];
        const size_t payloadLength = nivaloAckPayload(ack.seq, ack.result, message, -1, payload, sizeof(payload));
        nextMessageId(messageId);
        const size_t envelope =
            payloadLength == 0U ? 0U
                                : nivaloBuildEnvelope(_deviceId.c_str(), messageId, now.utcMs, ack.id, NULL, payload,
                                                      payloadLength, bytes, capacity);
        if (envelope == 0U)
        {
            return false;
        }
        *length = (uint16_t)envelope;
    }
    feedWatchdog();
    return _connection.publish(topic, bytes, false);
}

void NivaloDevice::queueAck(const NivaloAck &ack, const char *message, const char *bytes, uint16_t length)
{
    // Nothing queued is ever pushed out (NivaloAckQueue). While an operation is active, its result
    // is owed: the executor clears busy() before it ACKs that result, so the last free slot is kept
    // for it and anything else that does not fit is dropped (a repeat is answered again).
    (void)_acks.keep(ack, message, bytes, length, _executor.busy());
}

void NivaloDevice::drainAcks()
{
    // publishAck() decides on the clock.
    while (_acks.count() > 0U && _connection.connected())
    {
        NivaloAckQueue::Entry &head = _acks.front();
        if (!publishAck(head.ack, head.message[0] != '\0' ? head.message : NULL, head.bytes, sizeof(head.bytes),
                        &head.length))
        {
            return;
        }
        _acks.popFront();
    }
}

// --- Telemetry -----------------------------------------------------------------------------------

void NivaloDevice::bufferTelemetry(const char *envelope, size_t length)
{
    if (_telemetryBufferCapacity == 0U)
    {
        _droppedBatches++;
        return;
    }
    if (_telemetryBufferCount == _telemetryBufferCapacity)
    {
        _telemetryBuffer[_telemetryBufferHead] = "";
        _telemetryBufferHead = (_telemetryBufferHead + 1U) % 8U;
        _telemetryBufferCount--;
        _droppedBatches++;
    }
    const uint8_t tail = (_telemetryBufferHead + _telemetryBufferCount) % 8U;
    _telemetryBuffer[tail] = envelope;
    if (_telemetryBuffer[tail].length() != length)
    {
        // The copy failed (heap): the batch is lost, and counted.
        _telemetryBuffer[tail] = "";
        _droppedBatches++;
        return;
    }
    _telemetryBufferCount++;
}

void NivaloDevice::flushTelemetryBuffer()
{
    // A retried message keeps its bytes, including messageId and sentAt (section 3).
    while (_connection.connected() && _telemetryBufferCount > 0U)
    {
        String &entry = _telemetryBuffer[_telemetryBufferHead];
        if (!_connection.publish(_topics.telemetry(), entry.c_str(), false))
        {
            return;
        }
        entry = "";
        _telemetryBufferHead = (_telemetryBufferHead + 1U) % 8U;
        _telemetryBufferCount--;
    }
}

void NivaloDevice::forgetTelemetry()
{
    if (_batch != NULL)
    {
        _batch->reset();
    }
    _newSample = true;
    for (String &entry : _telemetryBuffer)
    {
        entry = "";
    }
    _telemetryBufferHead = 0U;
    _telemetryBufferCount = 0U;
}

bool NivaloDevice::makeBatch()
{
    if (_batch == NULL)
    {
        _batch = new (std::nothrow) NivaloTelemetryBatch();
        if (_batch == NULL)
        {
            if (!_batchRefusedLogged)
            {
                const NivaloMemory memory = nivaloMemory();
                _log.line(NIVALO_LOG_ERROR,
                          "Telemetry: not enough free memory for a batch (%u bytes; %lu free, largest block %lu)",
                          (unsigned)sizeof(NivaloTelemetryBatch), (unsigned long)memory.freeBytes,
                          (unsigned long)memory.largestBlockBytes);
                _batchRefusedLogged = true;
            }
            return false;
        }
    }
    return true;
}

bool NivaloDevice::publishBatch()
{
    if (_batch == NULL)
    {
        _newSample = true;
        return false;
    }
    size_t length = 0U;
    const char *payload = _batch->payload(&length);
    bool published = false;
    if (payload != NULL)
    {
        // One reading checks the clock and stamps the envelope.
        const NivaloClockReading now = nivaloReadSystemClock();
        if (!now.valid)
        {
            _droppedBatches++;
        }
        else
        {
            char messageId[37];
            nextMessageId(messageId);
            const size_t envelope = nivaloBuildEnvelope(_deviceId.c_str(), messageId, now.utcMs, NULL, NULL, payload,
                                                        length, _envelope, sizeof(_envelope));
            if (envelope == 0U)
            {
                _droppedBatches++;
            }
            else if (_connection.connected() && _connection.publish(_topics.telemetry(), _envelope, false))
            {
                published = true;
            }
            else
            {
                bufferTelemetry(_envelope, envelope);
            }
        }
    }
    _batch->reset();
    _newSample = true;
    return published;
}

bool NivaloDevice::openSample()
{
    // One reading checks the clock and stamps the sample.
    const NivaloClockReading reading = nivaloReadSystemClock();
    if (!reading.valid || !makeBatch())
    {
        return false;
    }
    if (!_newSample && !_batch->empty())
    {
        return true;
    }
    const int64_t now = reading.utcMs;
    if (!_batch->beginSample(now))
    {
        // Eight samples already, or a second sample in the same millisecond: start a new batch.
        publishBatch();
        if (!_batch->beginSample(now))
        {
            return false;
        }
    }
    _newSample = false;
    return true;
}

bool NivaloDevice::addTelemetry(const char *name, double value, const char *unit)
{
    if (!openSample())
    {
        return false;
    }
    bool full = false;
    if (_batch->addValue(name, value, unit, &full))
    {
        return true;
    }
    if (!full)
    {
        // Invalid input: refused, the pending sample is unchanged.
        return false;
    }
    // The batch is full (readings or bytes): publish it and continue in a fresh one.
    publishBatch();
    return openSample() && _batch->addValue(name, value, unit);
}

bool NivaloDevice::addTelemetryRaw(const char *name, const char *raw, const char *unit)
{
    if (!openSample())
    {
        return false;
    }
    bool full = false;
    if (_batch->addRaw(name, raw, unit, &full))
    {
        return true;
    }
    if (!full)
    {
        return false;
    }
    publishBatch();
    return openSample() && _batch->addRaw(name, raw, unit);
}

void NivaloDevice::nextTelemetrySample()
{
    _newSample = true;
}

size_t NivaloDevice::flushTelemetry()
{
    return _batch == NULL || _batch->empty() ? 0U : (publishBatch() ? 1U : 0U);
}

size_t NivaloDevice::publishTelemetry(const char *name, const char *value, const char *unit)
{
    flushTelemetry();
    double number = 0.0;
    const bool added = value != NULL && parseNumber(value, &number) ? addTelemetry(name, number, unit)
                                                                    : addTelemetryRaw(name, value == NULL ? "" : value, unit);
    if (!added)
    {
        if (_batch != NULL)
        {
            _batch->reset();
        }
        _newSample = true;
        return 0U;
    }
    return publishBatch() ? 1U : 0U;
}

size_t NivaloDevice::publishVariables()
{
    flushTelemetry();
    for (size_t i = 0U; i < _sdkRegistry.variableCount(); i++)
    {
        const NivaloRegisteredVariable &variable = _sdkRegistry.variableAt(i);
        double number = 0.0;
        String raw;
        if (!_sdkRegistry.readVariable(i, &number, &raw))
        {
            continue;
        }
        const char *unit = variable.unit.length() > 0U ? variable.unit.c_str() : NULL;
        const bool numeric = _sdkRegistry.variableDataType(i)[0] == 'n';
        if (!(numeric ? addTelemetry(variable.name.c_str(), number, unit)
                      : addTelemetryRaw(variable.name.c_str(), raw.c_str(), unit)))
        {
            _log.line(NIVALO_LOG_WARNING, "device: variable not reportable: %s", variable.name.c_str());
        }
    }
    return flushTelemetry();
}

size_t NivaloDevice::publishRuntimeTelemetry()
{
    flushTelemetry();
    const NivaloMemory memory = nivaloMemory();
    const uint32_t heapTotal = memory.totalBytes;
    const uint32_t heapFree = memory.freeBytes;
    addTelemetry("uptime_s", (double)(monotonicUs() / 1000000LL), "s");
    if (WiFi.status() == WL_CONNECTED)
    {
        addTelemetry("wifi_rssi", WiFi.RSSI(), "dBm");
    }
    addTelemetry("heap_used", heapTotal - heapFree, "B");
    addTelemetry("heap_free", heapFree, "B");
    addTelemetry("heap_total", heapTotal, "B");
    return flushTelemetry();
}

bool NivaloDevice::publishUplink(NivaloUplinkKind kind, const char *payload, size_t length)
{
    // True only once MQTT took the whole message: the caller keeps it until then. The reporter
    // admitted it within the message limits (nivaloUplinkFits()), so the envelope always builds.
    const char *topic = kind == NIVALO_UPLINK_EVENT   ? _topics.events()
                        : kind == NIVALO_UPLINK_STATE ? _topics.state()
                                                      : _topics.telemetry();
    return payload != NULL && length > 0U && publishEnvelope(topic, payload, length, NULL, NULL, false);
}

// --- Events and state ----------------------------------------------------------------------------

size_t NivaloDevice::publish(const char *eventName, const char *eventData)
{
    return publishEvent(eventName, eventData);
}

size_t NivaloDevice::publishEvent(const char *name, const char *data, const char *severity)
{
    char *payload = _payload;
    const bool structured = data != NULL && nivaloScanJson(data, strlen(data), NivaloV11::MaxDepth - 2U,
                                                           NivaloV11::MaxValues, NULL) == NIVALO_JSON_OK;
    const size_t length = nivaloEventPayload(name, severity == NULL ? "info" : severity, structured ? data : NULL,
                                             structured ? NULL : data, payload, sizeof(_payload));
    return length > 0U && publishEnvelope(_topics.events(), payload, length, NULL, NULL, false) ? 1U : 0U;
}

size_t NivaloDevice::publishState(const char *name, const char *valueJson)
{
    const size_t length = nivaloStatePayload(name, valueJson, _payload, sizeof(_payload));
    return length > 0U && publishEnvelope(_topics.state(), _payload, length, NULL, NULL, false) ? 1U : 0U;
}

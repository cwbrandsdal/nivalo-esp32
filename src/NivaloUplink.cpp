#include "NivaloUplink.h"

#include <stdio.h>
#include <string.h>

#include "NivaloJsonStrict.h"

namespace
{
// Envelope root (level 1) and payload (level 2) leave six levels for event data and state values.
const unsigned EmbeddedValueDepth = NivaloV11::MaxDepth - 2U;

bool strictJson(const char *json, unsigned maxDepth)
{
    return json != NULL && nivaloScanJson(json, strlen(json), maxDepth, NivaloV11::MaxValues, NULL) == NIVALO_JSON_OK;
}

size_t finish(NivaloJsonWriter &writer)
{
    return writer.failed() ? 0U : writer.length();
}

bool validSeverity(const char *severity)
{
    static const char *const Severities[] = {"debug", "info", "warning", "error", "critical"};
    for (size_t i = 0U; severity != NULL && i < sizeof(Severities) / sizeof(Severities[0]); i++)
    {
        if (strcmp(severity, Severities[i]) == 0)
        {
            return true;
        }
    }
    return false;
}

bool reservedEventName(const char *name)
{
    static const char Prefix[] = "state.";
    for (size_t i = 0U; i < sizeof(Prefix) - 1U; i++)
    {
        char c = name[i];
        if (c >= 'A' && c <= 'Z')
        {
            c = (char)(c - 'A' + 'a');
        }
        if (c != Prefix[i])
        {
            return false;
        }
    }
    return true;
}

void writeEpoch(NivaloJsonWriter &writer, const char *kind, const char *status, const NivaloEpoch &epoch)
{
    writer.beginObject();
    writer.key("kind");
    writer.string(kind);
    writer.key("status");
    writer.string(status);
    writer.key("boot");
    writer.uint(epoch.boot);
    writer.key("connection");
    writer.uint(epoch.connection);
}

bool validEpoch(const NivaloEpoch &epoch) { return epoch.boot > 0U && epoch.connection > 0U; }

// The SDK's version: 1-24 bytes of letters, digits and ._+-
bool validSdkVersion(const char *value)
{
    const size_t length = value == NULL ? 0U : strlen(value);
    if (length == 0U || length > 24U) return false;
    for (size_t i = 0U; i < length; i++)
    {
        const char c = value[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' ||
              c == '+' || c == '-'))
            return false;
    }
    return true;
}

bool validCrash(const NivaloCrashRecord &crash)
{
    return nivaloIsUuid(crash.id) && crash.boot > 0U && crash.cause <= NIVALO_CRASH_WATCHDOG &&
           (crash.image[0] == '\0' || nivaloIsLowerHex(crash.image, 64U)) &&
           (crash.task[0] == '\0' || nivaloIsCrashTask(crash.task)) && crash.pcCount <= NivaloCrashMaxPc;
}

bool validExtension(const NivaloBirthExtension &x)
{
    return (x.reset == NULL || nivaloIsToken(x.reset)) && (x.sdk == NULL || validSdkVersion(x.sdk)) &&
           (x.commit == NULL || nivaloIsLowerHex(x.commit, 40U)) && (x.image == NULL || nivaloIsLowerHex(x.image, 64U)) &&
           (x.flash == NULL || nivaloIsToken(x.flash)) && (x.crash == NULL || validCrash(*x.crash));
}

void writeExtension(NivaloJsonWriter &writer, const NivaloBirthExtension &x)
{
    writer.beginObject();
    writer.key("features");
    writer.beginArray();
    for (uint8_t i = 0U; i < NivaloFeatureCount; i++)
    {
        if ((x.features & (1U << i)) != 0U) writer.string(nivaloFeatureName((uint8_t)(1U << i)));
    }
    writer.endArray();
    if (x.hasCmd)
    {
        writer.key("cmd");
        writer.uint(x.cmd);
    }
    const char *const texts[][2] = {{"reset", x.reset}, {"sdk", x.sdk}, {"commit", x.commit}, {"image", x.image},
                                    {"flash", x.flash}};
    for (const auto &text : texts)
    {
        if (text[1] == NULL) continue;
        writer.key(text[0]);
        writer.string(text[1]);
    }
    if (x.trial != 0U)
    {
        writer.key("trial");
        writer.uint(x.trial);
    }
    if (x.crash != NULL)
    {
        const NivaloCrashRecord &crash = *x.crash;
        writer.key("crash");
        writer.beginObject();
        writer.key("id");
        writer.string(crash.id);
        writer.key("boot");
        writer.uint(crash.boot);
        if (crash.image[0] != '\0')
        {
            writer.key("image");
            writer.string(crash.image);
        }
        writer.key("cause");
        writer.string(nivaloCrashCauseName(crash.cause));
        if (crash.task[0] != '\0')
        {
            writer.key("task");
            writer.string(crash.task);
        }
        if (crash.pcCount > 0U)
        {
            writer.key("pc");
            writer.beginArray();
            for (uint8_t i = 0U; i < crash.pcCount; i++)
            {
                char address[9];
                snprintf(address, sizeof(address), "%08lx", (unsigned long)crash.pc[i]);
                writer.string(address);
            }
            writer.endArray();
        }
        if (crash.missed != 0U)
        {
            writer.key("missed");
            writer.uint(crash.missed);
        }
        writer.endObject();
    }
    writer.endObject();
}
} // namespace


bool nivaloValidFirmwareInfo(const NivaloFirmwareInfo &firmware)
{
    return nivaloIsText(firmware.version, 64U) && nivaloIsText(firmware.hardware, 64U) &&
           (firmware.otaSlotBytes == 0U || nivaloReportableOtaSlot(firmware.otaSlotBytes) == firmware.otaSlotBytes) &&
           (firmware.chipTarget == NULL || nivaloIsChipTarget(firmware.chipTarget)) &&
           (firmware.layoutId == NULL || (firmware.chipTarget != NULL && nivaloIsLayoutId(firmware.layoutId))) &&
           (firmware.firmwareProductId == NULL) == (firmware.securityVersion == 0U) &&
           (firmware.firmwareProductId == NULL ||
            (nivaloIsUuid(firmware.firmwareProductId) && firmware.securityVersion <= 2147483647UL));
}

uint32_t nivaloReportableOtaSlot(uint32_t partitionBytes)
{
    return partitionBytes >= NivaloV11::MinOtaSlotBytes && partitionBytes <= NivaloV11::MaxOtaSlotBytes &&
                   partitionBytes % NivaloV11::OtaSlotSectorBytes == 0U
               ? partitionBytes
               : 0U;
}

size_t nivaloBuildEnvelope(const char *deviceId, const char *messageId, int64_t sentAtMs, const char *correlationId,
                           const NivaloFirmwareInfo *firmware, const char *payload, size_t payloadLength,
                           char *output, size_t capacity, const NivaloEnvelopeExtras *extras, size_t maxBytes)
{
    char sentAt[NivaloV11::UtcCapacity];
    const NivaloBirthExtension *x = extras != NULL ? extras->x : NULL;
    const NivaloEpoch *session = extras != NULL ? extras->session : NULL;
    // x only beside the birth's firmware (x-placement); a session only without either (session-placement).
    if (!nivaloIsUuid(deviceId) || !nivaloIsUuid(messageId) || !nivaloFormatUtc(sentAtMs, sentAt, sizeof(sentAt)) ||
        (correlationId != NULL && !nivaloIsUuid(correlationId)) ||
        (firmware != NULL && !nivaloValidFirmwareInfo(*firmware)) || payload == NULL || payloadLength == 0U ||
        payload[0] != '{' || (x != NULL && (firmware == NULL || !validExtension(*x))) ||
        (session != NULL && (firmware != NULL || correlationId != NULL || !validEpoch(*session))))
    {
        return 0U;
    }
    NivaloJsonWriter writer(output, capacity);
    writer.beginObject();
    writer.key("schema");
    writer.string(NivaloV11::SchemaMarker);
    writer.key("messageId");
    writer.string(messageId);
    writer.key("deviceId");
    writer.string(deviceId);
    writer.key("sentAt");
    writer.string(sentAt);
    if (correlationId != NULL)
    {
        writer.key("correlationId");
        writer.string(correlationId);
    }
    if (firmware != NULL)
    {
        writer.key("firmware");
        writer.beginObject();
        writer.key("version");
        writer.string(firmware->version);
        writer.key("hardware");
        writer.string(firmware->hardware);
        writer.key("targets");
        writer.beginArray();
        // The STM32 bridge does not advertise MCU execution or OTA in v1.1.
        writer.string("esp32");
        writer.endArray();
        // Last, and only when known, so a birth without them is unchanged.
        if (firmware->otaSlotBytes != 0U)
        {
            writer.key("otaSlotBytes");
            writer.uint(firmware->otaSlotBytes);
        }
        if (firmware->chipTarget != NULL)
        {
            writer.key("chipTarget");
            writer.string(firmware->chipTarget);
        }
        if (firmware->layoutId != NULL)
        {
            writer.key("layoutId");
            writer.string(firmware->layoutId);
        }
        if (firmware->firmwareProductId != NULL)
        {
            writer.key("firmwareProductId");
            writer.string(firmware->firmwareProductId);
            writer.key("securityVersion");
            writer.uint(firmware->securityVersion);
        }
        if (firmware->acceptsSessionStamp)
        {
            writer.key("acceptsSessionStamp");
            writer.boolean(true);
        }
        writer.endObject();
    }
    if (x != NULL)
    {
        writer.key("x");
        writeExtension(writer, *x);
    }
    if (session != NULL)
    {
        writer.key("session");
        writer.beginObject();
        writer.key("boot");
        writer.uint(session->boot);
        writer.key("connection");
        writer.uint(session->connection);
        writer.endObject();
    }
    writer.key("payload");
    writer.raw(payload, payloadLength);
    writer.endObject();
    const size_t length = finish(writer);
    if (length == 0U || length > maxBytes || length > NivaloV11::MaxUplinkBytes)
    {
        return 0U;
    }
    NivaloJsonScan scan;
    if (nivaloScanJson(output, length, NivaloV11::MaxDepth, NivaloV11::MaxValues, &scan) != NIVALO_JSON_OK ||
        !scan.rootIsObject || !scan.hasPayload)
    {
        return 0U;
    }
    return length;
}

bool nivaloUplinkFits(const char *payload, size_t payloadLength)
{
    // The envelope around an empty payload, with identifiers and a time of their fixed lengths.
    static const char DeviceId[] = "00000000-0000-4000-8000-000000000001";
    static const char MessageId[] = "00000000-0000-4000-8000-000000000002";
    char empty[256];
    const size_t emptyLength = nivaloBuildEnvelope(DeviceId, MessageId, 1767225600000LL, NULL, NULL, "{}", 2U, empty,
                                                   sizeof(empty));
    NivaloJsonScan envelope;
    if (emptyLength == 0U ||
        nivaloScanJson(empty, emptyLength, NivaloV11::MaxDepth, NivaloV11::MaxValues, &envelope) != NIVALO_JSON_OK)
    {
        return false;
    }
    // The payload sits one level down; its bytes and values add to the envelope's own ("{}" is one).
    const size_t envelopeBytes = emptyLength - 2U;
    const unsigned envelopeValues = envelope.values - 1U;
    NivaloJsonScan scan;
    return payload != NULL && payloadLength > 0U && payloadLength <= NivaloV11::MaxUplinkBytes - envelopeBytes &&
           nivaloScanJson(payload, payloadLength, NivaloV11::MaxDepth - 1U, NivaloV11::MaxValues - envelopeValues,
                          &scan) == NIVALO_JSON_OK &&
           scan.rootIsObject;
}

size_t nivaloBirthPayload(const NivaloEpoch &epoch, char *output, size_t capacity)
{
    if (!validEpoch(epoch))
    {
        return 0U;
    }
    NivaloJsonWriter writer(output, capacity);
    writeEpoch(writer, "birth", "online", epoch);
    writer.key("seq");
    writer.uint(0U);
    writer.endObject();
    return finish(writer);
}

size_t nivaloPollPayload(const NivaloPoll &poll, char *output, size_t capacity)
{
    if (poll.q == 0U)
    {
        return 0U;
    }
    NivaloJsonWriter writer(output, capacity);
    writer.beginObject();
    writer.key("kind");
    writer.string("poll");
    writer.key("q");
    writer.uint(poll.q);
    if (poll.settings != NULL)
    {
        writer.key("settings");
        if (!poll.settings->writePollSettings(writer))
        {
            return 0U;
        }
    }
    if (poll.hasSpool)
    {
        if (!nivaloIsUuid(poll.spoolStream)) return 0U;
        writer.key("spool");
        writer.beginObject();
        writer.key("stream");
        writer.string(poll.spoolStream);
        writer.key("erased");
        writer.uint(poll.spoolErased);
        writer.key("total");
        writer.uint(poll.spoolTotal);
        writer.endObject();
    }
    if (poll.backByMs != 0)
    {
        char backBy[NivaloV11::UtcCapacity];
        if (!nivaloFormatUtc(poll.backByMs, backBy, sizeof(backBy)))
        {
            return 0U;
        }
        writer.key("backBy");
        writer.string(backBy);
    }
    writer.endObject();
    return finish(writer);
}

size_t nivaloHeartbeatPayload(const NivaloEpoch &epoch, uint32_t seq, const NivaloHealth &health, char *output,
                              size_t capacity)
{
    if (!validEpoch(epoch) || seq == 0U || seq == 0xFFFFFFFFUL || health.heapFreeB > health.heapTotalB ||
        (health.hasRssi && (health.wifiRssiDbm < -127 || health.wifiRssiDbm > 0)))
    {
        return 0U;
    }
    NivaloJsonWriter writer(output, capacity);
    writeEpoch(writer, "heartbeat", "online", epoch);
    writer.key("seq");
    writer.uint(seq);
    writer.key("uptimeS");
    writer.uint(health.uptimeS);
    writer.key("heapFreeB");
    writer.uint(health.heapFreeB);
    writer.key("heapTotalB");
    writer.uint(health.heapTotalB);
    if (health.hasRssi)
    {
        writer.key("wifiRssiDbm");
        writer.integer(health.wifiRssiDbm);
    }
    writer.key("droppedBatches");
    writer.uint(health.droppedBatches);
    writer.endObject();
    return finish(writer);
}

size_t nivaloEndPayload(const NivaloEpoch &epoch, bool shutdown, char *output, size_t capacity, int64_t backByMs)
{
    char backBy[NivaloV11::UtcCapacity];
    // backBy only on a graceful end (8.1).
    if (!validEpoch(epoch) || (backByMs != 0 && (!shutdown || !nivaloFormatUtc(backByMs, backBy, sizeof(backBy)))))
    {
        return 0U;
    }
    NivaloJsonWriter writer(output, capacity);
    writeEpoch(writer, "end", "offline", epoch);
    writer.key("reason");
    writer.string(shutdown ? "shutdown" : "will");
    if (backByMs != 0)
    {
        writer.key("backBy");
        writer.string(backBy);
    }
    writer.endObject();
    return finish(writer);
}

size_t nivaloAckPayload(uint32_t seq, const NivaloResult &result, const char *message, int progress, char *output,
                        size_t capacity)
{
    const char *status = nivaloAckStatusName(result.status);
    const bool needsCode = result.status == NIVALO_ACK_FAILED || result.status == NIVALO_ACK_INDETERMINATE;
    const char *code = nivaloAckCodeName(result.code);
    const bool failureCode = (result.code >= NIVALO_CODE_EXPIRED && result.code <= NIVALO_CODE_HANDLER_FAILED) ||
                             result.code == NIVALO_CODE_WENT_BACK;
    // v1.2: reason exactly with went_back, confirmed only on succeeded (section 10.5).
    const bool wentBack = result.code == NIVALO_CODE_WENT_BACK;
    const bool uncertaintyCode = result.code == NIVALO_CODE_EXECUTION_UNKNOWN || result.code == NIVALO_CODE_REPLAY_SUPPRESSED;
    if (seq == 0U || status == NULL || needsCode != (code != NULL) ||
        (result.status == NIVALO_ACK_FAILED && !failureCode) ||
        (result.status == NIVALO_ACK_INDETERMINATE && !uncertaintyCode) ||
        wentBack != (nivaloReasonName(result.reason) != NULL) ||
        (result.confirmed && result.status != NIVALO_ACK_SUCCEEDED) ||
        (message != NULL && !nivaloIsText(message, NivaloV11::MaxAckMessageBytes)) ||
        (progress >= 0 && (result.status != NIVALO_ACK_RUNNING || progress > 100)))
    {
        return 0U;
    }
    NivaloJsonWriter writer(output, capacity);
    writer.beginObject();
    writer.key("commandSeq");
    writer.uint(seq);
    writer.key("status");
    writer.string(status);
    if (code != NULL)
    {
        writer.key("code");
        writer.string(code);
    }
    if (wentBack)
    {
        writer.key("reason");
        writer.string(nivaloReasonName(result.reason));
    }
    if (result.confirmed)
    {
        writer.key("confirmed");
        writer.boolean(true);
    }
    if (message != NULL)
    {
        writer.key("message");
        writer.string(message);
    }
    if (progress >= 0)
    {
        writer.key("progress");
        writer.uint((uint32_t)progress);
    }
    writer.endObject();
    return finish(writer);
}

size_t nivaloEventPayload(const char *name, const char *severity, const char *dataJson, const char *raw,
                          char *output, size_t capacity)
{
    if (!nivaloIsName(name) || reservedEventName(name) || !validSeverity(severity) ||
        (dataJson != NULL && raw != NULL) || (dataJson != NULL && !strictJson(dataJson, EmbeddedValueDepth)) ||
        (raw != NULL && (strlen(raw) > NivaloV11::MaxEventRawBytes || !nivaloIsUtf8(raw, strlen(raw)))))
    {
        return 0U;
    }
    NivaloJsonWriter writer(output, capacity);
    writer.beginObject();
    writer.key("name");
    writer.string(name);
    writer.key("severity");
    writer.string(severity);
    if (dataJson != NULL)
    {
        writer.key("data");
        writer.raw(dataJson, strlen(dataJson));
    }
    if (raw != NULL)
    {
        writer.key("raw");
        writer.string(raw);
    }
    writer.endObject();
    return finish(writer);
}

size_t nivaloStatePayload(const char *name, const char *valueJson, char *output, size_t capacity)
{
    if (!nivaloIsName(name) || !strictJson(valueJson, EmbeddedValueDepth))
    {
        return 0U;
    }
    NivaloJsonWriter writer(output, capacity);
    writer.beginObject();
    writer.key("name");
    writer.string(name);
    writer.key("value");
    writer.raw(valueJson, strlen(valueJson));
    writer.endObject();
    return finish(writer);
}

// --- Telemetry batch ---------------------------------------------------------------------------

NivaloTelemetryBatch::NivaloTelemetryBatch()
{
    reset();
}

void NivaloTelemetryBatch::reset()
{
    static const char Prefix[] = "{\"samples\":[";
    memcpy(_buffer, Prefix, sizeof(Prefix));
    _length = sizeof(Prefix) - 1U;
    _samples = 0U;
    _readings = 0U;
    _sampleMetrics = 0U;
    memset(_sampleCounts, 0, sizeof(_sampleCounts));
    _lastAtMs = 0;
    _openAtMs = 0;
    _closed = false;
}

bool NivaloTelemetryBatch::beginSample(int64_t atMs)
{
    char at[NivaloV11::UtcCapacity];
    if (_closed || !nivaloFormatUtc(atMs, at, sizeof(at)))
    {
        return false;
    }
    // An open sample without metrics simply moves to the new time.
    dropEmptySample();
    if (_samples >= NivaloV11::MaxSamples || (_samples > 0U && atMs <= _lastAtMs))
    {
        return false;
    }
    char text[64];
    NivaloJsonWriter writer(text, sizeof(text));
    writer.beginObject();
    writer.key("at");
    writer.string(at);
    writer.key("metrics");
    const size_t closing = _samples > 0U ? 2U : 0U; // "]}" of the previous sample
    const size_t addition = closing + (_samples > 0U ? 1U : 0U) + writer.length() + 1U;
    // Room for the addition plus the closers of this sample and of the batch.
    if (writer.failed() || _length + addition + 4U > PayloadCapacity)
    {
        return false;
    }
    if (_samples > 0U)
    {
        memcpy(_buffer + _length, "]},", 3U);
        _length += 3U;
    }
    memcpy(_buffer + _length, writer.c_str(), writer.length());
    _length += writer.length();
    _buffer[_length++] = '[';
    _buffer[_length] = '\0';
    _samples++;
    _sampleMetrics = 0U;
    _openAtMs = atMs;
    return true;
}

void NivaloTelemetryBatch::dropEmptySample()
{
    if (_samples == 0U || _sampleMetrics > 0U)
    {
        return;
    }
    // The open sample is the last object in the buffer and has no metrics yet. Cut it, together
    // with the "]}," that closed the previous sample, which becomes the open one again.
    const char *open = strrchr(_buffer, '{');
    _length = (size_t)(open - _buffer);
    _samples--;
    if (_samples > 0U)
    {
        _length -= 3U;
        _sampleMetrics = _sampleCounts[_samples - 1U];
    }
    // The open sample is the newest with metrics again (or none is open): its time with it, so a
    // later metric neither takes nor leaves behind the dropped sample's time.
    _openAtMs = _lastAtMs;
    _buffer[_length] = '\0';
}

bool NivaloTelemetryBatch::addValue(const char *name, double value, const char *unit, bool *full)
{
    if (full != NULL)
    {
        *full = false;
    }
    char text[32];
    if (!nivaloFormatDecimal(value, text, sizeof(text)))
    {
        return false;
    }
    return addMetric(name, text, NULL, unit, full);
}

bool NivaloTelemetryBatch::addRaw(const char *name, const char *raw, const char *unit, bool *full)
{
    if (full != NULL)
    {
        *full = false;
    }
    if (raw == NULL || strlen(raw) > NivaloV11::MaxRawBytes || !nivaloIsUtf8(raw, strlen(raw)))
    {
        return false;
    }
    return addMetric(name, NULL, raw, unit, full);
}

bool NivaloTelemetryBatch::addMetric(const char *name, const char *valueText, const char *raw, const char *unit,
                                     bool *full)
{
    if (_closed || _samples == 0U || !nivaloIsName(name) ||
        (unit != NULL && !nivaloIsText(unit, NivaloV11::MaxUnitBytes)))
    {
        return false;
    }
    for (unsigned i = 0U; i < _sampleMetrics; i++)
    {
        if (nivaloAsciiCaseEqual(_names[_readings - _sampleMetrics + i], name))
        {
            return false;
        }
    }
    // Written in place after the current content, leaving room for the closing "]}]}".
    const size_t start = _length;
    const size_t offset = start + (_sampleMetrics > 0U ? 1U : 0U);
    if (_readings >= NivaloV11::MaxReadings || offset + 4U >= PayloadCapacity)
    {
        if (full != NULL)
        {
            *full = true;
        }
        return false;
    }
    NivaloJsonWriter writer(_buffer + offset, PayloadCapacity - 4U - offset + 1U);
    writer.beginObject();
    writer.key("name");
    writer.string(name);
    if (valueText != NULL)
    {
        writer.key("value");
        writer.raw(valueText, strlen(valueText));
    }
    else
    {
        writer.key("raw");
        writer.string(raw);
    }
    if (unit != NULL)
    {
        writer.key("unit");
        writer.string(unit);
    }
    writer.endObject();
    if (writer.failed())
    {
        // Name, unit and value are valid, so only the remaining bytes ran out.
        _buffer[start] = '\0';
        if (full != NULL)
        {
            *full = true;
        }
        return false;
    }
    if (_sampleMetrics > 0U)
    {
        _buffer[start] = ',';
    }
    _length = offset + writer.length();
    _buffer[_length] = '\0';
    memcpy(_names[_readings], name, strlen(name) + 1U);
    _readings++;
    _sampleMetrics++;
    _sampleCounts[_samples - 1U] = (uint8_t)_sampleMetrics;
    _lastAtMs = _openAtMs;
    return true;
}

const char *NivaloTelemetryBatch::payload(size_t *length)
{
    if (!_closed)
    {
        dropEmptySample();
        if (_samples == 0U)
        {
            return NULL;
        }
        memcpy(_buffer + _length, "]}]}", 4U);
        _length += 4U;
        _buffer[_length] = '\0';
        _closed = true;
    }
    if (length != NULL)
    {
        *length = _length;
    }
    return _buffer;
}

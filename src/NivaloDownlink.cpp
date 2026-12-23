#include "NivaloDownlink.h"

#include <math.h>
#include <string.h>

#include "NivaloSha256.h"

#include "NivaloJsonStrict.h"
#include "NivaloOtaPolicy.h"

namespace
{
bool onlyMembers(JsonObjectConst object, const char *const *allowed, size_t count)
{
    for (JsonPairConst member : object)
    {
        bool found = false;
        for (size_t i = 0U; i < count && !found; i++)
        {
            found = strcmp(member.key().c_str(), allowed[i]) == 0;
        }
        if (!found)
        {
            return false;
        }
    }
    return true;
}

bool has(JsonObjectConst object, const char *name)
{
    return object.containsKey(name);
}

const char *text(JsonVariantConst value)
{
    return value.is<const char *>() ? value.as<const char *>() : NULL;
}

bool integerIn(JsonVariantConst value, int64_t minimum, int64_t maximum)
{
    if (value.is<int64_t>())
    {
        const int64_t number = value.as<int64_t>();
        return number >= minimum && number <= maximum;
    }
    return false;
}

bool nonNull(JsonVariantConst value)
{
    if (value.isNull())
    {
        return false;
    }
    if (value.is<JsonObjectConst>())
    {
        for (JsonPairConst member : value.as<JsonObjectConst>())
        {
            if (!nonNull(member.value()))
            {
                return false;
            }
        }
    }
    else if (value.is<JsonArrayConst>())
    {
        for (JsonVariantConst item : value.as<JsonArrayConst>())
        {
            if (!nonNull(item))
            {
                return false;
            }
        }
    }
    return true;
}

bool matches(const char *value, size_t minimum, size_t maximum, bool (*allowed)(char))
{
    if (value == NULL)
    {
        return false;
    }
    const size_t length = strlen(value);
    if (length < minimum || length > maximum)
    {
        return false;
    }
    for (size_t i = 0U; i < length; i++)
    {
        if (!allowed(value[i]))
        {
            return false;
        }
    }
    return true;
}

bool keyIdChar(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
}

bool base64Char(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
}

// ^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$
bool base64Pattern(const char *value)
{
    if (!matches(value, 12U, 96U, base64Char))
    {
        return false;
    }
    const size_t length = strlen(value);
    if (length % 4U != 0U)
    {
        return false;
    }
    for (size_t i = 0U; i < length; i++)
    {
        if (value[i] == '=')
        {
            const bool lastTwo = i >= length - 2U;
            if (!lastTwo || (i == length - 2U && value[length - 1U] != '='))
            {
                return false;
            }
        }
    }
    return true;
}

bool urlPathChar(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || strchr("._~!$&'()*+,;=:/?%-", c) != NULL;
}

// ^https://[a-z0-9](?:[a-z0-9.-]{0,251}[a-z0-9])?(?::port)?/[A-Za-z0-9._~!$&'()*+,;=:/?%-]*$, <= 512 bytes
bool otaUrl(const char *value)
{
    if (value == NULL || strlen(value) > 512U)
    {
        return false;
    }
    NivaloOrigin origin;
    if (!nivaloParseHttpsOrigin(value, true, &origin))
    {
        return false;
    }
    const char *path = strchr(value + 8, '/');
    for (const char *cursor = path; cursor != NULL && *cursor != '\0'; cursor++)
    {
        if (!urlPathChar(*cursor))
        {
            return false;
        }
    }
    return path != NULL;
}

bool copyText(char *destination, size_t capacity, const char *source)
{
    if (source == NULL || strlen(source) >= capacity)
    {
        return false;
    }
    memcpy(destination, source, strlen(source) + 1U);
    return true;
}

// An array of at most maximum distinct tokens (common#/$defs/token), as features and send are.
bool tokenSet(JsonVariantConst value, size_t maximum)
{
    if (!value.is<JsonArrayConst>()) return false;
    JsonArrayConst items = value.as<JsonArrayConst>();
    if (items.size() > maximum) return false;
    for (size_t i = 0U; i < items.size(); i++)
    {
        const char *item = text(items[i]);
        if (!nivaloIsToken(item)) return false;
        for (size_t earlier = 0U; earlier < i; earlier++)
        {
            if (strcmp(item, text(items[earlier])) == 0) return false;
        }
    }
    return true;
}

// The envelope's x (common#/$defs/birthExtension) as far as a downlink's receiver needs it: an object with
// its features. Any x on a downlink then fails x-placement.
bool validBirthExtension(JsonVariantConst value)
{
    return value.is<JsonObjectConst>() && tokenSet(value["features"], NivaloV11::MaxFeatures);
}

bool lifetimeValid(int64_t issuedAtMs, int64_t expiresAtMs, int64_t maximumMs)
{
    const int64_t lifetime = expiresAtMs - issuedAtMs;
    return lifetime > 0 && lifetime <= maximumMs;
}
} // namespace

bool nivaloValidUuidValue(JsonVariantConst value)
{
    return nivaloIsUuid(text(value));
}

bool nivaloValidUtcValue(JsonVariantConst value)
{
    return nivaloParseUtc(text(value), NULL);
}

bool nivaloValidNameValue(JsonVariantConst value)
{
    return nivaloIsName(text(value));
}

bool nivaloValidFunctionNameValue(JsonVariantConst value)
{
    return nivaloIsFunctionName(text(value));
}

bool nivaloValidTextValue(JsonVariantConst value, size_t maxBytes)
{
    return nivaloIsText(text(value), maxBytes);
}

bool nivaloValidPositiveUint32(JsonVariantConst value)
{
    return integerIn(value, 1, 4294967295LL);
}

bool nivaloValidCommandArguments(JsonVariantConst arguments)
{
    return arguments.is<JsonObjectConst>() && nonNull(arguments);
}

bool nivaloValidFirmware(JsonVariantConst value)
{
    static const char *const Members[] = {"version",    "hardware", "targets",           "otaSlotBytes",
                                          "chipTarget", "layoutId", "firmwareProductId", "securityVersion",
                                          "acceptsSessionStamp"};
    if (!value.is<JsonObjectConst>())
    {
        return false;
    }
    JsonObjectConst firmware = value.as<JsonObjectConst>();
    // nivalo-protocol#7: acceptsSessionStamp is true or omitted.
    if (has(firmware, "acceptsSessionStamp") &&
        !(firmware["acceptsSessionStamp"].is<bool>() && firmware["acceptsSessionStamp"].as<bool>()))
    {
        return false;
    }
    if (!onlyMembers(firmware, Members, 9U) || !has(firmware, "version") || !has(firmware, "hardware") ||
        !has(firmware, "targets") || !nivaloValidTextValue(firmware["version"], 64U) ||
        !nivaloValidTextValue(firmware["hardware"], 64U) || !firmware["targets"].is<JsonArrayConst>())
    {
        return false;
    }
    // Optional (nivalo-protocol#12): whole 4 KiB sectors, 64 KiB to 16 MiB.
    if (has(firmware, "otaSlotBytes") &&
        (!integerIn(firmware["otaSlotBytes"], NivaloV11::MinOtaSlotBytes, NivaloV11::MaxOtaSlotBytes) ||
         firmware["otaSlotBytes"].as<int64_t>() % NivaloV11::OtaSlotSectorBytes != 0))
    {
        return false;
    }
    // nivalo-protocol#14: the chip target, the measured layout (only with a chip target), and the
    // running image's product with its security version (both or neither).
    if ((has(firmware, "chipTarget") && !nivaloIsChipTarget(text(firmware["chipTarget"]))) ||
        (has(firmware, "layoutId") && (!has(firmware, "chipTarget") || !nivaloIsLayoutId(text(firmware["layoutId"])))) ||
        has(firmware, "firmwareProductId") != has(firmware, "securityVersion") ||
        (has(firmware, "firmwareProductId") && (!nivaloValidUuidValue(firmware["firmwareProductId"]) ||
                                                !integerIn(firmware["securityVersion"], 1, 2147483647LL))))
    {
        return false;
    }
    JsonArrayConst targets = firmware["targets"].as<JsonArrayConst>();
    if (targets.size() < 1U || targets.size() > 2U)
    {
        return false;
    }
    bool esp32 = false, stm32 = false;
    for (JsonVariantConst target : targets)
    {
        const char *name = text(target);
        if (name != NULL && strcmp(name, "esp32") == 0 && !esp32)
        {
            esp32 = true;
        }
        else if (name != NULL && strcmp(name, "stm32") == 0 && !stm32)
        {
            stm32 = true;
        }
        else
        {
            return false;
        }
    }
    return true;
}

bool nivaloValidSessionStamp(JsonVariantConst value)
{
    static const char *const Members[] = {"boot", "connection"};
    if (!value.is<JsonObjectConst>())
    {
        return false;
    }
    JsonObjectConst session = value.as<JsonObjectConst>();
    return onlyMembers(session, Members, 2U) && nivaloValidPositiveUint32(session["boot"]) &&
           nivaloValidPositiveUint32(session["connection"]);
}

bool nivaloValidEnvelope(JsonVariantConst value)
{
    static const char *const Members[] = {"schema",   "messageId", "deviceId", "sentAt", "correlationId",
                                          "firmware", "session",   "x",        "payload"};
    if (!value.is<JsonObjectConst>())
    {
        return false;
    }
    JsonObjectConst envelope = value.as<JsonObjectConst>();
    const char *schema = text(envelope["schema"]);
    // x (v1.2) belongs to a birth only; a receiver of anything else rejects it by x-placement, after the schema.
    return onlyMembers(envelope, Members, 9U) && schema != NULL && strcmp(schema, NivaloV11::SchemaMarker) == 0 &&
           nivaloValidUuidValue(envelope["messageId"]) && nivaloValidUuidValue(envelope["deviceId"]) &&
           nivaloValidUtcValue(envelope["sentAt"]) &&
           (!has(envelope, "correlationId") || nivaloValidUuidValue(envelope["correlationId"])) &&
           (!has(envelope, "firmware") || nivaloValidFirmware(envelope["firmware"])) &&
           (!has(envelope, "session") || nivaloValidSessionStamp(envelope["session"])) &&
           (!has(envelope, "x") || validBirthExtension(envelope["x"])) && envelope["payload"].is<JsonObjectConst>();
}

bool nivaloValidCommandPayload(JsonVariantConst value)
{
    static const char *const Members[] = {"commandSeq", "issuedAt", "expiresAt", "command", "arguments", "requestedBy"};
    if (!value.is<JsonObjectConst>())
    {
        return false;
    }
    JsonObjectConst payload = value.as<JsonObjectConst>();
    if (!onlyMembers(payload, Members, 6U) || !nivaloValidPositiveUint32(payload["commandSeq"]) ||
        !nivaloValidUtcValue(payload["issuedAt"]) || !nivaloValidUtcValue(payload["expiresAt"]) ||
        !nivaloValidNameValue(payload["command"]) || !nivaloValidCommandArguments(payload["arguments"]) ||
        (has(payload, "requestedBy") && !nivaloValidTextValue(payload["requestedBy"], 128U)))
    {
        return false;
    }
    const char *command = text(payload["command"]);
    if (strcmp(command, "requestDefinitions") == 0)
    {
        return payload["arguments"].as<JsonObjectConst>().size() == 0U;
    }
    return !nivaloIsReservedFunctionName(command);
}

bool nivaloValidOtaManifest(JsonVariantConst value)
{
    static const char *const Members[] = {"format", "target", "productId", "securityVersion", "sizeBytes", "sha256"};
    if (!value.is<JsonObjectConst>())
    {
        return false;
    }
    JsonObjectConst manifest = value.as<JsonObjectConst>();
    const char *target = text(manifest["target"]);
    return onlyMembers(manifest, Members, 6U) && integerIn(manifest["format"], 2, 2) && target != NULL &&
           strcmp(target, "esp32") == 0 && nivaloValidUuidValue(manifest["productId"]) &&
           integerIn(manifest["securityVersion"], 1, 2147483647LL) && integerIn(manifest["sizeBytes"], 1, 134217728LL) &&
           nivaloIsLowerHex(text(manifest["sha256"]), 64U);
}

bool nivaloValidOtaPayload(JsonVariantConst value)
{
    static const char *const Members[] = {"commandSeq", "issuedAt", "expiresAt", "manifest", "url", "signature", "requestedBy"};
    static const char *const SignatureMembers[] = {"algorithm", "keyId", "value"};
    if (!value.is<JsonObjectConst>())
    {
        return false;
    }
    JsonObjectConst payload = value.as<JsonObjectConst>();
    if (!onlyMembers(payload, Members, 7U) || !nivaloValidPositiveUint32(payload["commandSeq"]) ||
        !nivaloValidUtcValue(payload["issuedAt"]) || !nivaloValidUtcValue(payload["expiresAt"]) ||
        !nivaloValidOtaManifest(payload["manifest"]) || !otaUrl(text(payload["url"])) ||
        !payload["signature"].is<JsonObjectConst>() ||
        (has(payload, "requestedBy") && !nivaloValidTextValue(payload["requestedBy"], 128U)))
    {
        return false;
    }
    JsonObjectConst signature = payload["signature"].as<JsonObjectConst>();
    const char *algorithm = text(signature["algorithm"]);
    return onlyMembers(signature, SignatureMembers, 3U) && algorithm != NULL &&
           strcmp(algorithm, "ecdsa-p256-sha256") == 0 && matches(text(signature["keyId"]), 1U, 64U, keyIdChar) &&
           base64Pattern(text(signature["value"]));
}

NivaloDownlinkOutcome nivaloParseDownlink(const NivaloTopics &topics, const char *topic, const uint8_t *payload,
                                          size_t length, NivaloOperation *operation)
{
    if (operation == NULL || payload == NULL)
    {
        return NIVALO_DOWNLINK_DROPPED;
    }
    *operation = NivaloOperation();
    NivaloOperationClass operationClass;
    char routeId[37];
    if (!topics.parseDownlink(topic, &operationClass, routeId))
    {
        return NIVALO_DOWNLINK_DROPPED;
    }
    const size_t limit = operationClass == NIVALO_OPERATION_OTA ? NivaloV11::MaxOtaBytes : NivaloV11::MaxCommandBytes;
    if (length > limit)
    {
        return NIVALO_DOWNLINK_DROPPED;
    }
    const char *bytes = reinterpret_cast<const char *>(payload);
    NivaloJsonScan scan;
    if (nivaloScanJson(bytes, length, NivaloV11::MaxDepth, NivaloV11::MaxValues, &scan) != NIVALO_JSON_OK ||
        !scan.rootIsObject || !scan.hasPayload)
    {
        return NIVALO_DOWNLINK_DROPPED;
    }
    // The fingerprint covers the payload value exactly as received, before anything is copied.
    if (!nivaloSha256(payload + scan.payloadOffset, scan.payloadLength, operation->fingerprint))
    {
        return NIVALO_DOWNLINK_DROPPED;
    }

    // Read-only input: ArduinoJson copies strings instead of moving bytes inside the buffer.
    DynamicJsonDocument document(JSON_OBJECT_SIZE(NivaloV11::MaxValues) + length + 64U);
    if (deserializeJson(document, bytes, length) != DeserializationError::Ok)
    {
        return NIVALO_DOWNLINK_DROPPED;
    }
    JsonVariantConst envelope = document.as<JsonVariantConst>();
    if (!nivaloValidEnvelope(envelope))
    {
        return NIVALO_DOWNLINK_DROPPED;
    }
    const char *deviceId = text(envelope["deviceId"]);
    const char *correlationId = text(envelope["correlationId"]);
    if (strcmp(deviceId, topics.deviceId()) != 0 || correlationId == NULL || strcmp(correlationId, routeId) != 0)
    {
        return NIVALO_DOWNLINK_DROPPED;
    }
    JsonObjectConst body = envelope["payload"].as<JsonObjectConst>();
    if (!nivaloValidPositiveUint32(body["commandSeq"]))
    {
        return NIVALO_DOWNLINK_DROPPED;
    }
    const uint32_t seq = body["commandSeq"].as<uint32_t>();
    if (!nivaloSeqMatchesId(seq, routeId))
    {
        return NIVALO_DOWNLINK_DROPPED;
    }

    operation->operationClass = operationClass;
    memcpy(operation->id, routeId, sizeof(routeId));
    operation->seq = seq;
    // Read only for the application's freshness check (NivaloInvocation); it decides nothing here.
    if (!nivaloParseUtc(text(envelope["sentAt"]), &operation->sentAtMs))
    {
        operation->sentAtMs = 0;
    }
    // The session this delivery was published for (nivalo-protocol#7), already checked with the
    // envelope; likewise only for the application.
    if (has(envelope.as<JsonObjectConst>(), "session"))
    {
        operation->sessionStamped = true;
        operation->stampBoot = envelope["session"]["boot"].as<uint32_t>();
        operation->stampConnection = envelope["session"]["connection"].as<uint32_t>();
    }

    // firmware-placement and x-placement (section 4.3): envelope firmware and x belong on availability
    // birth only.
    if (has(envelope.as<JsonObjectConst>(), "firmware") || has(envelope.as<JsonObjectConst>(), "x"))
    {
        return NIVALO_DOWNLINK_IDENTIFIED;
    }

    if (operationClass == NIVALO_OPERATION_COMMAND)
    {
        if (!nivaloValidCommandPayload(body) || !nivaloParseUtc(text(body["issuedAt"]), &operation->issuedAtMs) ||
            !nivaloParseUtc(text(body["expiresAt"]), &operation->expiresAtMs) ||
            !lifetimeValid(operation->issuedAtMs, operation->expiresAtMs, NivaloV11::GenericLifetimeMs) ||
            !copyText(operation->command, sizeof(operation->command), text(body["command"])))
        {
            return NIVALO_DOWNLINK_IDENTIFIED;
        }
        // The arguments are kept as the exact bytes received, so the validator and the handler see
        // the values that were sent (and the fingerprint covers).
        NivaloJsonScan inner;
        inner.captureMember = "arguments";
        if (nivaloScanJson(bytes + scan.payloadOffset, scan.payloadLength, NivaloV11::MaxDepth, NivaloV11::MaxValues,
                           &inner) != NIVALO_JSON_OK ||
            !inner.hasPayload || inner.payloadLength == 0U || inner.payloadLength >= sizeof(operation->arguments))
        {
            return NIVALO_DOWNLINK_IDENTIFIED;
        }
        memcpy(operation->arguments, bytes + scan.payloadOffset + inner.payloadOffset, inner.payloadLength);
        operation->arguments[inner.payloadLength] = '\0';
        operation->argumentsLength = inner.payloadLength;
        operation->valid = true;
        return NIVALO_DOWNLINK_IDENTIFIED;
    }

    if (!nivaloValidOtaPayload(body) || !nivaloParseUtc(text(body["issuedAt"]), &operation->issuedAtMs) ||
        !nivaloParseUtc(text(body["expiresAt"]), &operation->expiresAtMs) ||
        !lifetimeValid(operation->issuedAtMs, operation->expiresAtMs, NivaloV11::OtaLifetimeMs) ||
        !nivaloStrictDerSignature(text(body["signature"]["value"])))
    {
        return NIVALO_DOWNLINK_IDENTIFIED;
    }
    JsonObjectConst manifest = body["manifest"].as<JsonObjectConst>();
    operation->valid = copyText(operation->manifest.productId, sizeof(operation->manifest.productId), text(manifest["productId"])) &&
                       copyText(operation->manifest.sha256, sizeof(operation->manifest.sha256), text(manifest["sha256"])) &&
                       copyText(operation->url, sizeof(operation->url), text(body["url"])) &&
                       copyText(operation->keyId, sizeof(operation->keyId), text(body["signature"]["keyId"])) &&
                       copyText(operation->signature, sizeof(operation->signature), text(body["signature"]["value"]));
    operation->manifest.securityVersion = manifest["securityVersion"].as<uint32_t>();
    operation->manifest.sizeBytes = manifest["sizeBytes"].as<uint32_t>();
    return NIVALO_DOWNLINK_IDENTIFIED;
}

// --- x/down ------------------------------------------------------------------------------------

namespace
{
// Past a JSON string that starts at *position (its opening quote), in text the strict scan has passed.
void skipString(const char *text, size_t length, size_t *position)
{
    size_t at = *position + 1U;
    while (at < length && text[at] != '"')
    {
        at += text[at] == '\\' ? 2U : 1U;
    }
    *position = at + 1U;
}

void skipSpace(const char *text, size_t length, size_t *position)
{
    while (*position < length && (text[*position] == ' ' || text[*position] == '\t' || text[*position] == '\n' ||
                                  text[*position] == '\r'))
    {
        (*position)++;
    }
}

// The numbers of a set's values object, read from its text before the in-place parse cuts it: each member's
// number in millionths, at the member's place in set (NULL: only checked). False when one isn't an exact decimal
// within +-4294967295.999999 (the schema's decimal), which a double can't tell. The text has passed the strict
// scan; a value that is neither a number, a string nor true or false fails the schema afterwards.
bool readExactNumbers(const char *text, size_t length, NivaloSettingsSet *set)
{
    size_t position = 0U;
    skipSpace(text, length, &position);
    if (position >= length || text[position] != '{')
    {
        return true;
    }
    position++;
    for (size_t member = 0U; position < length; member++)
    {
        skipSpace(text, length, &position);
        if (position >= length || text[position] != '"')
        {
            return true;
        }
        skipString(text, length, &position);
        skipSpace(text, length, &position);
        position++; // ':'
        skipSpace(text, length, &position);
        if (position >= length)
        {
            return true;
        }
        const char first = text[position];
        if (first == '"')
        {
            skipString(text, length, &position);
        }
        else if (first == 't' || first == 'n')
        {
            position += 4U;
        }
        else if (first == 'f')
        {
            position += 5U;
        }
        else if (first == '{' || first == '[')
        {
            return true;
        }
        else
        {
            const size_t start = position;
            while (position < length && ((text[position] >= '0' && text[position] <= '9') || text[position] == '-' ||
                                         text[position] == '+' || text[position] == '.' || text[position] == 'e' ||
                                         text[position] == 'E'))
            {
                position++;
            }
            int64_t micro = 0;
            if (!nivaloParseMicro(text + start, position - start, &micro))
            {
                return false;
            }
            if (set != NULL && member < NivaloSettingsMax)
            {
                set->entries[member].number = micro;
            }
        }
        skipSpace(text, length, &position);
        if (position >= length || text[position] != ',')
        {
            return true;
        }
        position++;
    }
    return true;
}
} // namespace

bool nivaloValidSettingsPayload(JsonVariantConst value)
{
    // Open: members it doesn't know are ignored, whatever they hold. values is not: every member is a setting.
    if (!value.is<JsonObjectConst>()) return false;
    JsonObjectConst payload = value.as<JsonObjectConst>();
    const char *kind = text(payload["kind"]);
    if (kind == NULL || strcmp(kind, "settings") != 0 || !integerIn(payload["cat"], 1, 2147483647) ||
        !integerIn(payload["rev"], 1, 2147483647) || !payload["values"].is<JsonObjectConst>())
    {
        return false;
    }
    JsonObjectConst values = payload["values"].as<JsonObjectConst>();
    if (values.size() > NivaloSettingsMax)
    {
        return false;
    }
    for (JsonPairConst member : values)
    {
        const JsonVariantConst setting = member.value();
        if (!nivaloIsSettingName(member.key().c_str()))
        {
            return false;
        }
        if (setting.is<bool>())
        {
            continue;
        }
        if (setting.is<const char *>())
        {
            if (!nivaloIsSettingText(setting.as<const char *>(), strlen(setting.as<const char *>()))) return false;
            continue;
        }
        // A number by its type only: its range and its six decimals are the exact scan's (readExactNumbers()), as a
        // double can't tell them (4294967295.999999 reads as more).
        if (!setting.is<double>())
        {
            return false;
        }
    }
    return true;
}

bool nivaloValidWelcomePayload(JsonVariantConst value)
{
    // Open: members it doesn't know are ignored, whatever they hold.
    if (!value.is<JsonObjectConst>()) return false;
    JsonObjectConst payload = value.as<JsonObjectConst>();
    const char *kind = text(payload["kind"]);
    const char *work = text(payload["work"]);
    if (kind == NULL || strcmp(kind, "welcome") != 0 || !nivaloValidPositiveUint32(payload["q"]) ||
        !tokenSet(payload["features"], NivaloV11::MaxFeatures) || !nivaloIsToken(work) ||
        (has(payload, "backBy") && !nivaloValidUtcValue(payload["backBy"])) ||
        (has(payload, "crash") && !nivaloValidUuidValue(payload["crash"])) ||
        (has(payload, "send") && !tokenSet(payload["send"], 8U)))
    {
        return false;
    }
    // work sleep comes with the poll's backBy.
    return strcmp(work, "sleep") != 0 || has(payload, "backBy");
}

NivaloXDownOutcome nivaloParseXDown(const NivaloTopics &topics, const char *topic, uint8_t *payload, size_t length,
                                    NivaloWelcome *welcome, NivaloSettingsSet *set)
{
    if (welcome == NULL || payload == NULL || topic == NULL || topics.deviceId()[0] == '\0' ||
        strcmp(topic, topics.xDown()) != 0 || length > NivaloV11::MaxXDownBytes)
    {
        return NIVALO_XDOWN_DROPPED;
    }
    *welcome = NivaloWelcome();
    const char *bytes = reinterpret_cast<const char *>(payload);
    NivaloJsonScan scan;
    if (nivaloScanJson(bytes, length, NivaloV11::MaxDepth, NivaloV11::MaxValues, &scan) != NIVALO_JSON_OK ||
        !scan.rootIsObject || !scan.hasPayload)
    {
        return NIVALO_XDOWN_DROPPED;
    }
    // A set's values as sent, before the parse below cuts their text: their size (settings-bytes) and each number
    // read exactly, into *set. Counted only if the payload turns out to be a set.
    NivaloJsonScan values;
    values.captureMember = "values";
    const bool hasValues = nivaloScanJson(bytes + scan.payloadOffset, scan.payloadLength, NivaloV11::MaxDepth,
                                          NivaloV11::MaxValues, &values) == NIVALO_JSON_OK &&
                           values.rootIsObject && values.hasPayload;
    const bool exactNumbers =
        hasValues && readExactNumbers(bytes + scan.payloadOffset + values.payloadOffset, values.payloadLength, set);
    // Parsed in place (the strings stay in the buffer, which is the caller's to change), in one slot per value
    // the scan counted: at most 192 slots, 3 KB on the board, whatever the payload's size.
    DynamicJsonDocument document(JSON_OBJECT_SIZE(scan.values + 1U));
    if (document.capacity() == 0U ||
        deserializeJson(document, reinterpret_cast<char *>(payload), length) != DeserializationError::Ok)
    {
        return NIVALO_XDOWN_DROPPED;
    }
    JsonVariantConst envelope = document.as<JsonVariantConst>();
    JsonObjectConst members = envelope.as<JsonObjectConst>();
    // Envelope schema, identity, correlation (none on x/down).
    if (!nivaloValidEnvelope(envelope) || strcmp(text(envelope["deviceId"]), topics.deviceId()) != 0 ||
        has(members, "correlationId"))
    {
        return NIVALO_XDOWN_DROPPED;
    }
    // The payload schema its kind names; a kind this version doesn't know skips it (section 4.4).
    JsonVariantConst body = envelope["payload"];
    const char *kind = text(body["kind"]);
    if (!nivaloIsKind(kind))
    {
        return NIVALO_XDOWN_DROPPED;
    }
    const bool isWelcome = strcmp(kind, "welcome") == 0;
    const bool isSettings = strcmp(kind, "settings") == 0;
    if ((isWelcome && !nivaloValidWelcomePayload(body)) ||
        (isSettings && (!nivaloValidSettingsPayload(body) || !exactNumbers)))
    {
        return NIVALO_XDOWN_DROPPED;
    }
    // saved.schema.json: a stream (UUID) and through (uint32); members it doesn't know are ignored.
    const bool isSaved = strcmp(kind, "saved") == 0;
    if (isSaved && (!nivaloValidUuidValue(body["stream"]) || !integerIn(body["through"], 0, 4294967295LL)))
    {
        return NIVALO_XDOWN_DROPPED;
    }
    // firmware-placement, session-placement (required here), x-placement.
    if (has(members, "firmware") || !has(members, "session") || has(members, "x"))
    {
        return NIVALO_XDOWN_DROPPED;
    }
    if (isSettings)
    {
        // settings-bytes (section 4.3): the values object as sent, from its { to its }.
        if (values.payloadLength > NivaloSettingsValuesBytes)
        {
            return NIVALO_XDOWN_DROPPED;
        }
        if (set == NULL)
        {
            return NIVALO_XDOWN_IGNORED;
        }
        set->session.boot = envelope["session"]["boot"].as<uint32_t>();
        set->session.connection = envelope["session"]["connection"].as<uint32_t>();
        set->cat = body["cat"].as<uint32_t>();
        set->rev = body["rev"].as<uint32_t>();
        set->count = 0U;
        // In the order they were sent, as the numbers were read (their places hold them already).
        for (JsonPairConst member : body["values"].as<JsonObjectConst>())
        {
            NivaloSettingsSet::Entry &entry = set->entries[set->count];
            entry.name = member.key().c_str();
            entry.text = NULL;
            entry.textLength = 0U;
            if (member.value().is<bool>())
            {
                entry.type = NIVALO_SETTING_BOOL;
                entry.number = member.value().as<bool>() ? 1 : 0;
            }
            else if (member.value().is<const char *>())
            {
                entry.type = NIVALO_SETTING_TEXT;
                entry.text = member.value().as<const char *>();
                entry.textLength = strlen(entry.text);
                entry.number = 0;
            }
            else
            {
                entry.type = NIVALO_SETTING_NUMBER;
            }
            set->count++;
        }
        return NIVALO_XDOWN_SETTINGS;
    }
    welcome->session.boot = envelope["session"]["boot"].as<uint32_t>();
    welcome->session.connection = envelope["session"]["connection"].as<uint32_t>();
    if (isSaved)
    {
        memcpy(welcome->savedStream, text(body["stream"]), sizeof(welcome->savedStream) - 1U);
        welcome->savedThrough = body["through"].as<uint32_t>();
        return NIVALO_XDOWN_SAVED;
    }
    if (!isWelcome)
    {
        // A kind this version knows and doesn't take from the server.
        return NIVALO_XDOWN_IGNORED;
    }
    welcome->q = body["q"].as<uint32_t>();
    for (JsonVariantConst feature : body["features"].as<JsonArrayConst>())
    {
        welcome->features |= nivaloFeatureBit(text(feature));
    }
    const char *work = text(body["work"]);
    welcome->work = strcmp(work, "none") == 0    ? NIVALO_WORK_NONE
                    : strcmp(work, "sleep") == 0 ? NIVALO_WORK_SLEEP
                                                 : NIVALO_WORK_WAIT;
    if (has(body.as<JsonObjectConst>(), "backBy"))
    {
        (void)nivaloParseUtc(text(body["backBy"]), &welcome->backByMs);
    }
    if (has(body.as<JsonObjectConst>(), "crash"))
    {
        memcpy(welcome->crash, text(body["crash"]), sizeof(welcome->crash));
    }
    if (has(body.as<JsonObjectConst>(), "send"))
    {
        for (JsonVariantConst item : body["send"].as<JsonArrayConst>())
        {
            welcome->sendDefinitions = welcome->sendDefinitions || strcmp(text(item), "definitions") == 0;
        }
    }
    return NIVALO_XDOWN_WELCOME;
}

// The stand-in for Nivalo in check mode (CheckNivalo.h): MQTT 3.1.1's server side for the SDK's one connection, and
// Nivalo's reading of what the device publishes (nivalo-protocol, cloud MQTT v1.1).
#include "CheckNivalo.h"

#include "CheckMode.h"
#include "CheckRun.h"

#include <ArduinoJson.h>
#include <NivaloVirtualBoard.h>

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <deque>
#include <map>
#include <vector>

const char NivaloCheckDeviceId[] = "c4ec0000-0000-4000-8000-00000000c4ec";
#if defined(NIVALO_ENVIRONMENT_PRODUCTION)
#define NIVALO_CHECK_BROKER "\"mqttHost\":\"mqtt.nivalo.io\",\"mqttPort\":8883"
#else
#define NIVALO_CHECK_BROKER "\"mqttHost\":\"mqtt-staging.nivalo.io\",\"mqttPort\":8884"
#endif
// The identity the virtual provisioning reads in check mode: this program's own device, the build environment's
// broker (which the SDK requires; nothing connects to it), no store floors.
const char NivaloCheckIdentity[] = "{\"deviceId\":\"c4ec0000-0000-4000-8000-00000000c4ec\"," NIVALO_CHECK_BROKER
                                   ",\"mqttClientId\":\"device-c4ec000000004000800000000000c4ec\","
                                   "\"mqttUsername\":\"device-c4ec000000004000800000000000c4ec\"}";

namespace
{
// The welcome: a connection is accepted this long after it was asked for.
const uint64_t ConnectUs = 1000000ULL;
const uint64_t CommandLifetimeMs = 300000ULL;

struct Pending
{
    int line;
    std::string function;
    std::string arguments;
};

bool open = false;
std::vector<uint8_t> fromDevice;
std::deque<uint8_t> toDevice;
bool subscribedToCommands = false;
bool birthSeen = false;
bool stamps = false;
uint32_t sessionBoot = 0U;
uint32_t sessionConnection = 0U;
std::deque<Pending> pending;
uint32_t commandSeq = 0U;
std::map<std::string, int> callOfOperation;

std::string prefix()
{
    return std::string("nivalo/v1.1/devices/") + NivaloCheckDeviceId + "/";
}

int64_t utcNowUs() { return NivaloCheckEpochUs + (int64_t)nivaloCheckNow(); }

std::string iso(int64_t utcUs)
{
    const time_t seconds = (time_t)(utcUs / 1000000LL);
    struct tm parts;
    gmtime_r(&seconds, &parts);
    char text[64];
    snprintf(text, sizeof(text), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", parts.tm_year + 1900, parts.tm_mon + 1,
             parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec, (int)((utcUs / 1000LL) % 1000LL));
    return text;
}

// "2026-01-01T00:00:05Z" or with milliseconds, as Unix microseconds; false for anything else.
bool parseIso(const char *text, int64_t *utcUs)
{
    if (text == nullptr) return false;
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0, consumed = 0;
    if (sscanf(text, "%4d-%2d-%2dT%2d:%2d:%2d%n", &year, &month, &day, &hour, &minute, &second, &consumed) != 6)
        return false;
    int milliseconds = 0;
    const char *rest = text + consumed;
    if (*rest == '.')
    {
        ++rest;
        int digits = 0;
        while (*rest >= '0' && *rest <= '9')
        {
            if (digits < 3) milliseconds = milliseconds * 10 + (*rest - '0');
            ++digits;
            ++rest;
        }
        while (digits++ < 3) milliseconds *= 10;
    }
    if (*rest != 'Z') return false;
    struct tm parts;
    memset(&parts, 0, sizeof(parts));
    parts.tm_year = year - 1900;
    parts.tm_mon = month - 1;
    parts.tm_mday = day;
    parts.tm_hour = hour;
    parts.tm_min = minute;
    parts.tm_sec = second;
    *utcUs = (int64_t)timegm(&parts) * 1000000LL + (int64_t)milliseconds * 1000LL;
    return true;
}

void send(std::initializer_list<uint8_t> bytes)
{
    for (uint8_t byte : bytes) toDevice.push_back(byte);
    nivaloServiceWake();
}

void sendLength(size_t length)
{
    do
    {
        uint8_t digit = (uint8_t)(length % 128U);
        length /= 128U;
        if (length > 0U) digit |= 0x80U;
        toDevice.push_back(digit);
    } while (length > 0U);
}

nivalo_check::Reported reportedOf(JsonVariantConst value)
{
    nivalo_check::Reported reported;
    if (value.isNull()) reported.kind = nivalo_check::Reported::Null;
    else if (value.is<bool>()) reported.kind = value.as<bool>() ? nivalo_check::Reported::True : nivalo_check::Reported::False;
    else if (value.is<double>())
    {
        reported.kind = nivalo_check::Reported::Number;
        reported.number = value.as<double>();
    }
    else if (value.is<const char *>())
    {
        reported.kind = nivalo_check::Reported::Text;
        reported.text = value.as<const char *>();
    }
    else
    {
        reported.kind = nivalo_check::Reported::Other;
        serializeJson(value, reported.text);
    }
    return reported;
}

nivalo_check::Reported textOf(const char *text)
{
    nivalo_check::Reported reported;
    reported.kind = nivalo_check::Reported::Text;
    reported.text = text != nullptr ? text : "";
    return reported;
}

} // namespace

// A reading counts when the sketch makes it (CheckMode.h): the batch that carries it later only repeats it.
void nivaloVirtualReading(const char *name, const double *value, const char *raw, int64_t utcMs)
{
    if (!nivaloCheckMode() || name == nullptr) return;
    nivalo_check::Reported reported;
    if (value != nullptr)
    {
        reported.kind = nivalo_check::Reported::Number;
        reported.number = *value;
    }
    else
    {
        reported = textOf(raw);
    }
    nivaloCheckReport(name, reported, utcMs * 1000LL);
}

namespace
{
void deliverPending()
{
    if (!open || !subscribedToCommands || !birthSeen) return;
    while (!pending.empty())
    {
        const Pending call = pending.front();
        pending.pop_front();
        ++commandSeq;
        char operation[40];
        char messageId[40];
        snprintf(operation, sizeof(operation), "c0000000-0000-4000-8000-%012x", (unsigned)commandSeq);
        snprintf(messageId, sizeof(messageId), "c1000000-0000-4000-8000-%012x", (unsigned)commandSeq);
        callOfOperation[operation] = call.line;
        const int64_t now = utcNowUs();
        std::string envelope = std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"") + messageId +
                               "\",\"deviceId\":\"" + NivaloCheckDeviceId + "\",\"sentAt\":\"" + iso(now) +
                               "\",\"correlationId\":\"" + operation + "\"";
        if (stamps)
        {
            char session[64];
            snprintf(session, sizeof(session), ",\"session\":{\"boot\":%u,\"connection\":%u}", (unsigned)sessionBoot,
                     (unsigned)sessionConnection);
            envelope += session;
        }
        char sequence[24];
        snprintf(sequence, sizeof(sequence), "%u", (unsigned)commandSeq);
        envelope += std::string(",\"payload\":{\"commandSeq\":") + sequence + ",\"issuedAt\":\"" + iso(now) +
                    "\",\"expiresAt\":\"" + iso(now + (int64_t)CommandLifetimeMs * 1000LL) + "\",\"command\":" +
                    nivalo_check::jsonString(call.function) + ",\"arguments\":" + call.arguments + "}}";
        const std::string topic = prefix() + "commands/" + operation;
        toDevice.push_back(0x30U);
        sendLength(2U + topic.size() + envelope.size());
        toDevice.push_back((uint8_t)(topic.size() >> 8));
        toDevice.push_back((uint8_t)(topic.size() & 0xffU));
        for (char c : topic) toDevice.push_back((uint8_t)c);
        for (char c : envelope) toDevice.push_back((uint8_t)c);
        nivaloServiceWake();
    }
}

void heard(const std::string &topic, const std::string &payload)
{
    const std::string head = prefix();
    if (topic.compare(0, head.size(), head) != 0) return;
    const std::string route = topic.substr(head.size());
    DynamicJsonDocument document(32768);
    if (deserializeJson(document, payload) != DeserializationError::Ok) return;
    const JsonObjectConst envelope = document.as<JsonObjectConst>();
    const JsonObjectConst body = envelope["payload"];
    int64_t sentAt = utcNowUs();
    (void)parseIso(envelope["sentAt"], &sentAt);
    if (route == "telemetry")
    {
        for (JsonObjectConst sample : body["samples"].as<JsonArrayConst>())
        {
            int64_t at = sentAt;
            (void)parseIso(sample["at"], &at);
            for (JsonObjectConst metric : sample["metrics"].as<JsonArrayConst>())
            {
                const char *name = metric["name"];
                if (name == nullptr) continue;
                if (metric.containsKey("value")) nivaloCheckReport(name, reportedOf(metric["value"]), at);
                else if (metric.containsKey("raw")) nivaloCheckReport(name, textOf(metric["raw"]), at);
            }
        }
    }
    else if (route == "state")
    {
        const char *name = body["name"];
        if (name != nullptr) nivaloCheckReport(name, reportedOf(body["value"]), sentAt);
    }
    else if (route == "events")
    {
        const char *name = body["name"];
        if (name == nullptr) return;
        if (body.containsKey("data")) nivaloCheckReport(name, reportedOf(body["data"]), sentAt);
        else if (body.containsKey("raw")) nivaloCheckReport(name, textOf(body["raw"]), sentAt);
        else nivaloCheckReport(name, nivalo_check::Reported(), sentAt);
    }
    else if (route == "availability")
    {
        const char *kind = body["kind"];
        if (kind != nullptr && strcmp(kind, "birth") == 0)
        {
            sessionBoot = body["boot"] | 0U;
            sessionConnection = body["connection"] | 0U;
            stamps = envelope["firmware"]["acceptsSessionStamp"] | false;
            birthSeen = true;
            deliverPending();
        }
    }
    else if (route.compare(0, 9, "commands/") == 0 && route.size() > 13U && route.compare(route.size() - 4U, 4U, "/ack") == 0)
    {
        const std::string operation = route.substr(9, route.size() - 13U);
        const auto found = callOfOperation.find(operation);
        const char *status = body["status"];
        if (found == callOfOperation.end() || status == nullptr) return;
        if (strcmp(status, "succeeded") == 0)
        {
            nivaloCheckCallAnswered(found->second, true, "");
        }
        else if (strcmp(status, "failed") == 0 || strcmp(status, "indeterminate") == 0)
        {
            std::string why = body["code"] | status;
            const char *message = body["message"];
            if (message != nullptr) why += std::string(": ") + message;
            if (strcmp(status, "indeterminate") == 0) why = "its outcome is unknown (" + why + ")";
            nivaloCheckCallAnswered(found->second, false, why);
        }
    }
}

// One packet from the device: answered as the broker answers it.
void packet(uint8_t first, const uint8_t *body, size_t length)
{
    const uint8_t type = (uint8_t)(first >> 4);
    switch (type)
    {
    case 1: // CONNECT
        send({0x20U, 0x02U, 0x00U, 0x00U});
        break;
    case 3: // PUBLISH
    {
        if (length < 2U) return;
        const size_t topicLength = ((size_t)body[0] << 8) | body[1];
        const unsigned qos = (first >> 1) & 0x03U;
        size_t at = 2U + topicLength;
        if (at > length) return;
        const std::string topic(reinterpret_cast<const char *>(body + 2), topicLength);
        if (qos > 0U)
        {
            if (at + 2U > length) return;
            send({0x40U, 0x02U, body[at], body[at + 1U]});
            at += 2U;
        }
        heard(topic, std::string(reinterpret_cast<const char *>(body + at), length - at));
        break;
    }
    case 8: // SUBSCRIBE
    {
        if (length < 2U) return;
        std::vector<uint8_t> granted;
        size_t at = 2U;
        while (at + 2U <= length)
        {
            const size_t topicLength = ((size_t)body[at] << 8) | body[at + 1U];
            if (at + 2U + topicLength + 1U > length) break;
            const std::string filter(reinterpret_cast<const char *>(body + at + 2U), topicLength);
            if (filter == prefix() + "commands/+") subscribedToCommands = true;
            granted.push_back((uint8_t)(body[at + 2U + topicLength] & 0x03U));
            at += 2U + topicLength + 1U;
        }
        toDevice.push_back(0x90U);
        sendLength(2U + granted.size());
        toDevice.push_back(body[0]);
        toDevice.push_back(body[1]);
        for (uint8_t qos : granted) toDevice.push_back(qos);
        nivaloServiceWake();
        deliverPending();
        break;
    }
    case 10: // UNSUBSCRIBE
        if (length >= 2U) send({0xb0U, 0x02U, body[0], body[1]});
        break;
    case 12: // PINGREQ
        send({0xd0U, 0x00U});
        break;
    case 14: // DISCONNECT
        open = false;
        break;
    default:
        break;
    }
}
} // namespace

void nivaloCheckNivaloConnect()
{
    // The welcome takes a second of the sketch's time.
    nivaloCheckSleep(ConnectUs);
    open = true;
    fromDevice.clear();
    toDevice.clear();
    subscribedToCommands = false;
    birthSeen = false;
}

void nivaloCheckNivaloClose() { open = false; }
bool nivaloCheckNivaloOpen() { return open; }

void nivaloCheckNivaloFromDevice(const uint8_t *data, size_t length)
{
    if (!open) return;
    fromDevice.insert(fromDevice.end(), data, data + length);
    for (;;)
    {
        if (fromDevice.size() < 2U) return;
        size_t remaining = 0U;
        size_t multiplier = 1U;
        size_t at = 1U;
        for (;;)
        {
            if (at >= fromDevice.size()) return;
            const uint8_t digit = fromDevice[at++];
            remaining += (size_t)(digit & 0x7fU) * multiplier;
            multiplier *= 128U;
            if ((digit & 0x80U) == 0U) break;
            if (at > 4U)
            {
                open = false;
                return;
            }
        }
        if (fromDevice.size() < at + remaining) return;
        packet(fromDevice[0], fromDevice.data() + at, remaining);
        fromDevice.erase(fromDevice.begin(), fromDevice.begin() + (long)(at + remaining));
    }
}

size_t nivaloCheckNivaloAvailable() { return toDevice.size(); }

size_t nivaloCheckNivaloToDevice(uint8_t *data, size_t length)
{
    size_t taken = 0U;
    while (taken < length && !toDevice.empty())
    {
        data[taken++] = toDevice.front();
        toDevice.pop_front();
    }
    return taken;
}

int nivaloCheckNivaloPeek() { return toDevice.empty() ? -1 : (int)toDevice.front(); }

void nivaloCheckNivaloCall(int line, const std::string &function, const std::string &arguments)
{
    pending.push_back({line, function, arguments});
    deliverPending();
}

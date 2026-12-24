#include "NivaloDevice.h"
#include "NivaloMemory.h"

#include <ArduinoJson.h>
#include <WiFi.h>

namespace
{
static constexpr size_t UartMessageJsonCapacity = 2048U;
static constexpr unsigned long HelloMs = 30000UL;
static constexpr unsigned long HeartbeatMs = 30000UL;
static constexpr unsigned long InvalidFrameReportMs = 60000UL;
static constexpr unsigned long InvalidFrameBackoffMs = 250UL;
static constexpr size_t DrainLimit = 8U;

const char *wifiStatusName(int status)
{
    switch (status)
    {
    case WL_IDLE_STATUS: return "idle";
    case WL_NO_SSID_AVAIL: return "no_ssid";
    case WL_SCAN_COMPLETED: return "scan_completed";
    case WL_CONNECTED: return "connected";
    case WL_CONNECT_FAILED: return "connect_failed";
    case WL_CONNECTION_LOST: return "connection_lost";
    case WL_DISCONNECTED: return "disconnected";
    default: return "unknown";
    }
}
} // namespace

void NivaloDevice::publishNivaloLinkHeartbeat(const char *payload)
{
    DynamicJsonDocument doc(1536);
    bool parsedPayload = false;

    if (payload != NULL && strlen(payload) > 0U)
    {
        DeserializationError err = deserializeJson(doc, payload);
        parsedPayload = (err == DeserializationError::Ok && doc.is<JsonObject>());
    }

    if (!parsedPayload)
    {
        doc.clear();
        doc.to<JsonObject>();
    }

    JsonObject esp32 = doc.createNestedObject("esp32");
    esp32["uptimeMs"] = millis();
    esp32["firmwareVersion"] = _firmwareVersion;
    esp32["hardware"] = _hardwareName;
    esp32["sdkVersion"] = ESP.getSdkVersion();
    esp32["chipModel"] = ESP.getChipModel();
    esp32["chipRevision"] = ESP.getChipRevision();
    esp32["cpuFreqMHz"] = ESP.getCpuFreqMHz();

    JsonObject wifi = esp32.createNestedObject("wifi");
    int wifiStatus = WiFi.status();
    wifi["status"] = wifiStatusName(wifiStatus);
    wifi["statusCode"] = wifiStatus;
    wifi["connected"] = (wifiStatus == WL_CONNECTED);
    if (wifiStatus == WL_CONNECTED)
    {
        wifi["rssiDbm"] = WiFi.RSSI();
        wifi["channel"] = WiFi.channel();
        wifi["ip"] = WiFi.localIP().toString();
    }

    JsonObject heap = esp32.createNestedObject("heap");
    const NivaloMemory memory = nivaloMemory();
    heap["totalBytes"] = memory.totalBytes;
    heap["freeBytes"] = memory.freeBytes;
    heap["minFreeBytes"] = memory.lowestBytes;
    heap["maxAllocBytes"] = memory.largestBlockBytes;

    JsonObject sketch = esp32.createNestedObject("sketch");
    sketch["sizeBytes"] = ESP.getSketchSize();
    sketch["freeBytes"] = ESP.getFreeSketchSpace();

    String enrichedPayload;
    if (!doc.overflowed() && serializeJson(doc, enrichedPayload) > 0U)
    {
        publishEvent("mcu.nivalolink.heartbeat", enrichedPayload.c_str(), "info");
        return;
    }

    publishEvent("mcu.nivalolink.heartbeat", payload != NULL ? payload : "{}", "info");
}

void NivaloDevice::handleNivaloLinkFrame(const NivaloLinkReceivedFrame &frame)
{
    if (!frame.valid || frame.duplicate || frame.type == NIVALO_LINK_FRAME_IDLE || frame.type == NIVALO_LINK_FRAME_POLL)
    {
        return;
    }

    if (frame.type == NIVALO_LINK_FRAME_HELLO)
    {
        publishEvent("mcu.nivalolink.hello", frame.payloadLength > 0U ? frame.payload : "{}", "info");
        return;
    }

    if (frame.type == NIVALO_LINK_FRAME_HEARTBEAT)
    {
        publishNivaloLinkHeartbeat(frame.payloadLength > 0U ? frame.payload : "{}");
        return;
    }

    if (frame.type == NIVALO_LINK_FRAME_ERROR)
    {
        publishEvent("mcu.nivalolink.error", frame.payloadLength > 0U ? frame.payload : "{}", "warning");
        return;
    }

    DynamicJsonDocument doc(UartMessageJsonCapacity);
    DeserializationError err = deserializeJson(doc, frame.payload);
    if (err)
    {
        char parseMessage[96];
        snprintf(
            parseMessage,
            sizeof(parseMessage),
            "%s type=0x%02x bytes=%u",
            err.c_str(),
            frame.type,
            (unsigned int)frame.payloadLength);
        publishEvent("esp32.nivalolink.parse_error", parseMessage, "warning");
        return;
    }

    if (frame.type == NIVALO_LINK_FRAME_TELEMETRY)
    {
        String value;
        JsonVariant payloadValue = doc["value"];
        const char *name = doc["name"] | "";
        const char *unit = doc["unit"] | "";
        if (strlen(unit) == 0)
        {
            unit = NULL;
        }

        if (strlen(name) == 0 || payloadValue.isNull())
        {
            publishEvent("mcu.telemetry.rejected", frame.payload, "warning");
            return;
        }

        if (payloadValue.is<const char *>())
        {
            value = payloadValue.as<const char *>();
        }
        else
        {
            serializeJson(payloadValue, value);
        }

        publishTelemetry(name, value.c_str(), unit);
        return;
    }

    if (frame.type == NIVALO_LINK_FRAME_EVENT)
    {
        const char *eventName = doc["eventName"].is<const char *>() ? doc["eventName"].as<const char *>() : NULL;
        if (eventName == NULL)
        {
            eventName = doc["name"] | "mcu.event";
        }
        const char *eventData = doc["eventData"].is<const char *>() ? doc["eventData"].as<const char *>() : NULL;
        if (eventData == NULL)
        {
            eventData = doc["data"].is<const char *>() ? doc["data"].as<const char *>() : NULL;
        }
        if (eventData == NULL)
        {
            eventData = doc["raw"] | frame.payload;
        }
        const char *severity = doc["severity"] | "info";
        publishEvent(eventName, eventData, severity);
        return;
    }

    if (frame.type == NIVALO_LINK_FRAME_DEFINITION || frame.type == NIVALO_LINK_FRAME_DEFINITIONS_BEGIN ||
        frame.type == NIVALO_LINK_FRAME_DEFINITIONS_END || frame.type == NIVALO_LINK_FRAME_COMMAND_STATUS)
    {
        // Protocol v1.1 does not advertise secondary-MCU capabilities or execution yet: the
        // "mcu" catalog source and an MCU execution journal belong to the later bridge profile.
        _log.line(NIVALO_LOG_INFO, "NivaloLink: frame 0x%02x is not reported in protocol v1.1", (unsigned)frame.type);
        return;
    }

    char eventName[48];
    snprintf(eventName, sizeof(eventName), "mcu.nivalolink.type_0x%02x", frame.type);
    publishEvent(eventName, frame.payloadLength > 0U ? frame.payload : "{}", "info");
}

void NivaloDevice::drainNivaloLink()
{
    if (_link == NULL)
    {
        return;
    }
    NivaloLinkManager &link = *_link;
    if (link.transport().isPaused())
    {
        return;
    }

    unsigned long now = millis();
    bool helloDue = link.helloPending || (now - link.lastHello) >= HelloMs;
    bool heartbeatDue = (now - link.lastHeartbeat) >= HeartbeatMs;
    bool pollDue =
        (now - link.lastPoll) >= NivaloLinkCommandPollPolicy::FallbackPollMs;
    bool dataReady = link.transport().dataReady();
    if (link.shouldDeferCommandPoll(now, dataReady))
    {
        return;
    }
    if (!heartbeatDue && now < link.backoffUntil)
    {
        return;
    }

    bool shouldDrain = dataReady || helloDue || heartbeatDue || pollDue;
    if (!shouldDrain)
    {
        return;
    }

    size_t drained = 0U;
    do
    {
        NivaloLinkReceivedFrame frame;
        bool sent;
        link.notePollStarted();
        if (helloDue)
        {
            StaticJsonDocument<160> hello;
            hello["protocol"] = "NivaloLink";
            hello["version"] = 1;
            hello["frameSize"] = NIVALO_LINK_SPI_FRAME_SIZE;
            hello["transport"] = "spi-master";
            String payload;
            serializeJson(hello, payload);
            sent = link.transport().exchange(NIVALO_LINK_FRAME_HELLO, payload.c_str(), &frame);
            if (sent)
            {
                link.helloPending = false;
                link.lastHello = now;
                helloDue = false;
            }
        }
        else if (heartbeatDue)
        {
            StaticJsonDocument<128> heartbeat;
            heartbeat["uptimeMs"] = millis();
            String payload;
            serializeJson(heartbeat, payload);
            sent = link.transport().exchange(NIVALO_LINK_FRAME_HEARTBEAT, payload.c_str(), &frame);
            link.lastHeartbeat = now;
            heartbeatDue = false;
        }
        else
        {
            sent = link.transport().poll(&frame);
        }

        link.lastPoll = now;
        if (!sent)
        {
            _log.line(NIVALO_LOG_WARNING, "NivaloLink: poll failed: %s", link.transport().lastError());
            return;
        }

        if (frame.valid)
        {
            handleNivaloLinkFrame(frame);
            if (frame.type == NIVALO_LINK_FRAME_IDLE && !link.transport().dataReady())
            {
                break;
            }
        }
        else
        {
            link.invalidFrameCount++;
            link.backoffUntil = millis() + InvalidFrameBackoffMs;

            unsigned long reportNow = millis();
            bool firstInvalidFrameReport = link.lastInvalidFrameReport == 0U;
            if (firstInvalidFrameReport || (reportNow - link.lastInvalidFrameReport) >= InvalidFrameReportMs)
            {
                char rxPrefix[25];
                char diagnosticJson[256];
                link.transport().formatLastRxPrefix(rxPrefix, sizeof(rxPrefix), 12U);
                StaticJsonDocument<256> diagnostic;
                diagnostic["error"] = link.transport().lastError();
                diagnostic["count"] = link.invalidFrameCount;
                diagnostic["dataReady"] = link.transport().dataReady();
                diagnostic["rxPrefix"] = rxPrefix;
                serializeJson(diagnostic, diagnosticJson, sizeof(diagnosticJson));

                if (publishEvent("esp32.nivalolink.frame_invalid", diagnosticJson, "warning") > 0U)
                {
                    link.lastInvalidFrameReport = reportNow;
                    link.invalidFrameCount = 0;
                }
            }
            break;
        }

        drained++;
    } while (link.transport().dataReady() && drained < DrainLimit);
}

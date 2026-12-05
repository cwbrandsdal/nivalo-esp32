#include <Arduino.h>
#include "NivaloDevice.h"
#include "NivaloWifiPower.h"

#include <ArduinoJson.h>
#include <WiFi.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>

namespace
{
static constexpr size_t UartMessageJsonCapacity = 2048;
// A connect attempt while the station is down; reported in place of the MQTT reason.
static constexpr int WifiDownReason = -100;
} // namespace

int64_t NivaloDevice::monotonicUs() const
{
    return esp_timer_get_time();
}

void NivaloDevice::onClockSample(void *context, int64_t utcUs, int64_t monotonicUs)
{
    static_cast<NivaloDevice *>(context)->_executor.onClockSample(utcUs, monotonicUs);
}


void NivaloDevice::feedWatchdog()
{
    if (_watchdogEnabled)
    {
        esp_task_wdt_reset();
    }
}

bool NivaloDevice::clockValid() const
{
    return nivaloSystemClockValid();
}

bool NivaloDevice::needsReclaim() const
{
    // After shutdown() the session is off until a start, which is not a reclaim.
    return (!_sessionReady && !_shutDown) || _executor.blocked();
}

bool NivaloDevice::nextMessageId(char output[37])
{
    uint8_t random[16];
    esp_fill_random(random, sizeof(random));
    nivaloFormatUuidV4(random, output);
    return true;
}

void NivaloDevice::loop()
{
    feedWatchdog();
    _log.service();
    _statusPixel.pulse();
    serviceConnection();
    serviceSession();
    if (!_connection.connected())
    {
        _statusPixel.set(255, 0, 0);
    }
    serviceCompletion();
    serviceReconciliation();
    processInbox();
    drainAcks();
    serviceHeartbeat();
    serviceCatalogRetry();
#if NIVALO_HAS_SECONDARY_MCU
    drainNivaloLink();
#endif
    serviceUart();
}

bool NivaloDevice::advanceConnection()
{
    // (boot, connection) never repeats: before the connection counter would wrap, a new boot
    // epoch is persisted.
    if (_epoch.connection == 0xFFFFFFFFUL)
    {
        if (_epoch.boot >= 0xFFFFFFFEUL || !_store.writeBoot(_epoch.boot + 1U))
        {
            _sessionReady = false;
            return false;
        }
        _epoch.boot++;
        _epoch.connection = 0U;
    }
    _epoch.connection++;
    return true;
}

const char *NivaloDevice::buildWill(void *context)
{
    // Built straight into the device's own envelope buffer, which nothing else touches before
    // CONNECT has been written; no heap copy can fail in between.
    NivaloDevice &device = *static_cast<NivaloDevice *>(context);
    // One reading checks the clock and stamps the envelope.
    const NivaloClockReading now = nivaloReadSystemClock();
    if (!now.valid || !device.advanceConnection())
    {
        return NULL;
    }
    device.feedWatchdog();
    char payload[128];
    char messageId[37];
    const size_t length = nivaloEndPayload(device._epoch, false, payload, sizeof(payload));
    device.nextMessageId(messageId);
    const size_t envelope = nivaloBuildEnvelope(device._deviceId.c_str(), messageId, now.utcMs, NULL, NULL, payload,
                                                length, device._envelope, sizeof(device._envelope));
    return length == 0U || envelope == 0U ? NULL : device._envelope;
}

void NivaloDevice::serviceConnection()
{
    if (!_sessionReady)
    {
        return;
    }
    // Without a valid clock the device opens no TLS/MQTT connection (section 9).
    if (!_connection.connected() && !clockValid())
    {
        reportConnection();
        return;
    }
    _connection.service(millis());
    notePowerOutcome();
    if (_connection.takeJustConnected())
    {
        // The search is over (NivaloWifiPower.h).
        nivaloWifiPower().connected();
        onConnected();
    }
    reportConnection();
}

void NivaloDevice::notePowerOutcome()
{
    const uint32_t failures = _connection.failures();
    if (failures == _powerFailuresSeen) return;
    _powerFailuresSeen = failures;
    // Only when provisioning owns the station's joins and nothing else set the power.
    if (!nivaloWifiPowerManaged()) return;
    NivaloWifiPower::Policy &power = nivaloWifiPower();
    const int reason = _connection.lastFailure();
    // Only failures with no answer at all, with the station connected, in a row: one with the station down, a
    // broker's answer (a refusal), a TLS error (an mbedTLS code: the certificate, say) or a failure on the
    // device's side ends the streak.
    if (WiFi.status() != WL_CONNECTED || (reason != MQTT_CONNECT_FAILED && reason != MQTT_CONNECTION_TIMEOUT) ||
        _connection.lastTlsError() < -1)
    {
        power.clearStreak();
        return;
    }
    const uint8_t from = power.step();
    if (!power.failed(NivaloWifiPower::ConnectFailuresPerStep)) return;
    nivaloWifiPowerApply();
    _log.line(NIVALO_LOG_WARNING, "MQTT: %u connects in a row failed in the network; transmit power %s dBm next (was %s)",
              (unsigned)NivaloWifiPower::ConnectFailuresPerStep, NivaloWifiPower::describe(power.step()),
              NivaloWifiPower::describe(from));
}

void NivaloDevice::reportConnection()
{
    // Online is reported by onConnected(), once the birth is out. Everything else prints when it
    // changes: a lost session, the first failure of each kind and reaching the longest back-off,
    // never every attempt.
    //
    // Only reads: PubSubClient::connected() stops a transport it finds lost, so it is not called
    // here; the state it and service() left (state() is a plain read) is enough. The path through
    // serviceConnection() therefore does exactly what it does without the console.
    if (!_log.enabled(NIVALO_LOG_WARNING) || _connection.client().state() == MQTT_CONNECTED)
    {
        return;
    }
    const bool wifiDown = WiFi.status() != WL_CONNECTED;
    if (_mqttOnline)
    {
        _mqttOnline = false;
        _mqttReportedFailure = 0;
        _mqttReportedAtMaximum = false;
        _mqttFailuresSeen = _connection.failures();
        _log.state(NIVALO_LOG_WARNING, "MQTT: connection lost (%s); reconnecting",
                   wifiDown ? "Wi-Fi is down" : NivaloConnection::describeState(_connection.client().state()));
        return;
    }
    if (!clockValid())
    {
        _log.state(NIVALO_LOG_INFO, "MQTT: waiting for a valid clock before connecting");
        return;
    }
    if (_connection.failures() == _mqttFailuresSeen)
    {
        return;
    }
    _mqttFailuresSeen = _connection.failures();
    const int reason = wifiDown ? WifiDownReason : _connection.lastFailure();
    const char *reasonText = wifiDown ? "Wi-Fi is down" : NivaloConnection::describeState(reason);
    if (reason != _mqttReportedFailure)
    {
        _mqttReportedFailure = reason;
        _mqttReportedAtMaximum = false;
        const long waitMs = (long)(_connection.nextAttemptAt() - (unsigned long)(uint32_t)millis());
        _log.state(NIVALO_LOG_WARNING, "MQTT: cannot connect to %s:%u (%s); retrying in %lu s", _mqttHost.c_str(),
                   (unsigned)_mqttPort, reasonText, waitMs > 0L ? ((unsigned long)waitMs + 999UL) / 1000UL : 0UL);
    }
    else if (!_mqttReportedAtMaximum && _connection.currentBackoffMs() >= NivaloReconnectPolicy::MaximumBackoffMs)
    {
        _mqttReportedAtMaximum = true;
        _log.state(NIVALO_LOG_WARNING, "MQTT: still cannot connect to %s:%u (%s); retrying about every %lu s",
                   _mqttHost.c_str(), (unsigned)_mqttPort, reasonText,
                   (unsigned long)(NivaloReconnectPolicy::MaximumBackoffMs / 1000U));
    }
}

void NivaloDevice::onConnected()
{
    _statusPixel.set(52, 204, 235);
    _heartbeatSeq = 0U;
    char payload[128];
    const size_t length = nivaloBirthPayload(_epoch, payload, sizeof(payload));
    if (length == 0U || !publishEnvelope(_topics.availability(), payload, length, NULL, &_firmware, true))
    {
        _log.line(NIVALO_LOG_WARNING, "MQTT: the birth message could not be published; reconnecting");
        // No DISCONNECT: the broker publishes the registered Will.
        _connection.drop();
        return;
    }
    _mqttOnline = true;
    _mqttReportedFailure = 0;
    _mqttReportedAtMaximum = false;
    const unsigned functions = (unsigned)_sdkRegistry.functionCount();
    const unsigned variables = (unsigned)_sdkRegistry.variableCount();
    _log.state(NIVALO_LOG_INFO, "MQTT: online as device %s (%u function%s, %u variable%s)", _deviceId.c_str(),
               functions, functions == 1U ? "" : "s", variables, variables == 1U ? "" : "s");
    (void)publishCatalog();
    _executor.republishResult();
    drainAcks();
    flushTelemetryBuffer();
    _nextHeartbeatUs = monotonicUs() + (int64_t)NivaloV11::HeartbeatIntervalMs * 1000LL;
}

void NivaloDevice::serviceHeartbeat()
{
    if (!_connection.connected() || !clockValid())
    {
        return;
    }
    const int64_t now = monotonicUs();
    if (now < _nextHeartbeatUs)
    {
        return;
    }
    // 600 +/- 30 s on the monotonic timer.
    const int64_t jitterMs = (int64_t)(esp_random() % (2U * NivaloV11::HeartbeatJitterMs + 1U)) -
                             (int64_t)NivaloV11::HeartbeatJitterMs;
    _nextHeartbeatUs = now + ((int64_t)NivaloV11::HeartbeatIntervalMs + jitterMs) * 1000LL;
    if (_heartbeatSeq >= 0xFFFFFFFEUL)
    {
        return;
    }
    _heartbeatSeq++;
    NivaloHealth health;
    health.uptimeS = (uint32_t)(now / 1000000LL);
    health.heapTotalB = ESP.getHeapSize();
    health.heapFreeB = min((uint32_t)ESP.getFreeHeap(), health.heapTotalB);
    if (WiFi.status() == WL_CONNECTED)
    {
        const int32_t rssi = WiFi.RSSI();
        health.hasRssi = rssi <= 0 && rssi >= -127;
        health.wifiRssiDbm = rssi;
    }
    health.droppedBatches = _droppedBatches;
    char payload[256];
    const size_t length = nivaloHeartbeatPayload(_epoch, _heartbeatSeq, health, payload, sizeof(payload));
    if (length > 0U)
    {
        (void)publishEnvelope(_topics.availability(), payload, length, NULL, NULL, false);
    }
    // A lost terminal ACK reaches the server with the next heartbeat, from RAM.
    _executor.republishResult();
}

void NivaloDevice::shutdown()
{
    // No SNTP sample reaches this device's executor from here on, so its deadline checks refuse,
    // and no command is taken: the session stays off until a full start registers it again.
    nivaloForgetClockSampleObserver(this);
    _sessionReady = false;
    _shutDown = true;
    bool ended = false;
    if (_connection.connected() && clockValid())
    {
        char payload[128];
        const size_t length = nivaloEndPayload(_epoch, true, payload, sizeof(payload));
        ended = length > 0U && publishEnvelope(_topics.availability(), payload, length, NULL, NULL, true);
    }
    if (ended)
    {
        // The retained end was written: DISCONNECT discards the Will (section 8.1).
        _connection.disconnect();
    }
    else
    {
        // Without the end, closing the transport lets the broker publish the prebuilt Will.
        _connection.drop();
    }
    // No session from here on, even before the next loop() pass.
    _sessionMonitor.markLost();
}

void NivaloDevice::serviceUart()
{
    while (hwAvailable() > 0)
    {
        String uartLine = _hardSerial->readStringUntil('\n');
        uartLine.trim();
        if (uartLine.length() == 0)
        {
            continue;
        }

        DynamicJsonDocument doc(UartMessageJsonCapacity);
        DeserializationError err = deserializeJson(doc, uartLine);
        if (err != DeserializationError::Ok)
        {
            _log.line(NIVALO_LOG_WARNING, "UART: JSON parse failed: %s", err.c_str());
            continue;
        }
        const String commandName = doc["command"].as<String>();
        if (commandName == "publish")
        {
            String output;
            serializeJson(doc, output);
            const char *eventName = doc["payload"]["eventName"] | "stm32.publish";
            const char *eventData = doc["payload"]["eventData"] | output.c_str();
            publishEvent(eventName, eventData);
        }
        else if (commandName == "variable" || commandName == "telemetry")
        {
            JsonVariant payload = doc["payload"];
            JsonVariant payloadValue = payload["value"];
            const char *name = payload["name"] | "";
            if (strlen(name) == 0)
            {
                name = payload["variable"] | "";
            }
            const char *unit = payload["unit"] | "";
            String value;
            if (strlen(name) == 0 || payloadValue.isNull())
            {
                _log.line(NIVALO_LOG_WARNING, "UART: telemetry rejected: name or value missing");
                continue;
            }
            if (payloadValue.is<const char *>())
            {
                value = payloadValue.as<const char *>();
            }
            else
            {
                serializeJson(payloadValue, value);
            }
            publishTelemetry(name, value.c_str(), strlen(unit) == 0 ? NULL : unit);
        }
        else
        {
            // Secondary MCU definitions are not reported in protocol v1.1 (source "mcu" is reserved
            // for the later bridge profile).
            _log.line(NIVALO_LOG_WARNING, "UART: unhandled command: %s", commandName.substring(0, 48).c_str());
        }
    }
}

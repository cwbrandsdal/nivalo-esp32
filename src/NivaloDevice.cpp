#include <Arduino.h>
#include "NivaloDevice.h"
#include "NivaloSdkCommit.h"
#include "NivaloStation.h"
#include "NivaloWifiPower.h"
#include "NivaloMemory.h"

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
// A TLS connection that failed for want of memory (nivaloTlsShortOfMemory()).
static constexpr int MemoryShortReason = -101;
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
    serviceSettings();
    processWelcome();
    // Before the poll, so a sleep poll it asks for goes in this pass (section 8.5).
    serviceSleep();
    if (sleepDue())
    {
        // From the decision on, the pass sends no poll, heartbeat or batch and offers no operation (section 8.5): the
        // device used directly sleeps now, the starter API's service once it has delivered the sketch's messages.
        if (!_sleepExternal)
        {
            sleepNow();
        }
        return;
    }
    servicePoll();
    serviceTrial();
    serviceCompletion();
    serviceReconciliation();
    processInbox();
    drainAcks();
    // An update's download, once its acceptance is out (NivaloOtaDownload.h).
    serviceDownload();
    serviceHeartbeat();
    serviceCatalogRetry();
#if NIVALO_HAS_SECONDARY_MCU
    drainNivaloLink();
#endif
    serviceUart();
    // Stored readings last, after everything live (section 19.2 step 5).
    serviceStored();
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
    char payload[NivaloEndPayloadCapacity];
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
    // At every disconnect seen, also one no reconnect follows yet (connectionEnded()).
    if (!_connection.connected())
    {
        connectionEnded();
    }
    // Without a valid clock the device opens no TLS/MQTT connection (section 9).
    if (!_connection.connected() && !clockValid())
    {
        reportConnection();
        return;
    }
    // Without an address on the station nothing is tried: the name lookup alone would block this task for about 14 s.
    const uint32_t nowMs = millis();
    const bool stationUp = nivaloStationUp();
    if (consoleHoldsTry(nowMs, stationUp))
    {
        return;
    }
    _connection.service(nowMs, stationUp);
    if (!_connection.connected())
    {
        connectionEnded();
    }
    notePowerOutcome();
    if (_connection.takeJustConnected())
    {
        // The search is over (NivaloWifiPower.h).
        nivaloWifiPower().connected();
        onConnected();
    }
    reportConnection();
}

// A try can hold this task for seconds: while one is due and the console still has lines (the last try's, say), it
// waits for them, a second at most, while the passes write them. A port that took none through a whole hold, as
// one nobody reads, isn't waited for again until it takes a line. On trial nothing waits: the trial's minutes run.
bool NivaloDevice::consoleHoldsTry(uint32_t nowMs, bool stationUp)
{
    if (_trialGuard.active())
    {
        _consoleHolding = false;
        return false;
    }
    const uint32_t written = nivaloConsoleWritten();
    if (_consoleUnread && written == _consoleWrittenMark)
    {
        return false;
    }
    _consoleUnread = false;
    if (!nivaloConsoleWaiting() || !_connection.attemptDue(nowMs, stationUp))
    {
        _consoleHolding = false;
        return false;
    }
    if (!_consoleHolding)
    {
        _consoleHolding = true;
        _consoleHoldSinceMs = nowMs;
        _consoleWrittenMark = written;
        return true;
    }
    if (nowMs - _consoleHoldSinceMs < ConsoleHoldMs)
    {
        return true;
    }
    _consoleHolding = false;
    _consoleUnread = written == _consoleWrittenMark;
    return false;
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
    // From ERROR on: the memory line is an error; state() leaves out every line below the level.
    if (!_log.enabled(NIVALO_LOG_ERROR) || _connection.client().state() == MQTT_CONNECTED)
    {
        return;
    }
    const bool wifiDown = !nivaloStationUp();
    // Ended for an update's download: neither lost nor reconnecting until the download is over.
    if (_connection.held())
    {
        _mqttOnline = false;
        _mqttFailuresSeen = _connection.failures();
        return;
    }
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
    const bool memoryShort = !wifiDown && _connection.lastFailedForMemory();
    const int reason = wifiDown ? WifiDownReason : memoryShort ? MemoryShortReason : _connection.lastFailure();
    const char *reasonText = wifiDown      ? "Wi-Fi is down"
                             : memoryShort ? "not enough free memory"
                                           : NivaloConnection::describeState(reason);
    if (reason != _mqttReportedFailure)
    {
        _mqttReportedFailure = reason;
        _mqttReportedAtMaximum = false;
        const long waitMs = (long)(_connection.nextAttemptAt() - (unsigned long)(uint32_t)millis());
        const unsigned long waitS = waitMs > 0L ? ((unsigned long)waitMs + 999UL) / 1000UL : 0UL;
        if (memoryShort)
        {
            char shortage[160];
            nivaloDescribeMemoryShortage(shortage, sizeof(shortage), "connect", _connection.freeBeforeLastTry());
            _log.state(NIVALO_LOG_ERROR, "MQTT: %s; retrying in %lu s", shortage, waitS);
        }
        else
        {
            _log.state(NIVALO_LOG_WARNING, "MQTT: cannot connect to %s:%u (%s); retrying in %lu s", _mqttHost.c_str(),
                       (unsigned)_mqttPort, reasonText, waitS);
        }
    }
    else if (!_mqttReportedAtMaximum && _connection.currentBackoffMs() >= NivaloReconnectPolicy::MaximumBackoffMs)
    {
        _mqttReportedAtMaximum = true;
        _log.state(NIVALO_LOG_WARNING, "MQTT: still cannot connect to %s:%u (%s); retrying about every %lu s",
                   _mqttHost.c_str(), (unsigned)_mqttPort, reasonText,
                   (unsigned long)(NivaloReconnectPolicy::MaximumBackoffMs / 1000U));
    }
}

void NivaloDevice::prepareBirth()
{
    // Fixed for the connection: each repeat before its first welcome is this birth, byte for byte
    // (section 18.2), so it names the journal's highWater and the crash as they are now.
    _birthX = NivaloBirthExtension();
    _birthX.features = offeredFeatures();
    // On trial for this update (section 11.5 step 4); left out otherwise.
    _birthX.trial = _executor.trialSeq();
    // Left out when the journal can't be read (section 3).
    _birthX.hasCmd = !_executor.blocked();
    _birthX.cmd = _executor.journal().highWater;
    _birthX.reset = _resetReason;
    _birthX.sdk = NIVALO_LIBRARY_VERSION;
    _birthX.commit = nivaloSdkCommit();
    _birthX.image = _imageSha256[0] != '\0' ? _imageSha256 : NULL;
    _birthX.flash = _flashFamily;
    if (_hasCrash)
    {
        _birthCrash = _crash;
        _birthX.crash = &_birthCrash;
    }
    nextMessageId(_birthMessageId);
    const NivaloClockReading now = nivaloReadSystemClock();
    _birthSentAtMs = now.valid ? now.utcMs : 0;
}

bool NivaloDevice::publishBirth()
{
    char payload[128];
    const size_t length = nivaloBirthPayload(_epoch, payload, sizeof(payload));
    NivaloEnvelopeExtras extras;
    extras.x = SpeaksV12 ? &_birthX : NULL;
    return length > 0U && _birthSentAtMs > 0 &&
           publishFixedEnvelope(_topics.availability(), _birthMessageId, _birthSentAtMs, payload, length, &_firmware,
                                extras, NivaloV11::MaxUplinkBytes, true);
}

bool NivaloDevice::publishPoll()
{
    // With settings and the spool it takes up to NivaloPollPayloadCapacity, about 1.8 KB: built in the device's
    // payload buffer, never on the stack. Its repeats are the same bytes, as the settings it reports don't change
    // while it is open (takesSettings(), serviceSettings()).
    static_assert(sizeof(_payload) >= NivaloPollPayloadCapacity, "the largest poll fits the payload buffer");
    const size_t length = nivaloPollPayload(_poll, _payload, sizeof(_payload));
    NivaloEnvelopeExtras extras;
    const NivaloEpoch session = _poller.epoch();
    extras.session = &session;
    return length > 0U && publishFixedEnvelope(_topics.xUp(), _pollMessageId, _pollSentAtMs, _payload, length, NULL,
                                               extras, NivaloV11::MaxXUpBytes, false);
}

void NivaloDevice::servicePoll()
{
    if (!_poller.active() || !_connection.connected())
    {
        return;
    }
    const int64_t nowMs = monotonicUs() / 1000LL;
    switch (_poller.due(nowMs))
    {
    case NivaloPoller::SEND_NEW:
    {
        // A new poll needs an honest sentAt; its repeats keep that one.
        const NivaloClockReading now = nivaloReadSystemClock();
        if (!now.valid)
        {
            return;
        }
        _poll = NivaloPoll();
        _poll.q = _poller.nextQ();
        // A device that offers settings and has a catalog revision reports them in every poll (section 20.3), once
        // the sketch has this start's values.
        _poll.settings = _settings != NULL && _catalogReady && _settings->reportable() ? _settings : NULL;
        _pollWithoutSettings = _settings != NULL && _poll.settings == NULL;
        // Once its stream exists, a device with store puts its spool in every poll (19.2 step 8).
        {
            const NivaloLogSpool spool = _spool.spool();
            if (spool.exists && (_birthX.features & NIVALO_FEATURE_STORE) != 0U)
            {
                _poll.hasSpool = true;
                memcpy(_poll.spoolStream, spool.stream, sizeof(_poll.spoolStream));
                _poll.spoolErased = spool.erased;
                _poll.spoolTotal = spool.total;
            }
        }
        // The sleep it asks for, if NivaloSleep asked for this poll (section 8.5).
        _poll.backByMs = _sleep.pollBackByMs();
        nextMessageId(_pollMessageId);
        _pollSentAtMs = now.utcMs;
        const bool sent = publishPoll();
        _poller.opened(nowMs);
        if (_poll.backByMs != 0)
        {
            // The sleep poll's 15 s count from the first send the socket took (section 8.5 item 4), read after it.
            _sleep.polled(_poll.q, monotonicUs() / 1000LL, sent);
            _sleepPolledMs = nowMs;
        }
        break;
    }
    case NivaloPoller::REPEAT_WITH_BIRTH:
        // Until the connection's first welcome a lost birth would never be noticed: it goes again first. So does
        // the x/down subscription, in case the broker refused it (subscribing again is harmless).
        (void)_connection.subscribeXDown();
        (void)publishBirth();
        if (publishPoll()) _sleep.sent(monotonicUs() / 1000LL);
        _poller.repeated(nowMs);
        break;
    case NivaloPoller::REPEAT:
        if (publishPoll()) _sleep.sent(monotonicUs() / 1000LL);
        _poller.repeated(nowMs);
        break;
    case NivaloPoller::RECONNECT:
        // q is spent: a new connection numbers its polls from 1 (section 18.2 step 6).
        _poller.stop();
        _connection.drop();
        break;
    case NivaloPoller::NOTHING:
        break;
    }
}

void NivaloDevice::processWelcome()
{
    if (!_welcomeInboxFull)
    {
        return;
    }
    _welcomeInboxFull = false;
    // Only a welcome of this connection's session for its open poll counts (section 18.2 step 2).
    if (!_connection.connected() || !_poller.take(_welcomeInbox))
    {
        return;
    }
    const int64_t nowMs = monotonicUs() / 1000LL;
    _sleep.welcomed(_welcomeInbox, nowMs);
    if (_sleep.granted())
    {
        // The board goes (section 8.5): no snapshot of the variables after this welcome, no catalog; the server has
        // stored the kept crash all the same.
        _sleepGrantedMs = nowMs;
        if (_hasCrash && strcmp(_welcomeInbox.crash, _crash.id) == 0 && _store.clearCrash())
        {
            _hasCrash = false;
        }
        return;
    }
    _welcomes++;
    if (_connectionFirstWelcome == 0U)
    {
        _connectionFirstWelcome = _welcomes;
        _connectionWelcomedAtMs = nowMs;
        _firstWelcomePass = true;
        if (_sleepWelcomedMs < 0)
        {
            _sleepWelcomedMs = nowMs;
        }
    }
    _trialGuard.welcomed();
    if (_welcomes == 1U || _poller.q() == 1U)
    {
        _log.line(NIVALO_LOG_INFO, "MQTT: welcomed by Nivalo (poll %lu)", (unsigned long)_poller.q());
    }
    // The server has stored the kept crash: no later birth carries it.
    if (_hasCrash && strcmp(_welcomeInbox.crash, _crash.id) == 0 && _store.clearCrash())
    {
        _hasCrash = false;
    }
    if (_welcomeInbox.sendDefinitions)
    {
        // The whole catalog, then the next poll (publishCatalog() asks for it once the refresh is out).
        _pollAfterCatalog = true;
        (void)publishCatalog();
    }
    publishVariablesAfterWelcome();
}

uint8_t NivaloDevice::offeredFeatures() const
{
    return (uint8_t)(_offeredFeatures | (_spool.offered() ? NIVALO_FEATURE_STORE : 0U));
}

void NivaloDevice::saySpool(void *context, const char *line)
{
    static_cast<NivaloDevice *>(context)->_log.line(strncmp(line, "readings: kept", 14) == 0 ? NIVALO_LOG_INFO : NIVALO_LOG_WARNING,
                                                    "%s", line);
}

void NivaloDevice::keepReadings(const char *identity)
{
    if (!SpeaksV12)
    {
        return;
    }
    if (identity != NULL)
    {
        _spool.begin(identity, &NivaloDevice::saySpool, this);
    }
    const NivaloClockReading now = nivaloReadSystemClock();
    _spool.service(now.valid, now.utcMs, monotonicUs() / 1000LL);
    noteNetworkTime(now);
}

// Stored readings (section 19.2): the batch on the way only after a welcome of this connection agreed store, and
// while no live message waits.
void NivaloDevice::serviceStored()
{
    if (!SpeaksV12)
    {
        return;
    }
    const NivaloClockReading now = nivaloReadSystemClock();
    const int64_t nowMs = monotonicUs() / 1000LL;
    processSaved();
    NivaloStoredSchedule &schedule = _spool.schedule();
    if (!_connection.connected() || !_poller.welcomed() || (_poller.features() & NIVALO_FEATURE_STORE) == 0U)
    {
        schedule.stop();
        return;
    }
    if (!schedule.active())
    {
        schedule.start();
    }
    // Live messages first: the sketch's readings, acknowledgements and buffered telemetry.
    const bool liveWaiting = _liveWaiting || _acks.count() > 0U || _telemetryBufferCount > 0U;
    NivaloLogBatch batch;
    switch (schedule.due(nowMs, liveWaiting))
    {
    case NivaloStoredSchedule::SEND_NEW:
        // A new envelope (messageId, sentAt, session) around the batch on the way.
        if (!now.valid || !_spool.batch(&batch, now.utcMs))
        {
            // Nothing can go now (nothing waits, the clock, memory): looked at again a second later.
            schedule.waited(nowMs);
            return;
        }
        nextMessageId(_storedMessageId);
        _storedSentAtMs = now.utcMs;
        (void)publishStored(batch.length);
        schedule.sent(nowMs);
        break;
    case NivaloStoredSchedule::REPEAT:
        if (_spool.batch(&batch, now.valid ? now.utcMs : INT64_MIN))
        {
            (void)publishStored(batch.length);
        }
        schedule.repeated(nowMs);
        break;
    case NivaloStoredSchedule::NOTHING:
        break;
    }
}

bool NivaloDevice::publishStored(size_t length)
{
    NivaloEnvelopeExtras extras;
    const NivaloEpoch session = _poller.epoch();
    extras.session = &session;
    return length > 0U && publishFixedEnvelope(_topics.xStored(), _storedMessageId, _storedSentAtMs, _spool.body(),
                                               length, NULL, extras, NivaloV11::MaxUplinkBytes, false);
}

// A receipt counts only in the present connection, once its welcome agreed store (19.2 step 6).
void NivaloDevice::processSaved()
{
    if (!_savedInboxFull)
    {
        return;
    }
    _savedInboxFull = false;
    if (!_connection.connected() || !_poller.welcomed() || (_poller.features() & NIVALO_FEATURE_STORE) == 0U ||
        _savedInbox.session != _poller.epoch())
    {
        return;
    }
    switch (_spool.receipt(_savedInbox.savedStream, _savedInbox.savedThrough))
    {
    case NIVALO_LOG_RECEIPT_ERASED:
        _spool.schedule().erased();
        break;
    case NIVALO_LOG_RECEIPT_POLL:
        // The server knows less than the device erased (18.4): it polls at once.
        _poller.ask();
        break;
    default:
        break;
    }
}

void NivaloDevice::publishVariablesAfterWelcome()
{
    // Section 12.6: the present value of every variable, so a control's position is fresh. The starter
    // API's variables are read on the sketch's task (welcomes(), NivaloReporter); these are the ones
    // registered here with a reference.
    for (size_t i = 0U; i < _sdkRegistry.variableCount(); i++)
    {
        if (_sdkRegistry.variableAt(i).reference != NULL)
        {
            (void)publishVariables();
            return;
        }
    }
}

bool NivaloDevice::takesSettings(const NivaloEpoch &session)
{
    // Only in a welcomed present connection with settings agreed: that welcome's session and features (section 20.4
    // step 1). Not while a poll is open: its repeats are the same bytes, so the settings it reports stay as they are
    // until its answer, and a set the server still wants comes again after it.
    return _settings != NULL && _catalogReady && _connection.connected() && _poller.welcomed() &&
           session == _poller.epoch() && (_poller.features() & NIVALO_FEATURE_SETTINGS) != 0U && !_poller.open();
}

void NivaloDevice::receiveSettings(const NivaloSettingsSet &set)
{
    if (!takesSettings(set.session))
    {
        return;
    }
    // Checked here, in the MQTT callback, while its names and texts are in PubSubClient's buffer; one to take is
    // written on the next pass (serviceSettings()).
    const NivaloSettingsOutcome outcome = _settings->check(set);
    if (outcome == NIVALO_SETTINGS_POLL || outcome == NIVALO_SETTINGS_REFUSED)
    {
        _poller.ask();
    }
    if (outcome == NIVALO_SETTINGS_REFUSED)
    {
        char line[160];
        _settings->describe(line, sizeof(line));
        _log.line(NIVALO_LOG_WARNING, "settings: %s; the values stay as they were", line);
    }
}

void NivaloDevice::serviceSettings()
{
    if (_settings == NULL)
    {
        return;
    }
    char line[160];
    // Written, the set waits for the sketch's next pass; refused, the device polls (section 20.4 step 3).
    if (_settings->write() == NIVALO_SETTINGS_REFUSED)
    {
        _poller.ask();
        _settings->describe(line, sizeof(line));
        _log.line(NIVALO_LOG_WARNING, "settings: %s; the values stay as they were", line);
    }
    // Once the sketch has it, the device polls; an open poll's repeats stay the same bytes, so not before its answer.
    if (_poller.active() && _poller.open())
    {
        return;
    }
    if (_settings->taken())
    {
        _poller.ask();
        _settings->describe(line, sizeof(line));
        _log.line(NIVALO_LOG_INFO, "settings: took %s", line);
    }
    // A poll went without settings (the catalog wasn't stored, or the sketch hadn't this start's values): the next
    // one has them (section 20.3).
    if (_pollWithoutSettings && _catalogReady && _settings->reportable())
    {
        _pollWithoutSettings = false;
        _poller.ask();
    }
}

void NivaloDevice::onConnected()
{
    _statusPixel.set(52, 204, 235);
    _heartbeatSeq = 0U;
    // A refusal is reported only in the connection that refused (section 20.3).
    if (_settings != NULL)
    {
        _settings->connected();
    }
    _pollWithoutSettings = false;
    prepareBirth();
    if (!publishBirth())
    {
        _log.line(NIVALO_LOG_WARNING, "MQTT: the birth message could not be published; reconnecting");
        // No DISCONNECT: the broker publishes the registered Will.
        _connection.drop();
        return;
    }
    _mqttOnline = true;
    _mqttReportedFailure = 0;
    _mqttReportedAtMaximum = false;
    if (_sleepOnlineMs < 0)
    {
        _sleepOnlineMs = monotonicUs() / 1000LL;
    }
    // The birth is out: a new connection for the trial, whose check is asked again (section 11.5 step 5).
    if (_trialGuard.active())
    {
        _trialGuard.connected(monotonicUs() / 1000LL);
    }
    const unsigned functions = (unsigned)_sdkRegistry.functionCount();
    const unsigned variables = (unsigned)_sdkRegistry.variableCount();
    _log.state(NIVALO_LOG_INFO, "MQTT: online as device %s (%u function%s, %u variable%s)", _deviceId.c_str(),
               functions, functions == 1U ? "" : "s", variables, variables == 1U ? "" : "s");
    warnUpdateMemory();
    _pollAfterCatalog = false;
    (void)publishCatalog();
    if (SpeaksV12)
    {
        // Birth, refresh, then the connection's first poll (sections 8.1, 18.2).
        _welcomeInboxFull = false;
        _poller.start(_epoch, _birthX.features);
        servicePoll();
    }
    _executor.republishResult();
    drainAcks();
    flushTelemetryBuffer();
    _nextHeartbeatUs = monotonicUs() + (int64_t)NivaloV11::HeartbeatIntervalMs * 1000LL;
}

// An update's download needs about NivaloUpdateExtraBytes more than the connection (NivaloMemory.h): a sketch that
// left less than NivaloUpdateWarnBytes free at the lowest connects, and may then fail every update for want of memory,
// which only USB mends. Said once, after the first connection of a start (the lowest since the start is that
// connection's, or lower), and only on a board that takes updates (a product identity and an update slot). Not with
// PSRAM, where TLS takes its large buffers.
void NivaloDevice::warnUpdateMemory()
{
    if (_updateMemoryChecked)
    {
        return;
    }
    _updateMemoryChecked = true;
    if (_firmware.firmwareProductId == NULL || _ota.maxImageBytes == 0U || nivaloMemoryHasPsram())
    {
        return;
    }
    const uint32_t lowest = nivaloMemory().lowestBytes;
    if (lowest >= NivaloUpdateWarnBytes)
    {
        return;
    }
    const uint32_t tenths = (lowest * 10U + 512U) / 1024U;
    _log.line(NIVALO_LOG_WARNING,
              "memory: only %lu.%lu KB stayed free while connecting; an update over the air needs about %lu KB more, so "
              "this sketch may have to be updated over USB. Your sketch and its libraries must use less",
              (unsigned long)(tenths / 10U), (unsigned long)(tenths % 10U),
              (unsigned long)(NivaloUpdateExtraBytes / 1024U));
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
    const NivaloMemory memory = nivaloMemory();
    health.heapTotalB = memory.totalBytes;
    health.heapFreeB = memory.freeBytes;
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

void NivaloDevice::shutdown(int64_t backByMs)
{
    // A planned restart (an update, going back, new credentials) or a sleep: the readings queued for flash and the
    // open gap's count go there first (section 19.2), or they would go with the RAM.
    settleReadings();
    // No SNTP sample reaches this device's executor from here on, so its deadline checks refuse,
    // and no command is taken: the session stays off until a full start registers it again.
    nivaloForgetClockSampleObserver(this);
    _sessionReady = false;
    _shutDown = true;
    _poller.stop();
    bool ended = false;
    if (_connection.connected() && clockValid())
    {
        char payload[NivaloEndPayloadCapacity];
        const size_t length = nivaloEndPayload(_epoch, true, payload, sizeof(payload), backByMs);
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

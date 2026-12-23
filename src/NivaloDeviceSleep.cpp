#include "NivaloDevice.h"

// Sleep (protocol v1.2, section 8.5): NivaloSleep decides; this hands it what the device knows, carries out what it
// decided, and says it on the console. The sleep itself is a deep sleep with a timer and nothing else: wake sources
// the sketch set stay as they are, and the program starts over at the wake.

#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
#include <WiFi.h>
#include <esp_sleep.h>
#endif

#if defined(NIVALO_VIRTUAL_BOARD)
void (*NivaloDevice::sleepTestHook)(int64_t timerMs, bool withEnd) = NULL;
#endif

namespace
{
// The virtual board has no deep sleep, so it doesn't sleep; a host test runs its path all the same.
bool boardSleeps()
{
#if defined(NIVALO_VIRTUAL_BOARD)
    return NivaloDevice::sleepTestHook != NULL;
#else
    return true;
#endif
}

// The console's milliseconds: "-" for a step that didn't happen in this start.
void formatMs(int64_t ms, char *output, size_t capacity)
{
    if (ms < 0)
    {
        snprintf(output, capacity, "-");
    }
    else
    {
        snprintf(output, capacity, "%ld", (long)ms);
    }
}
} // namespace

void NivaloDevice::sleepFor(uint32_t seconds)
{
    if (!boardSleeps())
    {
        if (seconds != 0U && !_sleepSaidVirtual)
        {
            _sleepSaidVirtual = true;
            _log.line(NIVALO_LOG_INFO, "sleep: the virtual board doesn't sleep; the program goes on");
        }
        return;
    }
    const uint32_t asked = seconds;
    const uint32_t before = _sleep.requestedSeconds();
    const NivaloSleep::Limited limited = _sleep.request(seconds, monotonicUs() / 1000LL);
    if (limited != NivaloSleep::AS_ASKED && _sleep.requestedSeconds() != before)
    {
        _log.line(NIVALO_LOG_WARNING, "sleep: %lu s is %s; sleeping %lu s instead", (unsigned long)asked,
                  limited == NivaloSleep::RAISED ? "below the shortest sleep (5 s)" : "above the longest (7 days)",
                  (unsigned long)_sleep.requestedSeconds());
    }
}

void NivaloDevice::sleepContext(const NivaloSleepContext &context)
{
    _sleepExternal = true;
    _sleepContext = context;
    if (!_sleep.begun())
    {
        _sleep.begin(monotonicUs() / 1000LL);
    }
}

void NivaloDevice::connectionEnded()
{
    // What the connection agreed and asked ends with it (section 18.2), and so does what it showed a trial (11.5
    // step 5) and its sleep poll (8.5).
    _poller.stop();
    _trialGuard.disconnected();
    _sleep.connectionEnded();
    _connectionFirstWelcome = 0U;
    _connectionWelcomedAtMs = -1;
}

void NivaloDevice::settleReadings()
{
    const NivaloClockReading now = nivaloReadSystemClock();
    _spool.settle(now.valid, now.utcMs, monotonicUs() / 1000LL);
}

void NivaloDevice::serviceSleep()
{
    if (!boardSleeps() || !_sleep.begun() || _sleepGo != NivaloSleep::STAY)
    {
        return;
    }
    NivaloSleepFacts facts;
    facts.nowMs = monotonicUs() / 1000LL;
    // The device used directly has no setup of its own: its start is its claim.
    facts.claimed = _sleepExternal ? _sleepContext.claimed : _sessionReady;
    facts.setupOpen = _sleepExternal && _sleepContext.setupOpen;
    facts.outageAccessPointJoined = _sleepExternal && _sleepContext.outageAccessPointJoined;
    const NivaloClockReading clock = nivaloReadSystemClock();
    facts.clockValid = clock.valid;
    facts.utcMs = clock.utcMs;
    facts.connected = _sessionReady && _connection.connected();
    facts.welcomed = facts.connected && _poller.welcomed();
    facts.sleepAgreed = facts.welcomed && (_poller.features() & NIVALO_FEATURE_SLEEP) != 0U;
    facts.pollOpen = _poller.open();
    facts.busy = _sessionReady && _executor.busy();
    facts.resultUnsent = _acks.count() > 0U;
    // A set on its way to the sketch (section 20.4): written, copied by the sketch and reported first. At most the
    // minute of every wait: a set not reported then comes again at the next wake.
    facts.writingSet = _settings != NULL && _settings->settling();
    // Stored readings (19.2): the batch on the way waits for its receipt, and what is stored goes batch after batch
    // while receipts come, for at most a minute after this connection's first welcome; the rest waits in flash for
    // the next start.
    NivaloStoredSchedule &stored = _spool.schedule();
    const bool storedGoing = stored.active() && (stored.onTheWay() || _spool.pending()) && _connectionWelcomedAtMs >= 0 &&
                             facts.nowMs - _connectionWelcomedAtMs < StoredDrainMs;
    facts.readingsUnsent =
        _telemetryBufferCount > 0U || storedGoing || (_sleepExternal && _sleepContext.readingsHeld);
    facts.onTrial = _trialGuard.active();
    switch (_sleep.decide(facts))
    {
    case NivaloSleep::POLL:
        // The next new poll carries backBy (servicePoll()).
        _poller.ask();
        break;
    case NivaloSleep::RECONNECT:
        // The granted connection gets no more answers (8.5 item 5): the board goes on in a new one.
        _log.line(NIVALO_LOG_INFO, "sleep: not now (%s); going on in a new connection",
                  _sleep.requestedSeconds() == 0U ? "the sketch took it back" : "something came, or backBy is here");
        connectionEnded();
        _connection.drop();
        break;
    case NivaloSleep::END_AND_SLEEP:
        _sleepGo = NivaloSleep::END_AND_SLEEP;
        break;
    case NivaloSleep::SLEEP_SILENT:
        _sleepGo = NivaloSleep::SLEEP_SILENT;
        break;
    case NivaloSleep::STAY:
        break;
    }
}

void NivaloDevice::sleepNow()
{
    const NivaloSleep::Action action = _sleepGo;
    _sleepGo = NivaloSleep::STAY;
    if (action == NivaloSleep::STAY)
    {
        return;
    }
    const int64_t timerMs = _sleep.timerMs();
    const int64_t backBy = _sleep.endBackByMs();
    const bool withEnd = action == NivaloSleep::END_AND_SLEEP && _sessionReady && _connection.connected();
    if (withEnd)
    {
        // What came after the poll goes before the end: buffered readings and results not yet published.
        flushTelemetryBuffer();
        drainAcks();
    }
    // What waits for flash goes there now: the readings queued (offered offline, the starter API's from the sketch's
    // task) and the open gap's count (section 19.2). shutdown() does it too; without a session it isn't called.
    settleReadings();
    char wifi[24];
    char time[24];
    char online[24];
    char welcomed[24];
    char polled[24];
    char granted[24];
    formatMs(_sleepExternal ? _sleepContext.wifiJoinedMs : -1, wifi, sizeof(wifi));
    formatMs(_sleepExternal ? _sleepContext.timeValidMs : -1, time, sizeof(time));
    formatMs(_sleepOnlineMs, online, sizeof(online));
    formatMs(_sleepWelcomedMs, welcomed, sizeof(welcomed));
    formatMs(_sleepPolledMs, polled, sizeof(polled));
    formatMs(_sleepGrantedMs, granted, sizeof(granted));
    char backByText[NivaloV11::UtcCapacity] = "-";
    if (backBy != 0)
    {
        (void)nivaloFormatUtc(backBy, backByText, sizeof(backByText));
    }
    char atText[NivaloV11::UtcCapacity] = "-";
    const NivaloClockReading now = nivaloReadSystemClock();
    if (now.valid)
    {
        (void)nivaloFormatUtc(now.utcMs, atText, sizeof(atText));
    }
    // The bench's marks, in ms since this start: what the path from wake to sleep took; and when the sleep began,
    // which with the next start's time measures the slow clock.
    _log.line(NIVALO_LOG_INFO,
              "sleep: awake %ld ms (Wi-Fi %s, time %s, online %s, welcome %s, sleep poll %s, granted %s); sleeping "
              "%ld.%03ld s from %s, %s, back by %s",
              (long)(monotonicUs() / 1000LL), wifi, time, online, welcomed, polled, granted, (long)(timerMs / 1000LL),
              (long)(timerMs % 1000LL), atText,
              action == NivaloSleep::SLEEP_SILENT ? "without a connection"
              : backBy != 0                       ? "granted"
                                                  : "with a plain end",
              backByText);
    if (_sessionReady)
    {
        // The retained end (with backBy when granted) and DISCONNECT; without a connection nothing is sent.
        shutdown(withEnd ? backBy : 0);
    }
    _log.service();
#if defined(NIVALO_VIRTUAL_BOARD)
    if (sleepTestHook != NULL)
    {
        sleepTestHook(timerMs, withEnd);
    }
#elif defined(ESP_PLATFORM)
    if (withEnd)
    {
        // The end and the DISCONNECT are in the TCP stack: a moment for them to leave before the radio goes off.
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    Serial.flush();
    (void)WiFi.disconnect(true, false);
    (void)esp_sleep_enable_timer_wakeup((uint64_t)timerMs * 1000ULL);
    esp_deep_sleep_start();
#endif
}

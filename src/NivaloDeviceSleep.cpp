#include "NivaloDevice.h"

// Sleep (protocol v1.2, section 8.5): NivaloSleep decides; this hands it what the device knows, carries out what it
// decided, and says it on the console. The sleep itself is a deep sleep with a timer and nothing else: wake sources
// the sketch set stay as they are, and the program starts over at the wake.

#include <atomic>
#include <string.h>

#include "NivaloKeptClock.h"
#include "NivaloSerialPorts.h"
#include "NivaloStation.h"

#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
#include <WiFi.h>
#include <esp_app_desc.h>
#include <esp_attr.h>
#include <esp_private/esp_clk.h>
#include <esp_sleep.h>
#include <esp_system.h>
#endif

#if defined(NIVALO_VIRTUAL_BOARD)
void (*NivaloDevice::sleepTestHook)(int64_t timerMs, bool withEnd) = NULL;
#endif

namespace
{
// A sleep was asked for in this start (any task).
std::atomic<bool> sleepAsked{false};
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
// Written right before the SDK's own deep sleep; RTC memory keeps it through the sleep, not through a power cut.
const uint32_t SleptMagic = 0x4E534C50UL;
RTC_DATA_ATTR uint32_t sleptBySdk = 0U;

// The clock kept through the SDK's own sleep (NivaloKeptClock.h). RTC memory's record is taken before setup(), so a
// sleep of the sketch's own, even one before Nivalo.begin(), finds none at its wake.
RTC_DATA_ATTR NivaloKeptClockRecord keptClockMemory = {};
NivaloKeptClockRecord keptClockAtStart = {};
struct KeptClockTake
{
    KeptClockTake() { keptClockAtStart = NivaloKeptClock::takeFrom(keptClockMemory); }
} keptClockTake;

// The wakes in a row without a Wi-Fi join (NivaloSleep.h), beside the kept clock and taken the same way: once, before
// setup(), so a sleep of the sketch's own finds none.
RTC_DATA_ATTR NivaloWifiMisses wifiMissesMemory = {};
NivaloWifiMisses wifiMissesAtStart = {};
struct WifiMissesTake
{
    WifiMissesTake()
    {
        wifiMissesAtStart = wifiMissesMemory;
        wifiMissesMemory = NivaloWifiMisses();
    }
} wifiMissesTake;

void firmwareId(uint8_t firmware[8])
{
    memcpy(firmware, esp_app_get_description()->app_elf_sha256, 8U);
}

// Taken once, at the first use in this start.
NivaloKeptClock &keptClock()
{
    static NivaloKeptClock clock = [] {
        NivaloKeptClock taken;
        uint8_t firmware[8];
        firmwareId(firmware);
        taken.take(keptClockAtStart, esp_reset_reason() == ESP_RST_DEEPSLEEP, firmware);
        return taken;
    }();
    return clock;
}

// "7 h 45 min", "12 min 5 s", "40 s".
void formatDuration(int64_t ms, char *output, size_t capacity)
{
    const long seconds = (long)(ms / 1000LL);
    if (seconds >= 3600L)
    {
        snprintf(output, capacity, "%ld h %ld min", seconds / 3600L, (seconds % 3600L) / 60L);
    }
    else if (seconds >= 60L)
    {
        snprintf(output, capacity, "%ld min %ld s", seconds / 60L, seconds % 60L);
    }
    else
    {
        snprintf(output, capacity, "%ld s", seconds);
    }
}
#endif

// "1st", "2nd", "3rd", "4th", "11th", "21st".
const char *ordinalSuffix(unsigned long n)
{
    if (n % 100UL >= 11UL && n % 100UL <= 13UL) return "th";
    return n % 10UL == 1UL ? "st" : n % 10UL == 2UL ? "nd" : n % 10UL == 3UL ? "rd" : "th";
}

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

// The wake timer, before the end goes out: false when the chip refuses it (the board then stays).
bool armWakeTimer(int64_t timerMs)
{
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    return timerMs > 0 && esp_sleep_enable_timer_wakeup((uint64_t)timerMs * 1000ULL) == ESP_OK;
#else
    return timerMs > 0;
#endif
}

// A board that stays after all: the timer armed for this sleep doesn't wake a sleep of the sketch's own.
void disarmWakeTimer()
{
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    (void)esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
#endif
}
} // namespace

uint32_t nivaloWakesWithoutWifi()
{
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    return wifiMissesAtStart.taken(esp_reset_reason() == ESP_RST_DEEPSLEEP);
#else
    return 0U;
#endif
}

void nivaloNoteSleepRequest()
{
    sleepAsked.store(true, std::memory_order_release);
}

bool nivaloSleepInUse()
{
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    // Read once in a start and cleared, so a sleep of the sketch's own after this wake isn't taken for the SDK's.
    static const bool wokeFromOwnSleep = [] {
        const bool woke = esp_reset_reason() == ESP_RST_DEEPSLEEP && sleptBySdk == SleptMagic;
        sleptBySdk = 0U;
        return woke;
    }();
    if (wokeFromOwnSleep)
    {
        return true;
    }
#endif
    return sleepAsked.load(std::memory_order_acquire);
}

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
    if (seconds != 0U)
    {
        nivaloNoteSleepRequest();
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

void NivaloDevice::sleepStart()
{
    // The starter API's service: the sleep starts with it, and the service carries out what is decided.
    _sleepExternal = true;
    if (!_sleep.begun())
    {
        _sleep.begin(monotonicUs() / 1000LL, nivaloWakesWithoutWifi());
    }
}

void NivaloDevice::sleepContext(const NivaloSleepContext &context)
{
    sleepStart();
    _sleepContext = context;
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
    _firstWelcomePass = false;
}

void NivaloDevice::settleReadings()
{
    const NivaloClockReading now = nivaloReadSystemClock();
    _spool.settle(now.valid, now.utcMs, monotonicUs() / 1000LL);
}

void NivaloDevice::noteNetworkTime(const NivaloClockReading &now)
{
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    // Once a start: the RTC clock is read only then.
    if (!now.valid || keptClock().networkSeen())
    {
        return;
    }
    int64_t offByMs = 0;
    int64_t keptMs = 0;
    int64_t boundMs = 0;
    // From here on the kept clock is gone for this start: network time dates its readings.
    if (!keptClock().networkTime(now.utcMs, esp_clk_rtc_time(), &offByMs, &keptMs, &boundMs))
    {
        return;
    }
    // The measurement of the slow clock: how long it ran without network time, and how far off it was then.
    char through[32];
    formatDuration(keptMs, through, sizeof(through));
    const int64_t offMs = offByMs < 0 ? -offByMs : offByMs;
    _log.line(NIVALO_LOG_INFO, "clock: kept through %s of sleep, off by %ld.%03ld s%s (at most %ld s)", through,
              (long)(offMs / 1000LL), (long)(offMs % 1000LL),
              offByMs > 0 ? " ahead" : offByMs < 0 ? " behind" : "", (long)((boundMs + 999LL) / 1000LL));
#else
    (void)now;
#endif
}

NivaloSleepFacts NivaloDevice::sleepFacts()
{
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
    facts.firstWelcomeThisPass = _firstWelcomePass;
    facts.firstWelcomeAtMs = _connectionWelcomedAtMs;
    // Stored readings (19.2): with store agreed, what is stored or on the way goes first, whether or not the
    // schedule has started.
    facts.storedWaiting = facts.welcomed && (_poller.features() & NIVALO_FEATURE_STORE) != 0U &&
                          (_spool.pending() || _spool.schedule().onTheWay());
    // An operation in the inbox is work the board has taken in: it runs before any sleep.
    // An update's download is under way from its claim to its result, the waits between tries included, with the
    // connection held down meanwhile (NivaloOtaDownload.h).
    facts.busy = _sessionReady && (_executor.busy() || _inboxFull || _download.active());
    facts.resultUnsent = _acks.count() > 0U;
    // A set on its way to the sketch (section 20.4): written, copied by the sketch and reported first. At most the
    // minute of every wait: a set not reported then comes again at the next wake.
    facts.writingSet = _settings != NULL && _settings->settling();
    // What the sketch reported before it asked, read now, after this pass took its welcome.
    facts.readingsUnsent = _telemetryBufferCount > 0U ||
                           (_sleepExternal && _sleepContext.readingsHeld != NULL &&
                            _sleepContext.readingsHeld(_sleepContext.hookContext, _connectionFirstWelcome));
    facts.onTrial = _trialGuard.active();
    // A Wi-Fi join in this start: provisioning's, or the station seen with an address (the device used directly).
    _stationSeen = _stationSeen || nivaloStationUp();
    facts.wifiJoined = _stationSeen || (_sleepExternal && _sleepContext.wifiJoinedMs >= 0);
    facts.stillAsked = !_sleepExternal || _sleepContext.stillAsked == NULL ||
                       _sleepContext.stillAsked(_sleepContext.hookContext);
    return facts;
}

void NivaloDevice::serviceSleep()
{
    // Every pass, asked to sleep or not: a join before the request counts for it (NivaloSleepFacts::wifiJoined).
    _stationSeen = _stationSeen || nivaloStationUp();
    if (!boardSleeps() || !_sleep.begun() || _sleepGo != NivaloSleep::STAY || !_sleep.engaged())
    {
        _firstWelcomePass = false;
        return;
    }
    const NivaloSleepFacts facts = sleepFacts();
    _firstWelcomePass = false;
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
    const NivaloSleep::Action decided = _sleepGo;
    _sleepGo = NivaloSleep::STAY;
    if (decided == NivaloSleep::STAY)
    {
        return;
    }
    // 1. What waits goes: the buffered telemetry of the device used directly (the starter API's service delivered
    // the sketch's outbox just before this). 2. What waits for flash goes there: the readings queued and the open
    // gap's count (section 19.2); what the outbox couldn't deliver follows the end (beforeSleep, below).
    if (_sessionReady && _connection.connected())
    {
        flushTelemetryBuffer();
    }
    settleReadings();
    // 3. The last look: still asked, nothing in the inbox or running, no set on its way, backBy ahead by both clocks,
    // and the timer taken by the chip. Anything else: a granted or polled connection goes on in a new one, otherwise
    // the board stays.
    const NivaloSleepFacts look = sleepFacts();
    NivaloSleep::Action action = _sleep.lastLook(look, decided);
    const int64_t timerMs = _sleep.timerMs();
    const int64_t backBy = action == NivaloSleep::END_AND_SLEEP ? _sleep.endBackByMs() : 0;
    if (action == decided && !armWakeTimer(timerMs))
    {
        action = backBy != 0 ? NivaloSleep::RECONNECT : NivaloSleep::STAY;
    }
    if (action != decided)
    {
        _log.line(NIVALO_LOG_INFO, "sleep: not now (%s)%s",
                  _sleep.requestedSeconds() == 0U || !sleepFacts().stillAsked ? "the sketch took it back"
                                                                               : "something came",
                  action == NivaloSleep::RECONNECT ? "; going on in a new connection" : "");
        if (action == NivaloSleep::RECONNECT)
        {
            connectionEnded();
            _connection.drop();
        }
        return;
    }
    const bool withEnd = action == NivaloSleep::END_AND_SLEEP && _sessionReady && _connection.connected();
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
    if (action == NivaloSleep::SLEEP_SILENT && _sleep.gaveUpWithoutWifi())
    {
        const unsigned long inRow = (unsigned long)_sleep.wakesWithoutWifi() + 1UL;
        _log.line(NIVALO_LOG_INFO, "sleep: no Wi-Fi after %ld s, the %lu%s time in a row; sleeping",
                  (long)(NivaloSleep::NoWifiGiveUpMs / 1000LL), inRow, ordinalSuffix(inRow));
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
    // 4. The retained end (with backBy when granted) and DISCONNECT; without a connection nothing is sent.
    const bool shutDown = _sessionReady;
    if (shutDown)
    {
        shutdown(withEnd ? backBy : 0);
    }
    // Nothing more goes out: the readings the sketch's outbox still holds go to the store, with the count of what it
    // couldn't keep.
    if (_sleepExternal && _sleepContext.beforeSleep != NULL)
    {
        _sleepContext.beforeSleep(_sleepContext.hookContext);
        settleReadings();
    }
    _log.service();
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    if (withEnd)
    {
        // The end and the DISCONNECT are in the TCP stack: a moment for them to leave before the radio goes off.
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    // Bounded: a serial peer that holds flow control can't keep the board awake.
    nivaloSettleStockSerial(30U);
#endif
    // 5. The request once more, after the waits, right before the radio goes off. Taken back now: after an end the
    // device is shut down for this start, so the board starts over; without one (the device never started) it stays.
    if (!sleepFacts().stillAsked)
    {
        disarmWakeTimer();
        _log.line(NIVALO_LOG_INFO, "sleep: the sketch took it back; %s",
                  shutDown ? "starting over" : "the board stays awake");
        _log.service();
        if (!shutDown)
        {
            return;
        }
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
        nivaloSettleStockSerial(30U);
        esp_restart();
#endif
        return;
    }
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    // 6. The last look at the clock, after the last question and the drain: one reading decides both what dates this
    // start's stored readings and what RTC memory keeps (NivaloKeptClock::lastLook()). Network time that came in the
    // meantime dates them; without it, the clock kept through the SDK's own sleep, while it may be off by at most five
    // minutes (19.2 step 2); otherwise the next start counts them as lost (`clock`), as before. The kept clock dates
    // nothing else.
    NivaloKeptClock::Look last;
    {
        uint8_t firmware[8];
        firmwareId(firmware);
        const NivaloClockReading clock = nivaloReadSystemClock();
        last = keptClock().lastLook(clock.valid, clock.utcMs, esp_clk_rtc_time(), firmware);
        _spool.settle(last.dates, last.utcMs, clock.monotonicUs / 1000LL);
    }
#endif
    // 7. Sleep. The timer counts from where it was armed: what is left of it, at least a second (the board then
    // wakes at once and connects). No way back from here.
    const int64_t elapsedMs = monotonicUs() / 1000LL - look.nowMs;
    const int64_t leftMs = timerMs - elapsedMs > 1000 ? timerMs - elapsedMs : 1000;
#if defined(NIVALO_VIRTUAL_BOARD)
    if (sleepTestHook != NULL)
    {
        sleepTestHook(leftMs, withEnd);
    }
#elif defined(ESP_PLATFORM)
    (void)esp_sleep_enable_timer_wakeup((uint64_t)leftMs * 1000ULL);
    (void)WiFi.disconnect(true, false);
    // What the next start takes of the clock, from the last look: UTC and the RTC clock then, network time's or the
    // kept clock carried on.
    keptClockMemory = last.record;
    // The wakes in a row without a Wi-Fi join, this one counted: none after a join, also one seen after the last look.
    wifiMissesMemory = NivaloWifiMisses::after(_sleep.wakesWithoutWifi(), look.wifiJoined || _stationSeen);
    sleptBySdk = SleptMagic;
    esp_deep_sleep_start();
#endif
}

// The starter API's one object and its service task (README, "Starter API").
//
// The SDK's work is synchronous: a connection attempt can block for about 65 s, an OTA update for
// its whole download, a CLI reply until the port takes it. So it runs on one FreeRTOS task of its
// own, never on the sketch's: that task owns NivaloProvisioning, NivaloDevice, the serial port's
// reads and the console, every network and flash operation and every journal write. The sketch's
// task reads what the service publishes, and runs function handlers: the service hands each claimed
// invocation over (NivaloHandoff.h), and the sketch's Nivalo.loop() takes its final clock reading
// and calls its handler, back to back, while the service goes on with its own work. A handler that
// does not return within its budget restarts the board from an esp_timer, whatever the service is
// doing. The sketch's readings, events and state are built on its task and handed to the service
// through a fixed outbox (NivaloReporter.h), its log() lines through a small queue of their own;
// the service alone publishes and prints them.

#include "Nivalo.h"

#include <driver/gpio.h>
#include <esp32-hal-psram.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <new>

#include "NivaloBuildProfile.h"
#include "NivaloHandoff.h"
#include "NivaloReporter.h"
#include "NivaloWatchdog.h"
#include "NivaloSerialPorts.h"
#include "NivaloServicePolicy.h"
#include "NivaloSettings.h"
#include "NivaloSketchFunctions.h"
#include "NivaloSystemClock.h"
#include "NivaloTrialGuard.h"

#include "NivaloServiceWake.h"
#include "NivaloMemory.h"

class NivaloFacadeKey
{
public:
    constexpr NivaloFacadeKey() {}
};

NivaloClass Nivalo{NivaloFacadeKey{}};

namespace
{
// The service's task. On the original ESP32 without the STM32 bridge 16 KB: its deepest use measured on the board, over
// a whole connection and an update, is 6,044 bytes. The longest chain its code allows, read from the disassembly of a
// sketch with settings, functions with arguments, kept readings and a sleep (no bridge), is 11,688 bytes, 12,200 with
// an interrupt's frame, which leaves 4.1 KB. That reading follows every call of the SDK and the core's libraries, its
// interfaces and function pointers (resolved by hand), recursion as deep as it can go (ArduinoJson's nesting limit, 10)
// and TLS below the core's ssl_client at the larger of its measure and its own frames; the frames sized at run time (a
// stored string, at most 4,000 bytes; the setup page's upload boundary) stay under it on their chains. Calls through
// function pointers inside ESP-IDF and its libraries (Wi-Fi, lwIP, mbedTLS's I/O, log hooks) no such reading can
// follow; the board's figure stands beside it. The console reports what was never used once the session is online.
#if CONFIG_IDF_TARGET_ESP32 && !NIVALO_HAS_SECONDARY_MCU
const uint32_t ServiceStackBytes = 16U * 1024U;
#else
// The other chips keep 24 KB: none was bounded (the C3's and C6's frames are of another instruction set, and USB in
// the chip adds paths of its own on all four), and none is as short of memory. So does a build with the bridge, whose
// link wasn't in the build the bound was read from.
const uint32_t ServiceStackBytes = 24U * 1024U;
#endif
// The Arduino loop task's priority. On the single-core C3 and C6 the two take turns of one tick (1 ms) while
// both have work; on the ESP32 and S3 the unpinned service mostly runs on the other core.
const UBaseType_t ServicePriority = 1U;
// The task watchdog of the service task from its first pass on, and its device's
// (NivaloDeviceConfig::watchdogTimeoutSeconds). ESP-IDF's task watchdog has one timeout for every
// task it watches. Generous, so only a hang resets the board: a whole claim (its exchange
// bounded at 40 s, then the broker probe, about 55 s) or an MQTT connect (about 65 s) fits within it.
const uint16_t ServiceWatchdogSeconds = 120U;
// How long begin() waits, at most, for the service to read the settings the board kept (README, "Settings").
const uint32_t SettingsReadWaitMs = 1000U;

// The sketch's reporting (NivaloReporter.h): its helpers run on the sketch's task, deliver() on the
// service's. Made only when reporting is used: by begin() when variables are registered, otherwise
// by the first reporting call. Made and stored (release) by the sketch's task, never deleted; the
// service loads it (acquire) on every pass.
std::atomic<NivaloReporter *> reporter{nullptr};
// Lines the service prints per pass at most, so a sketch that logs continuously never holds up its
// protocol work.
const int LogLinesPerPass = 4;

// The handoff's handler timer: one esp_timer, made once. Its callback runs on the esp_timer task.
class HandlerTimer : public NivaloHandoffTimer
{
public:
    // Only a service that never started is deleted; its timer never ran.
    ~HandlerTimer() override
    {
        if (_timer != NULL) (void)esp_timer_delete(_timer);
    }
    bool create(esp_timer_cb_t callback, void *argument)
    {
        esp_timer_create_args_t args = {};
        args.callback = callback;
        args.arg = argument;
        args.dispatch_method = ESP_TIMER_TASK;
        args.name = "nivalo-handler";
        return esp_timer_create(&args, &_timer) == ESP_OK;
    }
    void start(uint32_t ms) override
    {
        (void)esp_timer_stop(_timer);
        (void)esp_timer_start_once(_timer, (uint64_t)ms * 1000ULL);
    }
    void stop() override { (void)esp_timer_stop(_timer); }
    uint32_t nowMs() override { return (uint32_t)(esp_timer_get_time() / 1000LL); }

private:
    esp_timer_handle_t _timer = NULL;
};

class Service
{
public:
    // Before the task starts: the functions and variable definitions registered before begin()
    // (NULL: none), the handoff and its handler timer. False when the device could not copy them.
    bool adopt(const NivaloSdkRegistry *registered);
    // Before the task starts: false when the handler timer could not be made.
    bool startHandlerTimer();
    void run();
    bool connected() const { return _connected.load(std::memory_order_acquire); }
    // The device starts so far: what the sketch's messages are admitted for (an identity).
    uint32_t generation() const { return _generation.load(std::memory_order_acquire); }
    // The welcomes the device has counted (protocol v1.2): after each, the sketch's variables go again.
    uint32_t welcomes() const { return _welcomes.load(std::memory_order_acquire); }
    NivaloHandoff &handoff() { return _handoff; }
    NivaloLogLines &logLines() { return _logLines; }
    // The readings kept while offline: offer() from the sketch's task (NivaloSpool.h).
    NivaloSpool &spool() { return _device.spool(); }
    // Updates on trial: the question the sketch's check answers now (0: none), set by this task; its answer and
    // the sketch's progress, set on the sketch's task (Nivalo.loop()) and taken here.
    uint32_t trialQuestion() const { return _trialQuestion.load(std::memory_order_acquire); }
    void trialAnswer(uint32_t question, NivaloTrial answer)
    {
        _trialAnswer.store((question << 2U) | (uint32_t)answer, std::memory_order_release);
    }
    void trialLoopSeen(uint32_t atMs) { _trialLoopMs.store(atMs, std::memory_order_release); }
    // The settings the board kept are read, or there were none to read (begin() waits for it).
    bool settingsRead() const { return _settingsRead.load(std::memory_order_acquire); }
    // The start's store of readings is open (it opens with the settings' read, before any network): the first
    // reading offered offline before then waits for it, at most a second, once per start (awaitStore()).
    void awaitStore();

private:
    static void onHandlerTimer(void *argument);
    static bool identityMayChange(void *argument);
    void watch();
    void startDevice();
    void restartBoard();
    void restartAfter(uint32_t ms);
    void applyCompletions();
    void publish();
    // everything: the last pass before a sleep, which publishes all the sketch's messages, not a few (none started
    // after LastPassMs).
    void deliverReports(bool everything = false);
    static const uint32_t LastPassMs = 10000U;
    void takeTrialSignals();

    NivaloProvisioning _provisioning;
    NivaloDevice _device;
    NivaloHandoff _handoff;
    NivaloLogLines _logLines;
    HandlerTimer _handlerTimer;
    // The identity of the last device start. The device keeps pointers into it (its CA text) for
    // the whole session, so this is the service's own copy, which provisioning never changes.
    NivaloRuntimeCredentials _identity;
    NivaloServicePolicy _policy;
    NivaloConsole _log;
    bool _wasConnected = false;
    std::atomic<bool> _connected{false};
    std::atomic<uint32_t> _generation{0U};
    std::atomic<uint32_t> _welcomes{0U};
    std::atomic<uint32_t> _trialQuestion{0U};
    std::atomic<uint32_t> _trialAnswer{0U};
    std::atomic<uint32_t> _trialLoopMs{0U};
    uint32_t _trialLoopTaken = 0U;
    std::atomic<bool> _settingsRead{false};
    uint32_t _sleepTaken = 0U;
    // Provisioning admitted this start's identity (what opens the readings and the settings): with the device's own
    // start, the only claim a sleep goes by.
    bool _admitted = false;
    static const uint32_t StoreWaitMs = 3000U;
    std::atomic<bool> _storeAwaited{false};
    void takeSleep();
    // What the sketch's outbox couldn't deliver, its readings to the store, before step ("sleep" or "restart", for the
    // console's line).
    void storeUndelivered(const char *step = "sleep");
};

// Set once the service task exists. Read and written on the sketch's task only.
Service *service = NULL;
bool serialStarted = false;

// Functions and variables registered before begin(), checked by the registry's own rules. Made by the
// first registration. begin() hands the functions and the variables' definitions to the device; the
// registry stays, as the sketch's task reads the variables from it (reportChanges()).
NivaloSdkRegistry *staged = NULL;
// The first registration refused: begin() says which and starts nothing.
bool registrationRefused = false;
// Nivalo.onOta(): read and written on the sketch's task only (Nivalo.loop() runs it).
NivaloOtaCallback otaCallback = nullptr;
// Nivalo.onTrial(): written on the sketch's task before begin(), and read there (Nivalo.loop() runs it).
NivaloTrialCheck trialCheck = nullptr;
// Nivalo.sleepFor(): the latest value, written on the sketch's task (also before begin()) and taken by the service on
// each pass; the sketch's task also keeps the last one it saw, for a request's first call.
std::atomic<uint32_t> sleepSeconds{0U};
uint32_t sleepAsked = 0U;
// The service gave the go for a sleep (section 8.5), or the board restarts as planned (after an update, going back:
// NivaloClosing.h): from then on the sketch's reports (telemetry, events, states, variables) are refused, online and
// for the store alike, as no step takes them any more. Off again when the board stays after all.
std::atomic<bool> sleepClosing{false};
// The last question the check gave a final answer to (Nivalo.loop()). Sketch's task only.
uint32_t trialAnswered = 0U;
static_assert((int)NivaloTrial::Wait == NIVALO_TRIAL_NOT_YET && (int)NivaloTrial::Good == NIVALO_TRIAL_GOOD &&
                  (int)NivaloTrial::GoBack == NIVALO_TRIAL_GO_BACK,
              "the starter API's answers are the guard's");
// Nivalo.setupButton(): written on the sketch's task before begin(), read by the service task it
// then starts. -1: no pin, the default.
int setupButtonPin = -1;
// Nivalo.offerWifiScan(): written on the sketch's task before begin(), read by the service task it then starts.
bool wifiScanOffered = true;
// Nivalo.keepReadings(): any time; the service's spool takes it at start and on every later call.
std::atomic<uint32_t> keptSeconds{NivaloSpool::DefaultKeepSeconds};
char refusedName[48] = {0};
// Nivalo.setting() (README, "Settings"): made by the first declaration, given its block by begin() and handed to
// the device, never deleted. Its values reach the sketch's variables in Nivalo.loop(), on the sketch's task. Only
// through the interface here, so a sketch without settings links none of it.
NivaloSketchSettings *settings = NULL;
// Nivalo.onSettings(): written and read on the sketch's task only.
NivaloSettingsCallback settingsCallback = nullptr;
// A declaration found no memory for the settings: begin() says so, and the sketch goes on without them.
bool settingsWithoutMemory = false;
// begin() put the values the board kept into the variables: the first Nivalo.loop() calls onSettings. The sketch's
// task only.
bool settingsChangedAtBegin = false;

bool Service::adopt(const NivaloSdkRegistry *registered)
{
    _device.handOffInvocations(_handoff);
    _device.spool().keep(keptSeconds.load(std::memory_order_acquire));
    // The settings the sketch declared (none taken: nothing is offered for them).
    if (settings != NULL && settings->declared() > 0U)
    {
        _device.useSettings(settings->device());
    }
    // The check and the loop the trial watches are the sketch's, on its task (Nivalo.loop()).
    _device.trialFromSketchTask(trialCheck != nullptr);
    // The catalog's variables: definitions only, as the sketch's task alone reads the values.
    for (size_t index = 0U; registered != NULL && index < registered->variableCount(); ++index)
    {
        const NivaloRegisteredVariable &variable = registered->variableAt(index);
        if (!_device.variableDefinition(variable.name.c_str(), variable.type,
                                        variable.unit.length() > 0U ? variable.unit.c_str() : NULL))
        {
            return false;
        }
    }
    for (size_t index = 0U; registered != NULL && index < registered->functionCount(); ++index)
    {
        const NivaloRegisteredFunction &function = registered->functionAt(index);
        NivaloFunctionMetadata metadata;
        metadata.displayName = function.displayName.length() > 0U ? function.displayName.c_str() : NULL;
        metadata.argumentExample = function.argumentExample.length() > 0U ? function.argumentExample.c_str() : NULL;
        metadata.dangerLevel = function.dangerLevel.length() > 0U ? function.dangerLevel.c_str() : NULL;
        metadata.reports = registered->functionReports(index)[0] != '\0' ? registered->functionReports(index) : NULL;
        metadata.sortOrder = function.sortOrder;
        if (!_device.function(function.name.c_str(), function.adapter, function.sketchHandler, metadata))
        {
            return false;
        }
    }
    return true;
}

bool Service::startHandlerTimer()
{
    if (!_handlerTimer.create(&Service::onHandlerTimer, this)) return false;
    _handoff.useTimer(_handlerTimer);
    return true;
}

// The esp_timer task, whatever the service's task is doing (a connect can block it for about 65 s).
// A handler that has not returned keeps its output as it set it, so the board restarts, and
// setup() brings the outputs up safe; the claimed command then reads "may have run". The console's
// queue is the service task's, so the one line goes straight to the port.
void Service::onHandlerTimer(void *argument)
{
    if (!static_cast<Service *>(argument)->_handoff.handlerOverdue()) return;
    static const char Line[] = "Nivalo function: a handler ran past 30 s (handlers must return quickly; longer work "
                               "returns pending()); restarting\r\n";
    // Nothing here waits on the port, which a USB host may not be reading: the line is written only
    // if the port takes it whole now, and gets a moment to leave.
    const size_t length = sizeof(Line) - 1U;
    Print *primary = nivaloSerialPrimaryPort();
    if (primary->availableForWrite() >= (int)length) (void)primary->write(reinterpret_cast<const uint8_t *>(Line), length);
    Print *uart0 = nivaloSerialUart0();
    if (uart0 != NULL && uart0->availableForWrite() >= (int)length)
        (void)uart0->write(reinterpret_cast<const uint8_t *>(Line), length);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}

// Provisioning's identity gate, on this task: USB provisioning replaces the device's identity only
// once no invocation is offered or running. An offered one is withdrawn first; a running handler
// returns, or its timer restarts the board. Nothing is offered between this and the commit, which
// follow each other on this task, and the restart comes in the same pass.
bool Service::identityMayChange(void *argument)
{
    return static_cast<Service *>(argument)->_handoff.readyForIdentityChange();
}

void runService(void *argument)
{
    static_cast<Service *>(argument)->run();
}

// Subscribes this task to the task watchdog when it isn't. A device start that failed unsubscribes
// it (NivaloDevice::begin()), so this also runs after every start. Nothing that can block runs
// unwatched: a subscription that fails (out of memory) restarts the board after a second, the
// recovery for a resource failure at boot.
void Service::watch()
{
    if (esp_task_wdt_status(NULL) == ESP_OK || esp_task_wdt_add(NULL) == ESP_OK) return;
    _log.line(NIVALO_LOG_ERROR, "service: the task watchdog cannot watch this task (out of memory); restarting");
    restartAfter(1000U);
}

void Service::run()
{
    _log.configure(NivaloLogConfig());
    (void)nivaloConfigureTaskWatchdog(ServiceWatchdogSeconds);
    watch();
    NivaloProvisioningConfig config;
    nivaloApplyBuildProfile(config);
    // Nivalo.setupButton(): the SDK owns no pin unless the sketch opts in.
    config.setupButtonPin = setupButtonPin;
    // Nivalo.offerWifiScan(): off for a sketch that scans Wi-Fi itself.
    config.offerWifiScan = wifiScanOffered;
    _provisioning.setIdentityGate(&Service::identityMayChange, this);
    // A refusal (credentials need encrypted NVS, an unreadable record) is on the console, and so is
    // what isn't as it should be of the serial ports it serves. The loop still answers the CLI over
    // USB, so the board can be identified.
    const bool provisioned = _provisioning.begin(config);
    // Whose board this is, once storage has decided it: the stored credentials' identity, if they are valid and this
    // build's (NivaloProvisioning::storedIdentity()). A claimed board knows it here, without a network (begin() is
    // true as Wi-Fi starts); a start that failed (an unreadable claim record, a claim that couldn't be finished), an
    // unclaimed board and one whose session is the other environment's know none yet.
    const char *identity = provisioned ? _provisioning.storedIdentity() : NULL;
    _admitted = identity != NULL;
    _device.sleepStart();
    // A planned restart (after an update, going back) closes the sketch's reports and keeps what they hold, as a sleep
    // does (NivaloClosing.h).
    NivaloClosing closing;
    closing.close = [](void *) { sleepClosing.store(true, std::memory_order_release); };
    closing.keep = [](void *self) { static_cast<Service *>(self)->storeUndelivered("restart"); };
    closing.context = this;
    _device.closeBeforeRestart(closing);
    // Readings are kept from the start, before Wi-Fi and the clock (section 19): this identity's log, else from the
    // device's start.
    _device.keepReadings(identity);
    // Settings (README, "Settings"): the values this identity's board kept, for the sketch before Wi-Fi and the clock
    // (section 20.4 step 4). Only read: the device's start reads them again and writes what it must, and on trial
    // nothing until the image is kept. Nivalo.begin() waits for this.
    _device.readSettings(identity);
    _settingsRead.store(true, std::memory_order_release);
#if CONFIG_IDF_TARGET_ESP32S2
    // An ESP32-S2 has too little internal RAM for TLS once Wi-Fi runs: the core's Mbed TLS takes two
    // 16 KiB record buffers from internal RAM. Its PSRAM takes Wi-Fi, lwIP and allocations above 4 KiB,
    // so enough internal RAM stays free, and the core starts it at boot only in a build with
    // -DBOARD_HAS_PSRAM, as the chip pack's recipe has (without it, the core's esp32-hal-psram.h
    // compiles the start out).
    if (!psramFound())
        _log.line(NIVALO_LOG_WARNING, "memory: no PSRAM (none on the board, or no -DBOARD_HAS_PSRAM in the build): too "
                                      "little RAM for TLS, so this S2 can't be claimed; Nivalo needs an S2 with PSRAM");
#endif
    for (;;)
    {
        // Never waits: records what the sketch returned, or withdraws an offer whose deadline has
        // passed. An offer stays takeable through everything below; what the sketch's step reads
        // stays as it was offered (NivaloHandoff.h).
        _handoff.service();
        if (nivaloTakeOmittedReplyMessage())
            _log.line(NIVALO_LOG_WARNING,
                      "function: a reply's message was left out (it must be 1-95 bytes of text); the outcome stands");
        if (_handoff.takeReentryNotice())
            _log.line(NIVALO_LOG_WARNING, "loop: Nivalo.loop() was called from inside a handler or OTA callback and did "
                                          "nothing there; call it only from loop()");
        (void)esp_task_wdt_reset();
        _provisioning.loop();
        switch (_policy.next(_provisioning.ready(),
                             NivaloServicePolicy::sameIdentity(_provisioning.credentials(), _identity),
                             _provisioning.storedCredentialsChanged(), millis()))
        {
        case NivaloServicePolicy::START_DEVICE:
            startDevice();
            break;
        case NivaloServicePolicy::RESTART_BOARD:
            restartBoard();
            break;
        case NivaloServicePolicy::WAIT:
            break;
        }
        takeTrialSignals();
        takeSleep();
        if (_policy.running())
        {
            applyCompletions();
            // Stored batches wait while a live message does (section 19.2 step 5).
            NivaloReporter *current = reporter.load(std::memory_order_acquire);
            _device.setLiveWaiting(current != NULL && current->waiting());
            _device.loop();
        }
        else
        {
            // Not started (no network yet, say): the trial's deadline runs all the same, and a board that can't
            // reach Nivalo still sleeps.
            _device.serviceTrial();
            _device.serviceSleep();
        }
        // The go: nothing the sketch reports from here on is taken.
        if (_device.sleepDue()) sleepClosing.store(true, std::memory_order_release);
        _trialQuestion.store(_device.trialQuestion(), std::memory_order_release);
        // Readings offered while offline go to flash, whether the device runs or not.
        _device.keepReadings(NULL);
        publish();
        // A sleep decided in this pass: the sketch's messages go out now, every one, then the end, then the sleep.
        deliverReports(_device.sleepDue());
        if (_device.sleepDue())
        {
            // The last look sees the request, the setup and the access point as they are now.
            takeSleep();
            _device.sleepNow();
            // Still here: the board stays, or goes on in a new connection.
            sleepClosing.store(false, std::memory_order_release);
        }
        // Blocks until the next tick, so the idle task (watched on the ESP32 and S3) and, on the C3 and C6,
        // the sketch's task run in between. On the virtual board: until there is work, at most 50 ms.
#if defined(NIVALO_VIRTUAL_BOARD)
        nivaloServiceIdle();
#else
        vTaskDelay(1);
#endif
    }
}

void Service::startDevice()
{
    const uint32_t attemptedAt = millis();
    bool ok = false;
    bool permanent = false;
    if (!NivaloServicePolicy::copyIdentity(_provisioning.credentials(), _identity))
    {
        _log.line(NIVALO_LOG_WARNING,
                  "device: out of memory while copying the credentials (temporary: a later start may succeed)");
    }
    else
    {
        NivaloDeviceConfig config;
        nivaloApplyBuildProfile(config, _identity);
        config.watchdogTimeoutSeconds = ServiceWatchdogSeconds;
        if (_provisioning.outageSeen()) _device.afterOutage();
        ok = _device.begin(config);
        permanent = !ok && _device.startResult() == NIVALO_START_PERMANENT;
    }
    watch();
    if (ok) _generation.fetch_add(1U, std::memory_order_acq_rel);
    _policy.started(ok, permanent, attemptedAt);
}

void Service::restartBoard()
{
    const bool running = _policy.running();
    _connected.store(false, std::memory_order_release);
    _log.line(NIVALO_LOG_INFO, "setup: the stored device credentials changed; %s",
              running ? "ending the session and restarting" : "restarting");
    if (running) _device.shutdown();
    restartAfter(100U);
}

// The console's last lines, and a CLI reply provisioning has just queued (a provision's), leave
// the ports first, each within a deadline.
void Service::restartAfter(uint32_t ms)
{
    for (uint32_t waited = 0U; waited < ms; waited += 4U)
    {
        _log.service();
        vTaskDelay(pdMS_TO_TICKS(4));
    }
    _provisioning.settleBeforeRestart();
    nivaloSettleStockSerial(30U);
    ESP.restart();
}

// What the sketch's Nivalo.complete() queued: applied only to its own invocation, still PENDING,
// with its message first. The device's completion mailbox takes it, and loop() journals it.
void Service::applyCompletions()
{
    NivaloHandoffCompletion completion;
    while (_handoff.takeCompletion(&completion))
    {
        if (!_handoff.completionApplies(completion)) continue;
        if (completion.message[0] != '\0') (void)_device.setFunctionMessage(completion.message);
        (void)_device.completeFunction(completion.token, completion.outcome);
    }
}

// The sketch's answer to a trial's question, and its loop's progress: only progress made since the last turn
// counts, so a loop seen before a connection never counts for it.
void Service::takeTrialSignals()
{
    const uint32_t answer = _trialAnswer.exchange(0U, std::memory_order_acq_rel);
    if (answer != 0U) _device.trialAnswer(answer >> 2U, (NivaloTrialAnswer)(answer & 3U));
    const uint32_t loopMs = _trialLoopMs.load(std::memory_order_acquire);
    if (loopMs != _trialLoopTaken)
    {
        _trialLoopTaken = loopMs;
        _device.trialLoopSeen((int64_t)loopMs);
    }
}

// The sketch's sleep: its latest value, and what only this task knows of it (NivaloSleepContext).
void Service::takeSleep()
{
    const uint32_t seconds = sleepSeconds.load(std::memory_order_acquire);
    if (seconds != _sleepTaken)
    {
        _sleepTaken = seconds;
        _device.sleepFor(seconds);
    }
    // Nothing per pass without a request or a sleep poll still out.
    if (!_device.sleepEngaged())
    {
        return;
    }
    NivaloSleepContext context;
    // Provisioning's own admission of this identity in this start, or the device's own start after a claim.
    context.claimed = _admitted || _policy.running();
    context.setupOpen = _provisioning.personSetupOpen();
    context.outageAccessPointJoined = _provisioning.outageAccessPointJoined();
    // Read when the device decides, after its pass took the welcome.
    context.readingsHeld = [](void *, uint32_t firstWelcome) {
        NivaloReporter *current = reporter.load(std::memory_order_acquire);
        return current != NULL && current->sleepHeld(firstWelcome);
    };
    context.stillAsked = [](void *) { return sleepSeconds.load(std::memory_order_acquire) != 0U; };
    context.beforeSleep = [](void *self) { static_cast<Service *>(self)->storeUndelivered(); };
    context.hookContext = this;
    context.wifiJoinedMs = _provisioning.wifiJoinedAtMs() != 0U ? (int64_t)_provisioning.wifiJoinedAtMs() : -1;
    context.timeValidMs = _provisioning.timeValidAtMs() != 0U ? (int64_t)_provisioning.timeValidAtMs() : -1;
    _device.sleepContext(context);
}

void Service::storeUndelivered(const char *step)
{
    NivaloReporter *current = reporter.load(std::memory_order_acquire);
    if (current == NULL)
    {
        return;
    }
    const NivaloReporter::Undelivered left = current->keepUndelivered(
        _generation.load(std::memory_order_relaxed),
        [](void *context, const char *name, const double *value, const char *raw, const char *unit, int64_t atUtcMs) {
            return static_cast<Service *>(context)->_device.spool().store(name, value, raw, unit, atUtcMs,
                                                                          esp_timer_get_time() / 1000LL);
        },
        this);
    if (left.lost > 0U || left.messages > 0U)
    {
        // Events and states have no store (section 19 keeps readings only).
        _log.line(NIVALO_LOG_WARNING, "%s: %lu reading%s couldn't be kept, and %lu event or state message%s weren't "
                                      "sent, before the %s",
                  step, (unsigned long)left.lost, left.lost == 1U ? "" : "s", (unsigned long)left.messages,
                  left.messages == 1U ? "" : "s", step);
        // The board sleeps right after this: the line goes now.
        _log.service();
    }
}

void Service::awaitStore()
{
    // The sketch's task. Nivalo.begin() returns once the service runs; a reading taken on the next line, offline, is
    // kept once the store is open (at most 3 s, once per start; none when the sketch switched the store off).
    if (_settingsRead.load(std::memory_order_acquire) || keptSeconds.load(std::memory_order_acquire) == 0U ||
        _storeAwaited.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }
    const uint32_t startedMs = millis();
    while (!_settingsRead.load(std::memory_order_acquire) && millis() - startedMs < StoreWaitMs)
    {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void Service::publish()
{
    const bool connected = _policy.running() && _device.session().confirmed && _device.clockValid();
    _connected.store(connected, std::memory_order_release);
    _welcomes.store(_device.welcomes(), std::memory_order_release);
    // Claim and MQTT TLS have both run by now: the bench figures for this task's stack and the heap.
    if (connected && !_wasConnected)
    {
        const NivaloMemory memory = nivaloMemory();
        _log.line(NIVALO_LOG_INFO,
                  "service: %u of %u stack bytes never used; lowest free heap since boot %u bytes, largest block now %u",
                  (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned)ServiceStackBytes,
                  (unsigned)memory.lowestBytes, (unsigned)memory.largestBlockBytes);
    }
    _wasConnected = connected;
}

// The sketch's messages, in the order it admitted them, only on the identity they were admitted for
// and only while connected; its console lines on this task's console.
void Service::deliverReports(bool everything)
{
    NivaloReporter *current = reporter.load(std::memory_order_acquire);
    if (current != NULL)
    {
        // The last pass starts no message after LastPassMs: what is left then goes the way of what a dead
        // connection leaves (keepUndelivered()).
        struct Pass
        {
            Service *service;
            bool everything;
            uint32_t startedMs;
        } pass{this, everything, (uint32_t)millis()};
        current->deliver(
            _generation.load(std::memory_order_relaxed), connected(),
            [](void *context, NivaloUplinkKind kind, const char *payload, size_t length) {
                const Pass *pass = static_cast<const Pass *>(context);
                if (pass->everything && (uint32_t)millis() - pass->startedMs >= LastPassMs) return false;
                return pass->service->_device.publishUplink(kind, payload, length);
            },
            &pass, everything);
    }
    NivaloLogLine line;
    for (int printed = 0; printed < LogLinesPerPass && _logLines.take(&line); ++printed)
        _log.sketchLine(NIVALO_LOG_INFO, "sketch: %s", line.text);
}

// The sketch's task: the reporter, made now if it isn't yet (after begin() only). NULL when it
// cannot be allocated; a later call tries again.
NivaloReporter *reporterInUse()
{
    NivaloReporter *current = reporter.load(std::memory_order_relaxed);
    if (current == NULL && service != NULL)
    {
        current = new (std::nothrow) NivaloReporter();
        if (current != NULL) reporter.store(current, std::memory_order_release);
    }
    return current;
}

// What a reporting helper knows of the service, on the sketch's task.
NivaloReporterSession sketchSession()
{
    NivaloReporterSession session;
    if (service != NULL)
    {
        session.usable = service->connected();
        session.generation = service->generation();
        session.welcomes = service->welcomes();
    }
    const NivaloClockReading now = nivaloReadSystemClock();
    session.clockValid = now.valid;
    session.utcMs = now.utcMs;
    session.nowMs = millis();
    session.sleepAsked = sleepAsked != 0U;
    if (service != NULL)
    {
        // Offline, a reading goes to flash instead (section 19).
        session.offline = [](void *, const char *name, const double *value, const char *raw, const char *unit,
                             bool clockValid, int64_t utcMs) {
            if (service == NULL) return false;
            service->awaitStore();
            return service->spool().offer(name, value, raw, unit, clockValid, utcMs, esp_timer_get_time() / 1000LL);
        };
    }
    return session;
}

const NivaloSdkRegistry &registeredVariables()
{
    static const NivaloSdkRegistry none;
    return staged != NULL ? *staged : none;
}

bool registerVariable(const char *name, void *reference, NivaloVariableType type, const char *unit)
{
    // Registrations are frozen once the service runs.
    if (service != NULL) return false;
    if (staged == NULL) staged = new (std::nothrow) NivaloSdkRegistry();
    const bool added = staged != NULL && staged->addVariable(name, reference, type, unit);
    if (!added && !registrationRefused)
    {
        registrationRefused = true;
        snprintf(refusedName, sizeof(refusedName), "%s", name != NULL ? name : "(no name)");
    }
    return added;
}

// The sketch's task, with no service task running: nothing else uses the console or the port.
void reportStartFailure(const char *what)
{
    NivaloConsole console;
    console.configure(NivaloLogConfig());
    console.line(NIVALO_LOG_ERROR, "start: %s; nothing was started, and Nivalo.begin() can be called again", what);
    console.service();
}

void reportRefusedFunction()
{
    NivaloConsole console;
    console.configure(NivaloLogConfig());
    console.line(NIVALO_LOG_ERROR,
                 "start: \"%s\" was refused (a name, unit, display name, example, danger level or reported variable "
                 "is not valid, the name is taken, or there are more than 8 functions or 12 variables); nothing was "
                 "started",
                 refusedName);
    console.service();
}

// The sketch's task, before the service task starts: the declarations refused, which the sketch goes on without.
void reportRefusedSettings()
{
    char line[224];
    const bool refused = settings != NULL && settings->describeRefused(line, sizeof(line));
    if (!refused && !settingsWithoutMemory) return;
    NivaloConsole console;
    console.configure(NivaloLogConfig());
    if (refused) console.line(NIVALO_LOG_WARNING, "%s", line);
    if (settingsWithoutMemory)
        console.line(NIVALO_LOG_WARNING, "start: settings were refused (not enough memory); the sketch goes on without them");
    console.service();
}

bool declareSetting(const char *name, NivaloSettingVariable variable, void *reference, const NivaloSettingOptions &options)
{
    // Declarations are frozen once the service runs.
    if (service != NULL) return false;
    if (settings == NULL) settings = new (std::nothrow) NivaloSettings();
    if (settings == NULL)
    {
        settingsWithoutMemory = true;
        return false;
    }
    return static_cast<NivaloSettings *>(settings)->declare(name, variable, reference, options.min, options.max,
                                                            options.unit, options.label) == NIVALO_SETTING_DECLARED;
}
} // namespace

bool NivaloClass::function(const char *name, NivaloHandler handler, NivaloFunctionOptions options)
{
    // Registrations are frozen once the service runs.
    if (service != NULL) return false;
    if (staged == NULL) staged = new (std::nothrow) NivaloSdkRegistry();
    NivaloFunctionMetadata metadata;
    metadata.displayName = options.displayName;
    metadata.argumentExample = options.argumentExample;
    metadata.reports = options.reportedVariable;
    const bool known = nivaloDangerLevel(options.danger, &metadata.dangerLevel);
    const bool added = known && staged != NULL && handler != NULL &&
                       staged->addSketchFunction(name, nivaloCallSketchHandler, NivaloSketchAccess::opaque(handler),
                                                 metadata);
    if (!added && !registrationRefused)
    {
        registrationRefused = true;
        snprintf(refusedName, sizeof(refusedName), "%s", name != NULL ? name : "(no name)");
    }
    return added;
}

bool NivaloClass::begin()
{
    if (service != NULL) return true;
    if (!serialStarted)
    {
        // Serial, and UART0 when the chip's USB is served too (on the S2 the SDK starts its USB): none
        // waits for a USB host.
        (void)nivaloBeginStockSerial();
        serialStarted = true;
    }
    // The application's catalog is never published without a function the sketch registered.
    if (registrationRefused)
    {
        reportRefusedFunction();
        return false;
    }
    // Settings (README, "Settings"): a refused declaration is left out, and said so; the rest get one block now, so
    // nothing is allocated for them once the service runs.
    reportRefusedSettings();
    if (settings != NULL && settings->declared() > 0U && !settings->prepare())
    {
        reportStartFailure("not enough memory for the settings");
        return false;
    }
    // Registered variables are reported: their reporter is made now. Kept when a later step fails,
    // for the next begin().
    if (staged != NULL && staged->variableCount() > 0U && reporter.load(std::memory_order_relaxed) == NULL)
    {
        NivaloReporter *created = new (std::nothrow) NivaloReporter();
        if (created == NULL)
        {
            reportStartFailure("not enough memory for reporting the variables");
            return false;
        }
        reporter.store(created, std::memory_order_release);
    }
    // The service's own block is checked. A member's allocation that fails while it is built
    // (WiFiClientSecure's TLS context uses a throwing new) restarts the board, which is the
    // recovery for a resource failure at boot (README, "Starter API").
    Service *created = new (std::nothrow) Service();
    if (created == NULL)
    {
        reportStartFailure("not enough memory for the service");
        return false;
    }
    if (!created->adopt(staged))
    {
        delete created;
        reportStartFailure("not enough memory for the functions");
        return false;
    }
    // Made once and never deleted, like the service itself.
    if (!created->startHandlerTimer())
    {
        delete created;
        reportStartFailure("not enough memory for the handler timer");
        return false;
    }
    TaskHandle_t task = NULL;
    if (xTaskCreatePinnedToCore(runService, "nivalo", ServiceStackBytes, created, ServicePriority, &task,
                                tskNO_AFFINITY) != pdPASS)
    {
        delete created;
        reportStartFailure("not enough memory for the service task");
        return false;
    }
    service = created;
    // staged stays: the sketch's task reads the variables from it.
    // Settings: the values the board kept are in the variables when begin() returns, read by the service before any
    // network. A read that takes longer than a second brings them with a later Nivalo.loop().
    if (settings != NULL && settings->declared() > 0U)
    {
        const uint32_t startedMs = millis();
        while (!created->settingsRead() && millis() - startedMs < SettingsReadWaitMs)
        {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        settingsChangedAtBegin = settings->apply();
    }
    return true;
}

void NivaloClass::loop()
{
    // At most one callback per pass, nothing here waits for the service: an OTA phase first (they
    // come in order, and the download waits for STARTING), else a function handler.
    if (service == NULL) return;
    NivaloHandoff &handoff = service->handoff();
    // Settings: new values reach the variables only here (and in begin()), every one of a set at once, and then the
    // sketch is told, guarded like the callbacks: a Nivalo.loop() inside it does nothing.
    if (settings != NULL && !handoff.insideCallback())
    {
        const bool changed = settings->apply() || settingsChangedAtBegin;
        settingsChangedAtBegin = false;
        if (changed && settingsCallback != nullptr)
        {
            (void)handoff.runGuarded([](void *) { settingsCallback(); }, NULL);
        }
    }
    if (handoff.runPhase(otaCallback) || handoff.runOffered()) NIVALO_SERVICE_WAKE();
    if (!handoff.insideCallback())
    {
        // Updates on trial: this loop's progress, and the sketch's check for the connection's open question. The
        // first final answer to a question stands: the check isn't asked it again, so a later yes never replaces a
        // no the service hasn't taken yet.
        service->trialLoopSeen((uint32_t)millis());
        const uint32_t question = service->trialQuestion();
        if (question != 0U && question != trialAnswered && trialCheck != nullptr)
        {
            // Guarded like the callbacks: a Nivalo.loop() inside the check does nothing.
            NivaloTrial answer = NivaloTrial::Wait;
            (void)handoff.runGuarded([](void *context) { *static_cast<NivaloTrial *>(context) = trialCheck(); },
                                     &answer);
            if (answer != NivaloTrial::Wait)
            {
                trialAnswered = question;
                service->trialAnswer(question, answer);
            }
        }
    }
    // The reporting's own work (a batch due, a refused snapshot's retry), not from inside a callback, and none once a
    // sleep has its go.
    NivaloReporter *current = reporter.load(std::memory_order_relaxed);
    if (current != NULL && !handoff.insideCallback() && !sleepClosing.load(std::memory_order_acquire))
        current->service(registeredVariables(), sketchSession());
}

#define NIVALO_FACADE_VARIABLE(cppType, registryType)                                                    \
    bool NivaloClass::variable(const char *name, cppType &value, const char *unit)                       \
    {                                                                                                    \
        return registerVariable(name, &value, registryType, unit);                                       \
    }

NIVALO_FACADE_VARIABLE(bool, NIVALO_VARIABLE_BOOL)
NIVALO_FACADE_VARIABLE(int, NIVALO_VARIABLE_INT)
NIVALO_FACADE_VARIABLE(unsigned int, NIVALO_VARIABLE_UINT)
NIVALO_FACADE_VARIABLE(long, NIVALO_VARIABLE_LONG)
NIVALO_FACADE_VARIABLE(unsigned long, NIVALO_VARIABLE_ULONG)
NIVALO_FACADE_VARIABLE(float, NIVALO_VARIABLE_FLOAT)
NIVALO_FACADE_VARIABLE(double, NIVALO_VARIABLE_DOUBLE)
NIVALO_FACADE_VARIABLE(String, NIVALO_VARIABLE_STRING)

#undef NIVALO_FACADE_VARIABLE

#define NIVALO_FACADE_SETTING(cppType, variableType)                                                     \
    bool NivaloClass::setting(const char *name, cppType &value, NivaloSettingOptions options)            \
    {                                                                                                    \
        return declareSetting(name, variableType, &value, options);                                      \
    }

NIVALO_FACADE_SETTING(float, NIVALO_SETTING_IS_FLOAT)
NIVALO_FACADE_SETTING(double, NIVALO_SETTING_IS_DOUBLE)
NIVALO_FACADE_SETTING(int, NIVALO_SETTING_IS_INT)
NIVALO_FACADE_SETTING(long, NIVALO_SETTING_IS_LONG)
NIVALO_FACADE_SETTING(bool, NIVALO_SETTING_IS_BOOL)
NIVALO_FACADE_SETTING(String, NIVALO_SETTING_IS_STRING)

#undef NIVALO_FACADE_SETTING

bool NivaloClass::onSettings(NivaloSettingsCallback callback)
{
    settingsCallback = callback;
    return true;
}

// Before begin(), nothing is queued (no session to send it on, no console to print it).
bool NivaloClass::reportChanges()
{
    if (sleepClosing.load(std::memory_order_acquire)) return false;
    NivaloReporter *current = reporterInUse();
    return current != NULL && current->reportChanges(registeredVariables(), sketchSession());
}

bool NivaloClass::telemetry(const char *name, double value, const char *unit)
{
    if (sleepClosing.load(std::memory_order_acquire)) return false;
    NivaloReporter *current = reporterInUse();
    return current != NULL && current->telemetry(name, value, unit, sketchSession());
}

bool NivaloClass::telemetryRaw(const char *name, const char *raw, const char *unit)
{
    if (sleepClosing.load(std::memory_order_acquire)) return false;
    NivaloReporter *current = reporterInUse();
    return current != NULL && current->telemetryRaw(name, raw, unit, sketchSession());
}

bool NivaloClass::publish(const char *name, const char *data, const char *severity)
{
    if (sleepClosing.load(std::memory_order_acquire)) return false;
    NivaloReporter *current = reporterInUse();
    return current != NULL && current->publish(name, data, severity, sketchSession());
}

bool NivaloClass::state(const char *name, const char *valueJson)
{
    if (sleepClosing.load(std::memory_order_acquire)) return false;
    NivaloReporter *current = reporterInUse();
    return current != NULL && current->state(name, valueJson, sketchSession());
}

void NivaloClass::log(const char *text)
{
    if (service == NULL) return;
    service->logLines().post(text);
    NIVALO_SERVICE_WAKE();
}

bool NivaloClass::logToConsole(const char *text, const char *severity)
{
    if (sleepClosing.load(std::memory_order_acquire)) return false;
    NivaloReporter *current = reporterInUse();
    return current != NULL && current->logToConsole(text, severity, sketchSession());
}

bool NivaloClass::setupButton(int pin)
{
    // GPIO_IS_VALID_GPIO() shifts by pin: anything at or past GPIO_NUM_MAX is refused before it.
    if (service != NULL || pin < -1 || (pin >= 0 && (pin >= (int)GPIO_NUM_MAX || !GPIO_IS_VALID_GPIO(pin)))) return false;
    setupButtonPin = pin;
    return true;
}

void NivaloClass::keepReadings(uint32_t seconds)
{
    keptSeconds.store(seconds, std::memory_order_release);
    if (service != NULL) service->spool().keep(seconds);
}

bool NivaloClass::offerWifiScan(bool offer)
{
    if (service != NULL) return false;
    wifiScanOffered = offer;
    return true;
}

bool NivaloClass::onOta(NivaloOtaCallback callback)
{
    otaCallback = callback;
    return true;
}

void NivaloClass::sleepFor(uint32_t seconds)
{
    // What was reported before goes first: the pending batch now, and the first call of a request marks what the
    // sleep poll waits for (NivaloReporter.h).
    NivaloReporter *current = reporter.load(std::memory_order_relaxed);
    if (current != NULL && seconds != 0U) current->sleepCalled(sleepAsked == 0U, sketchSession());
    sleepAsked = seconds;
    if (seconds != 0U) nivaloNoteSleepRequest();
    sleepSeconds.store(seconds, std::memory_order_release);
    NIVALO_SERVICE_WAKE();
}

bool NivaloClass::onTrial(NivaloTrialCheck check)
{
    if (service != NULL) return false;
    trialCheck = check;
    return true;
}

uint32_t NivaloClass::functionToken() const
{
    return service != NULL ? service->handoff().callToken() : 0U;
}

bool NivaloClass::complete(uint32_t token, NivaloReply reply)
{
    if (service == NULL) return false;
    if (NivaloSketchAccess::messageOmitted(reply)) nivaloNoteOmittedReplyMessage();
    const bool completed =
        service->handoff().complete(token, NivaloSketchAccess::outcome(reply), NivaloSketchAccess::message(reply));
    NIVALO_SERVICE_WAKE();
    return completed;
}

bool NivaloClass::connected() const
{
    return service != NULL && service->connected();
}
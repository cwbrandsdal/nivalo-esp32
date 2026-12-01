// The starter API's one object and its service task (README, "Starter API").
//
// The SDK's work is synchronous: a connection attempt can block for about 45 s, an OTA update for
// its whole download, a CLI reply until the port takes it. So it runs on one FreeRTOS task of its
// own, never on the sketch's: that task owns NivaloProvisioning, NivaloDevice, the serial port's
// reads and the console, every network and flash operation and every journal write. The sketch's
// task reads what the service publishes, and runs function handlers: the service hands each claimed
// invocation over (NivaloHandoff.h), and the sketch's Nivalo.loop() takes its final clock reading
// and calls its handler, back to back, while the service goes on with its own work. A handler that
// does not return within its budget restarts the board from an esp_timer, whatever the service is
// doing.

#include "Nivalo.h"

#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <new>

#include "NivaloBuildProfile.h"
#include "NivaloHandoff.h"
#include "NivaloServicePolicy.h"
#include "NivaloSketchFunctions.h"

class NivaloFacadeKey
{
public:
    constexpr NivaloFacadeKey() {}
};

NivaloClass Nivalo{NivaloFacadeKey{}};

namespace
{
// Claiming and TLS need about as much as a sketch that runs NivaloDevice on its loop task is given
// there (the examples' 24 KB). The console reports what was never used once the session is online.
const uint32_t ServiceStackBytes = 24U * 1024U;
// The Arduino loop task's priority. On the single-core C3 the two take turns of one tick (1 ms) while
// both have work; on the ESP32 and S3 the unpinned service mostly runs on the other core.
const UBaseType_t ServicePriority = 1U;
// The task watchdog of the service task from its first pass on, and its device's
// (NivaloDeviceConfig::watchdogTimeoutSeconds). Arduino-ESP32 2.0.17 has one watchdog timeout for
// every task it watches. Generous, so only a hang resets the board: a whole claim (its exchange
// bounded at 40 s, then the broker probe, about 35 s) or an MQTT connect (about 45 s) fits within it.
const uint16_t ServiceWatchdogSeconds = 120U;
// The CLI's rate.
const unsigned long SerialBaud = 115200UL;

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
    // Before the task starts: the functions registered before begin() (NULL: none), the handoff
    // and its handler timer. False when the device could not copy them.
    bool adopt(const NivaloSdkRegistry *functions);
    // Before the task starts: false when the handler timer could not be made.
    bool startHandlerTimer();
    void run();
    bool connected() const { return _connected.load(std::memory_order_acquire); }
    NivaloHandoff &handoff() { return _handoff; }

private:
    static void onHandlerTimer(void *argument);
    static bool identityMayChange(void *argument);
    void watch();
    void startDevice();
    void restartBoard();
    void restartAfter(uint32_t ms);
    void applyCompletions();
    void publish();

    NivaloProvisioning _provisioning;
    NivaloDevice _device;
    NivaloHandoff _handoff;
    HandlerTimer _handlerTimer;
    // The identity of the last device start. The device keeps pointers into it (its CA text) for
    // the whole session, so this is the service's own copy, which provisioning never changes.
    NivaloRuntimeCredentials _identity;
    NivaloServicePolicy _policy;
    NivaloConsole _log;
    bool _wasConnected = false;
    std::atomic<bool> _connected{false};
};

// Set once the service task exists. Read and written on the sketch's task only.
Service *service = NULL;
bool serialStarted = false;
// Functions registered before begin(), checked by the registry's own rules and kept until begin()
// hands them to the device. Made by the first registration, freed once they are handed over.
NivaloSdkRegistry *staged = NULL;
// The first registration refused: begin() says which and starts nothing.
bool registrationRefused = false;
// Nivalo.onOta(): read and written on the sketch's task only (Nivalo.loop() runs it).
NivaloOtaCallback otaCallback = nullptr;
char refusedName[48] = {0};

bool Service::adopt(const NivaloSdkRegistry *functions)
{
    _device.handOffInvocations(_handoff);
    for (size_t index = 0U; functions != NULL && index < functions->functionCount(); ++index)
    {
        const NivaloRegisteredFunction &function = functions->functionAt(index);
        NivaloFunctionMetadata metadata;
        metadata.displayName = function.displayName.length() > 0U ? function.displayName.c_str() : NULL;
        metadata.argumentExample = function.argumentExample.length() > 0U ? function.argumentExample.c_str() : NULL;
        metadata.dangerLevel = function.dangerLevel.c_str();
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

// The esp_timer task, whatever the service's task is doing (a connect can block it for about 45 s).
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
    if (Serial.availableForWrite() >= (int)length) (void)Serial.write(reinterpret_cast<const uint8_t *>(Line), length);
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
    (void)esp_task_wdt_init(ServiceWatchdogSeconds, true);
    watch();
    NivaloProvisioningConfig config;
    nivaloApplyBuildProfile(config);
    _provisioning.setIdentityGate(&Service::identityMayChange, this);
    // A refusal (credentials need encrypted NVS, an unreadable record) is on the console. The loop
    // still answers the CLI over USB, so the board can be identified.
    (void)_provisioning.begin(config);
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
        if (_policy.running())
        {
            applyCompletions();
            _device.loop();
        }
        publish();
        // Blocks until the next tick, so the idle task (watched on the ESP32 and S3) and, on the C3,
        // the sketch's task run in between.
        vTaskDelay(1);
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
        ok = _device.begin(config);
        permanent = !ok && _device.startResult() == NIVALO_START_PERMANENT;
    }
    watch();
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

// The console's last lines, and a CLI reply provisioning has just written, leave the port first.
void Service::restartAfter(uint32_t ms)
{
    for (uint32_t waited = 0U; waited < ms; waited += 4U)
    {
        _log.service();
        vTaskDelay(pdMS_TO_TICKS(4));
    }
    Serial.flush();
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

void Service::publish()
{
    const bool connected = _policy.running() && _device.session().confirmed && _device.clockValid();
    _connected.store(connected, std::memory_order_release);
    // Claim and MQTT TLS have both run by now: the bench figures for this task's stack and the heap.
    if (connected && !_wasConnected)
    {
        _log.line(NIVALO_LOG_INFO,
                  "service: %u of %u stack bytes never used; lowest free heap since boot %u bytes, largest block now %u",
                  (unsigned)uxTaskGetStackHighWaterMark(NULL), (unsigned)ServiceStackBytes,
                  (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
    }
    _wasConnected = connected;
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
                 "start: function \"%s\" was refused (its name, display name, example or danger level is not valid, "
                 "the name is taken, or there are more than 8 functions); nothing was started",
                 refusedName);
    console.service();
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
    metadata.dangerLevel = nivaloDangerLevel(options.danger);
    const bool added = staged != NULL && handler != NULL &&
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
        Serial.begin(SerialBaud);
        serialStarted = true;
    }
    // The application's catalog is never published without a function the sketch registered.
    if (registrationRefused)
    {
        reportRefusedFunction();
        return false;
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
    delete staged;
    staged = NULL;
    return true;
}

void NivaloClass::loop()
{
    // At most one callback per pass, nothing here waits for the service: an OTA phase first (they
    // come in order, and the download waits for STARTING), else a function handler.
    if (service != NULL && !service->handoff().runPhase(otaCallback)) (void)service->handoff().runOffered();
}

bool NivaloClass::onOta(NivaloOtaCallback callback)
{
    otaCallback = callback;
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
    return service->handoff().complete(token, NivaloSketchAccess::outcome(reply), NivaloSketchAccess::message(reply));
}

bool NivaloClass::connected() const
{
    return service != NULL && service->connected();
}
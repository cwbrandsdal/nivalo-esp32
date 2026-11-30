// The starter API's one object and its service task (README, "Starter API").
//
// The SDK's work is synchronous: a connection attempt can block for about 45 s, an OTA update for
// its whole download, a CLI reply until the port takes it. So it runs on one FreeRTOS task of its
// own, never on the sketch's: that task owns NivaloProvisioning, NivaloDevice, the serial port's
// reads and the console, every network and flash operation and every journal write. The sketch's
// task only reads what the service publishes.

#include "Nivalo.h"

#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <new>

#include "NivaloBuildProfile.h"
#include "NivaloServicePolicy.h"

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

class Service
{
public:
    void run();
    bool connected() const { return _connected.load(std::memory_order_acquire); }

private:
    void watch();
    void startDevice();
    void restartBoard();
    void restartAfter(uint32_t ms);
    void publish();

    NivaloProvisioning _provisioning;
    NivaloDevice _device;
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
    // A refusal (credentials need encrypted NVS, an unreadable record) is on the console. The loop
    // still answers the CLI over USB, so the board can be identified.
    (void)_provisioning.begin(config);
    for (;;)
    {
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
        if (_policy.running()) _device.loop();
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
} // namespace

bool NivaloClass::begin()
{
    if (service != NULL) return true;
    if (!serialStarted)
    {
        Serial.begin(SerialBaud);
        serialStarted = true;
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
    TaskHandle_t task = NULL;
    if (xTaskCreatePinnedToCore(runService, "nivalo", ServiceStackBytes, created, ServicePriority, &task,
                                tskNO_AFFINITY) != pdPASS)
    {
        delete created;
        reportStartFailure("not enough memory for the service task");
        return false;
    }
    service = created;
    return true;
}

void NivaloClass::loop()
{
    // Nothing reaches the sketch from the service yet: its work runs on its own task.
}

bool NivaloClass::connected() const
{
    return service != NULL && service->connected();
}
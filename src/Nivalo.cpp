// The starter API's one object and its service task (README, "Starter API").
//
// The SDK's work is synchronous: a connection attempt can block for about 45 s, an OTA update for
// its whole download, a CLI reply until the port takes it. So it runs on one FreeRTOS task of its
// own, never on the sketch's: that task owns NivaloProvisioning, NivaloDevice, the serial port's
// reads and the console, every network and flash operation and every journal write. The sketch's
// task only reads what the service publishes.

#include "Nivalo.h"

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
// The CLI's rate.
const unsigned long SerialBaud = 115200UL;

class Service
{
public:
    void run();
    bool connected() const { return _connected.load(std::memory_order_acquire); }

private:
    void startDevice();
    void restartForNewIdentity();
    void publish();

    NivaloProvisioning _provisioning;
    NivaloDevice _device;
    // The identity the device was started with. The device keeps pointers into it (its CA text)
    // for the whole session, so this is the service's own copy, which provisioning never changes.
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

void Service::run()
{
    _log.configure(NivaloLogConfig());
    NivaloProvisioningConfig config;
    nivaloApplyBuildProfile(config);
    // A refusal (credentials need encrypted NVS, an unreadable record) is on the console. The loop
    // still answers the CLI over USB, so the board can be identified.
    (void)_provisioning.begin(config);
    for (;;)
    {
        _provisioning.loop();
        const bool sameIdentity = !_policy.running() ||
                                  NivaloCredentialRecords::sameDeviceIdentity(_provisioning.credentials(), _identity);
        switch (_policy.next(_provisioning.ready(), sameIdentity, millis()))
        {
        case NivaloServicePolicy::START_DEVICE:
            startDevice();
            break;
        case NivaloServicePolicy::RESTART_BOARD:
            restartForNewIdentity();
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
    if (!NivaloCredentialRecords::copyDeviceIdentity(_provisioning.credentials(), _identity))
    {
        _log.line(NIVALO_LOG_WARNING,
                  "device: out of memory while copying the credentials (temporary: a later start may succeed)");
    }
    else
    {
        NivaloDeviceConfig config;
        nivaloApplyBuildProfile(config, _identity);
        // On success the device subscribes this task to the task watchdog; its loop feeds it.
        ok = _device.begin(config);
        permanent = !ok && _device.startResult() == NIVALO_START_PERMANENT;
    }
    _policy.started(ok, permanent, attemptedAt);
}

void Service::restartForNewIdentity()
{
    _connected.store(false, std::memory_order_release);
    _log.line(NIVALO_LOG_INFO, "setup: new device credentials were stored; ending the session and restarting");
    _device.shutdown();
    // The line above, and a CLI reply provisioning has just written, leave the port first.
    for (int pass = 0; pass < 25; ++pass)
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

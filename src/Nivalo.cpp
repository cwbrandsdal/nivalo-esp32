// The starter API's one object and its service task (README, "Starter API").
//
// The SDK's work is synchronous: a connection attempt can block for about 45 s, an OTA update for
// its whole download, a CLI reply until the port takes it. So it runs on one FreeRTOS task of its
// own, never on the sketch's: that task owns NivaloProvisioning, NivaloDevice, the serial port's
// reads and the console, every network and flash operation and every journal write. The sketch's
// task only reads what the service publishes.

#include "Nivalo.h"

#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>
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
// The task watchdog of the service task, from its first pass on: the device's default. Longer than
// any one blocking step: an MQTT connect, or either network step of a claim (provisioning feeds the
// watchdog between the two).
const uint16_t ServiceWatchdogSeconds = 60U;
// The CLI's rate.
const unsigned long SerialBaud = 115200UL;
// Heap the service's members still take while it is built, after its own block:
// WiFiClientSecure's TLS context (sslclient_context, a throwing new), DNSServer's two small buffers
// and PubSubClient's packet buffer (mallocs), with room to spare.
const size_t MemberHeapBytes = sizeof(sslclient_context) + 1024U;

class Service
{
public:
    void run();
    bool connected() const { return _connected.load(std::memory_order_acquire); }

private:
    void keepWatched();
    void startDevice();
    void restartBoard();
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

// This task is subscribed to the task watchdog; false when the subscription fails (out of memory).
bool watchThisTask()
{
    return esp_task_wdt_status(NULL) == ESP_OK || esp_task_wdt_add(NULL) == ESP_OK;
}

// Nothing that can block runs without the task watchdog: until this task is subscribed, it says so
// once and tries again every second. A device start that failed unsubscribes it
// (NivaloDevice::begin()), so this also runs after every start.
void Service::keepWatched()
{
    bool reported = false;
    while (!watchThisTask())
    {
        if (!reported)
            _log.line(NIVALO_LOG_WARNING,
                      "service: the task watchdog cannot watch this task (out of memory); trying again every second");
        reported = true;
        _log.service();
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void Service::run()
{
    _log.configure(NivaloLogConfig());
    (void)esp_task_wdt_init(ServiceWatchdogSeconds, true);
    keepWatched();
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
    keepWatched();
    _policy.started(ok, permanent, attemptedAt);
}

void Service::restartBoard()
{
    const bool running = _policy.running();
    _connected.store(false, std::memory_order_release);
    _log.line(NIVALO_LOG_INFO, "setup: the stored device credentials changed; %s",
              running ? "ending the session and restarting" : "restarting");
    if (running) _device.shutdown();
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

// Starts Serial and says whether it runs, with or without a host attached. Neither begin() says
// whether it worked.
bool startSerial()
{
#if ARDUINO_USB_CDC_ON_BOOT
    // USB CDC: its bool says whether a host is connected. begin() keeps buffers that exist, so they
    // are made, and checked, first. Without its interrupt, begin() ends the driver again, which
    // deletes the receive queue (available() < 0).
#if ARDUINO_USB_MODE
    // Hardware CDC (USB Serial/JTAG). Without its transmit lock, the empty transmit buffer offers
    // no room to write.
    if (Serial.setRxBufferSize(256U) == 0U || Serial.setTxBufferSize(256U) == 0U) return false;
    Serial.begin(SerialBaud);
    return Serial.available() >= 0 && Serial.availableForWrite() > 0;
#else
    // TinyUSB CDC: begin() makes only the receive queue.
    if (Serial.setRxBufferSize(256U) == 0U) return false;
    Serial.begin(SerialBaud);
    return Serial.available() >= 0;
#endif
#else
    // A UART: its bool says whether its driver installed.
    Serial.begin(SerialBaud);
    return static_cast<bool>(Serial);
#endif
}

// The sketch's task, with no service task running: nothing else uses the console or the port.
void reportStartFailure(const char *what)
{
    NivaloConsole console;
    console.configure(NivaloLogConfig());
    console.line(NIVALO_LOG_ERROR, "start: %s; nothing was started, and Nivalo.begin() can be called again", what);
    console.service();
}

// The service, or NULL without the memory for it. Nothing here relies on an exception: with no
// emergency exception pool, a throwing new that fails may terminate instead of unwinding. Its own
// block comes from a non-throwing new. It is built only when the members' allocations fit as well;
// WiFiClientSecure has no non-throwing constructor. The catch is a last resort for an allocation
// another task makes between the check and the construction.
Service *createService()
{
    void *storage = ::operator new(sizeof(Service), std::nothrow);
    if (storage == NULL) return NULL;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT) < MemberHeapBytes)
    {
        ::operator delete(storage);
        return NULL;
    }
    try
    {
        return new (storage) Service();
    }
    catch (const std::bad_alloc &)
    {
        ::operator delete(storage);
        return NULL;
    }
}
} // namespace

bool NivaloClass::begin()
{
    if (service != NULL) return true;
    if (!serialStarted)
    {
        // Without the port nothing can be reported; a later begin() tries again.
        if (!startSerial()) return false;
        serialStarted = true;
    }
    Service *created = createService();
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
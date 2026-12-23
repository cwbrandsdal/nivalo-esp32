// ESP-IDF's timers, task watchdog and system functions on the virtual board, and the hardware the virtual
// board doesn't have (flash, partitions, eFuses, OTA), which answers as a board with none of it would.
#include <Arduino.h>
#include <NivaloVirtualBoard.h>
#include <driver/gpio.h>
#include <esp_efuse.h>
#include <esp_efuse_table.h>
#include <esp_flash.h>
#include <esp_flash_encrypt.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_sntp.h>

#include "../../check/CheckMode.h"
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <nvs_flash.h>

#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/time.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

// --- esp_timer -------------------------------------------------------------------------------------------------

struct NivaloVirtualTimer
{
    esp_timer_cb_t callback = nullptr;
    void *arg = nullptr;
    uint64_t dueUs = 0U;
    uint64_t periodUs = 0U;
    bool active = false;
};

namespace
{
std::mutex timersLock;
std::condition_variable timersChanged;
std::vector<NivaloVirtualTimer *> &timers()
{
    static std::vector<NivaloVirtualTimer *> all;
    return all;
}
std::once_flag timerTaskOnce;

// esp_timer's own task: callbacks run here, one at a time, in deadline order.
void timerTask()
{
    std::unique_lock<std::mutex> lock(timersLock);
    for (;;)
    {
        NivaloVirtualTimer *next = nullptr;
        for (NivaloVirtualTimer *timer : timers())
        {
            if (timer->active && (next == nullptr || timer->dueUs < next->dueUs)) next = timer;
        }
        if (next == nullptr)
        {
            timersChanged.wait(lock);
            continue;
        }
        const uint64_t now = nivaloVirtualMicros();
        if (next->dueUs > now)
        {
            timersChanged.wait_for(lock, std::chrono::microseconds(next->dueUs - now));
            continue;
        }
        if (next->periodUs > 0U) next->dueUs += next->periodUs;
        else next->active = false;
        esp_timer_cb_t callback = next->callback;
        void *arg = next->arg;
        lock.unlock();
        callback(arg);
        lock.lock();
    }
}

void startTimerTask()
{
    // In check mode the scheduler runs the callbacks at the sketch's time (CheckMode.cpp): no thread.
    if (nivaloCheckMode()) return;
    std::call_once(timerTaskOnce, []() { std::thread(timerTask).detach(); });
}

// A timer the virtual board makes for itself (SNTP's resync in check mode), which check mode doesn't refuse.
bool creatingOwnTimer = false;
} // namespace

// Check mode's timers: when the next one is due (UINT64_MAX: none), and the callbacks due at now, in deadline order.
uint64_t nivaloVirtualTimersNextDue()
{
    std::lock_guard<std::mutex> guard(timersLock);
    uint64_t next = UINT64_MAX;
    for (NivaloVirtualTimer *timer : timers())
    {
        if (timer->active && timer->dueUs < next) next = timer->dueUs;
    }
    return next;
}

void nivaloVirtualTimersRunDue(uint64_t now)
{
    for (;;)
    {
        esp_timer_cb_t callback = nullptr;
        void *arg = nullptr;
        {
            std::lock_guard<std::mutex> guard(timersLock);
            NivaloVirtualTimer *next = nullptr;
            for (NivaloVirtualTimer *timer : timers())
            {
                if (timer->active && timer->dueUs <= now && (next == nullptr || timer->dueUs < next->dueUs)) next = timer;
            }
            if (next == nullptr) return;
            if (next->periodUs > 0U) next->dueUs += next->periodUs;
            else next->active = false;
            callback = next->callback;
            arg = next->arg;
        }
        callback(arg);
    }
}

extern "C" {
esp_err_t esp_timer_init(void) { return ESP_OK; }

esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
    if (args == nullptr || args->callback == nullptr || out == nullptr) return ESP_ERR_INVALID_ARG;
    // Check mode runs the SDK's handler timer, and refuses a timer of the sketch's own (CheckMode.h).
    if (nivaloCheckMode() && !creatingOwnTimer && (args->name == nullptr || strcmp(args->name, "nivalo-handler") != 0))
    {
        char words[160];
        snprintf(words, sizeof(words), "the sketch starts its own timer \"%s\"; checks run only setup() and loop()",
                 args->name != nullptr ? args->name : "(no name)");
        nivaloCheckCannot(words);
    }
    NivaloVirtualTimer *timer = new (std::nothrow) NivaloVirtualTimer();
    if (timer == nullptr) return ESP_ERR_NO_MEM;
    timer->callback = args->callback;
    timer->arg = args->arg;
    startTimerTask();
    std::lock_guard<std::mutex> guard(timersLock);
    timers().push_back(timer);
    *out = timer;
    return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us)
{
    if (timer == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> guard(timersLock);
    if (timer->active) return ESP_ERR_INVALID_STATE;
    timer->dueUs = nivaloVirtualMicros() + timeout_us;
    timer->periodUs = 0U;
    timer->active = true;
    timersChanged.notify_all();
    return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period)
{
    if (timer == nullptr || period == 0U) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> guard(timersLock);
    if (timer->active) return ESP_ERR_INVALID_STATE;
    timer->dueUs = nivaloVirtualMicros() + period;
    timer->periodUs = period;
    timer->active = true;
    timersChanged.notify_all();
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    if (timer == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> guard(timersLock);
    if (!timer->active) return ESP_ERR_INVALID_STATE;
    timer->active = false;
    timersChanged.notify_all();
    return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t timer)
{
    if (timer == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> guard(timersLock);
    if (timer->active) return ESP_ERR_INVALID_STATE;
    std::vector<NivaloVirtualTimer *> &all = timers();
    for (size_t i = 0; i < all.size(); ++i)
    {
        if (all[i] == timer)
        {
            all.erase(all.begin() + (long)i);
            break;
        }
    }
    delete timer;
    return ESP_OK;
}

int64_t esp_timer_get_time(void) { return (int64_t)nivaloVirtualMicros(); }

bool esp_timer_is_active(esp_timer_handle_t timer)
{
    if (timer == nullptr) return false;
    std::lock_guard<std::mutex> guard(timersLock);
    return timer->active;
}
} // extern "C"

// --- Task watchdog ---------------------------------------------------------------------------------------------

namespace
{
std::mutex watchdogLock;
uint32_t watchdogTimeoutS = CONFIG_ESP_TASK_WDT_TIMEOUT_S;
bool watchdogPanics = false;
std::map<TaskHandle_t, uint64_t> &watched()
{
    static std::map<TaskHandle_t, uint64_t> tasks;
    return tasks;
}
std::once_flag watchdogOnce;

void watchdogTask()
{
    for (;;)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::lock_guard<std::mutex> guard(watchdogLock);
        const uint64_t now = nivaloVirtualMicros();
        for (const auto &entry : watched())
        {
            if (now - entry.second > (uint64_t)watchdogTimeoutS * 1000000ULL && watchdogPanics)
            {
                char reason[96];
                snprintf(reason, sizeof(reason), "task watchdog: %s didn't reset it within %u s",
                         pcTaskGetName(entry.first), (unsigned)watchdogTimeoutS);
                nivaloVirtualRestart(reason);
            }
        }
    }
}
} // namespace

// Check mode's watchdog, at the sketch's time: a watched task that didn't reset it within the timeout restarts the board.
void nivaloVirtualWatchdogCheck(uint64_t now)
{
    std::lock_guard<std::mutex> guard(watchdogLock);
    if (!watchdogPanics) return;
    for (const auto &entry : watched())
    {
        if (now - entry.second <= (uint64_t)watchdogTimeoutS * 1000000ULL) continue;
        char reason[96];
        snprintf(reason, sizeof(reason), "task watchdog: %s didn't reset it within %u s", pcTaskGetName(entry.first),
                 (unsigned)watchdogTimeoutS);
        nivaloVirtualRestart(reason);
    }
}

extern "C" {
esp_err_t esp_task_wdt_reconfigure(const esp_task_wdt_config_t *config)
{
    if (config == nullptr) return ESP_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> guard(watchdogLock);
    watchdogTimeoutS = config->timeout_ms >= 1000U ? config->timeout_ms / 1000U : 1U;
    watchdogPanics = config->trigger_panic;
    // In check mode the scheduler looks at the watchdog at the sketch's time (nivaloVirtualWatchdogCheck()).
    if (!nivaloCheckMode()) std::call_once(watchdogOnce, []() { std::thread(watchdogTask).detach(); });
    return ESP_OK;
}

esp_err_t esp_task_wdt_init(const esp_task_wdt_config_t *config) { return esp_task_wdt_reconfigure(config); }

esp_err_t esp_task_wdt_deinit(void)
{
    std::lock_guard<std::mutex> guard(watchdogLock);
    watched().clear();
    return ESP_OK;
}

esp_err_t esp_task_wdt_add(TaskHandle_t handle)
{
    if (handle == nullptr) handle = xTaskGetCurrentTaskHandle();
    std::lock_guard<std::mutex> guard(watchdogLock);
    watched()[handle] = nivaloVirtualMicros();
    return ESP_OK;
}

esp_err_t esp_task_wdt_reset(void)
{
    TaskHandle_t handle = xTaskGetCurrentTaskHandle();
    std::lock_guard<std::mutex> guard(watchdogLock);
    auto found = watched().find(handle);
    if (found == watched().end()) return ESP_ERR_NOT_FOUND;
    found->second = nivaloVirtualMicros();
    return ESP_OK;
}

esp_err_t esp_task_wdt_delete(TaskHandle_t handle)
{
    if (handle == nullptr) handle = xTaskGetCurrentTaskHandle();
    std::lock_guard<std::mutex> guard(watchdogLock);
    return watched().erase(handle) > 0U ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_task_wdt_status(TaskHandle_t handle)
{
    if (handle == nullptr) handle = xTaskGetCurrentTaskHandle();
    std::lock_guard<std::mutex> guard(watchdogLock);
    return watched().count(handle) > 0U ? ESP_OK : ESP_ERR_NOT_FOUND;
}
} // extern "C"

// --- System ----------------------------------------------------------------------------------------------------

extern "C" {
void esp_restart(void) { nivaloVirtualRestart("esp_restart()"); }

esp_reset_reason_t esp_reset_reason(void) { return nivaloVirtualFirstStart() ? ESP_RST_POWERON : ESP_RST_SW; }

void esp_fill_random(void *buf, size_t len)
{
    uint8_t *out = static_cast<uint8_t *>(buf);
    if (nivaloCheckMode())
    {
        // The same numbers every run (splitmix64 from a fixed seed): a check gives the same answer every time.
        static uint64_t state = 0x4e4956414c4f4348ULL;
        for (size_t i = 0U; i < len; ++i)
        {
            uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
            z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
            z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
            out[i] = (uint8_t)(z ^ (z >> 31));
        }
        return;
    }
    while (len > 0U)
    {
        const ssize_t n = getrandom(out, len, 0);
        if (n <= 0) continue;
        out += n;
        len -= (size_t)n;
    }
}

uint32_t esp_random(void)
{
    uint32_t value;
    esp_fill_random(&value, sizeof(value));
    return value;
}

uint32_t esp_get_free_heap_size(void) { return ESP.getFreeHeap(); }
uint32_t esp_get_free_internal_heap_size(void) { return ESP.getFreeHeap(); }
uint32_t esp_get_minimum_free_heap_size(void) { return ESP.getMinFreeHeap(); }
const char *esp_get_idf_version(void) { return "v6.1.1-virtual"; }

void esp_chip_info(esp_chip_info_t *out)
{
    if (out == nullptr) return;
    memset(out, 0, sizeof(*out));
#if defined(CONFIG_IDF_TARGET_ESP32)
    out->model = CHIP_ESP32;
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
    out->model = CHIP_ESP32S2;
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
    out->model = CHIP_ESP32S3;
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
    out->model = CHIP_ESP32C6;
#else
    out->model = CHIP_ESP32C3;
#endif
    out->cores = SOC_CPU_CORES_NUM;
    out->features = CHIP_FEATURE_WIFI_BGN;
}

const char *esp_err_to_name(esp_err_t code)
{
    switch (code)
    {
    case ESP_OK: return "ESP_OK";
    case ESP_FAIL: return "ESP_FAIL";
    case ESP_ERR_NO_MEM: return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG: return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE: return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_INVALID_SIZE: return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_NOT_FOUND: return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_NOT_SUPPORTED: return "ESP_ERR_NOT_SUPPORTED";
    case ESP_ERR_TIMEOUT: return "ESP_ERR_TIMEOUT";
    case ESP_ERR_NVS_NOT_FOUND: return "ESP_ERR_NVS_NOT_FOUND";
    case ESP_ERR_NVS_INVALID_HANDLE: return "ESP_ERR_NVS_INVALID_HANDLE";
    case ESP_ERR_NVS_INVALID_LENGTH: return "ESP_ERR_NVS_INVALID_LENGTH";
    case ESP_ERR_NVS_TYPE_MISMATCH: return "ESP_ERR_NVS_TYPE_MISMATCH";
    default: return "ERROR";
    }
}

namespace
{
// The virtual board's factory MAC, six bytes, stable and locally administered: from NIVALO_VIRTUAL_MAC (Nivalo Build
// derives it from the device ID), otherwise a fixed one.
void factoryMac(uint8_t mac[6])
{
    static const uint8_t fallback[6] = {0x02, 0x4e, 0x56, 0x00, 0x00, 0x01};
    memcpy(mac, fallback, sizeof(fallback));
    const char *configured = getenv("NIVALO_VIRTUAL_MAC");
    unsigned parts[6];
    if (configured != nullptr && sscanf(configured, "%2x:%2x:%2x:%2x:%2x:%2x", &parts[0], &parts[1], &parts[2],
                                        &parts[3], &parts[4], &parts[5]) == 6)
    {
        for (int i = 0; i < 6; ++i) mac[i] = (uint8_t)parts[i];
        mac[0] = (uint8_t)((mac[0] | 0x02U) & 0xfeU);
    }
}

// The 802.15.4 form: the factory MAC with ff:fe after its third byte, eight bytes.
void extendedMac(uint8_t mac[8])
{
    uint8_t factory[6];
    factoryMac(factory);
    const uint8_t extended[8] = {factory[0], factory[1], factory[2], 0xffU, 0xfeU, factory[3], factory[4], factory[5]};
    memcpy(mac, extended, sizeof(extended));
}
} // namespace

esp_err_t esp_efuse_mac_get_default(uint8_t *mac)
{
    if (mac == nullptr) return ESP_ERR_INVALID_ARG;
#if defined(CONFIG_IDF_TARGET_ESP32C6)
    extendedMac(mac);
#else
    factoryMac(mac);
#endif
    return ESP_OK;
}

// The factory and base MAC as they are; the interfaces' as ESP-IDF derives them from the base (station, access
// point, Bluetooth and Ethernet: plus 0 to 3 on the last byte), and the C6's 802.15.4 address in its eight bytes.
esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    if (mac == nullptr) return ESP_ERR_INVALID_ARG;
    switch (type)
    {
    case ESP_MAC_WIFI_STA:
    case ESP_MAC_WIFI_SOFTAP:
    case ESP_MAC_BT:
    case ESP_MAC_ETH:
        factoryMac(mac);
        mac[5] = (uint8_t)(mac[5] + (uint8_t)type);
        return ESP_OK;
    case ESP_MAC_BASE:
    case ESP_MAC_EFUSE_FACTORY:
        factoryMac(mac);
        return ESP_OK;
#if defined(CONFIG_IDF_TARGET_ESP32C6)
    case ESP_MAC_IEEE802154:
        extendedMac(mac);
        return ESP_OK;
#endif
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
}

// --- Hardware the virtual board doesn't have ------------------------------------------------------------------

const esp_partition_t *esp_partition_find_first(esp_partition_type_t, esp_partition_subtype_t, const char *) { return nullptr; }
esp_err_t esp_partition_read(const esp_partition_t *, size_t, void *, size_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_partition_read_raw(const esp_partition_t *, size_t, void *, size_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_partition_write(const esp_partition_t *, size_t, const void *, size_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_partition_erase_range(const esp_partition_t *, size_t, size_t) { return ESP_ERR_NOT_SUPPORTED; }

const esp_partition_t *esp_ota_get_running_partition(void) { return nullptr; }
const esp_partition_t *esp_ota_get_boot_partition(void) { return nullptr; }
const esp_partition_t *esp_ota_get_next_update_partition(const esp_partition_t *) { return nullptr; }
esp_err_t esp_ota_begin(const esp_partition_t *, size_t, esp_ota_handle_t *) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_ota_write(esp_ota_handle_t, const void *, size_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_ota_write_with_offset(esp_ota_handle_t, const void *, size_t, uint32_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_ota_end(esp_ota_handle_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_ota_abort(esp_ota_handle_t) { return ESP_OK; }
esp_err_t esp_ota_set_boot_partition(const esp_partition_t *) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) { return ESP_OK; }

esp_err_t esp_flash_read(esp_flash_t *, void *, uint32_t, uint32_t) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t esp_flash_get_size(esp_flash_t *, uint32_t *out_size)
{
    if (out_size != nullptr) *out_size = 4U * 1024U * 1024U;
    return ESP_OK;
}

static const esp_efuse_desc_t noField = {0, 0, 0};
const esp_efuse_desc_t *ESP_EFUSE_FLASH_TYPE[] = {&noField, nullptr};
const esp_efuse_desc_t *ESP_EFUSE_FLASH_CRYPT_CNT[] = {&noField, nullptr};
const esp_efuse_desc_t *ESP_EFUSE_SPI_BOOT_CRYPT_CNT[] = {&noField, nullptr};
const esp_efuse_desc_t *ESP_EFUSE_ABS_DONE_0[] = {&noField, nullptr};
const esp_efuse_desc_t *ESP_EFUSE_SECURE_BOOT_EN[] = {&noField, nullptr};
bool esp_efuse_read_field_bit(const esp_efuse_desc_t *[]) { return false; }
esp_err_t esp_efuse_read_field_blob(const esp_efuse_desc_t *[], void *dst, size_t bits)
{
    if (dst != nullptr) memset(dst, 0, (bits + 7U) / 8U);
    return ESP_OK;
}
uint32_t esp_efuse_get_chip_ver(void) { return 0U; }
bool esp_flash_encryption_enabled(void) { return false; }

// Wi-Fi transmit power: kept and reported back (there is no radio).
static int8_t txPower = 78;
esp_err_t esp_wifi_set_max_tx_power(int8_t power)
{
    txPower = power;
    return ESP_OK;
}
esp_err_t esp_wifi_get_max_tx_power(int8_t *power)
{
    if (power == nullptr) return ESP_ERR_INVALID_ARG;
    *power = txPower;
    return ESP_OK;
}

// SNTP: the host clock is the source, so a start reports a completed synchronisation at once, and again every
// 15 minutes, as the board's SNTP client keeps the clock policy's sync fresh. The running flag and the callback
// are read together, and the callback runs outside the lock (it may call back into SNTP).
static std::mutex sntpLock;
static sntp_sync_time_cb_t syncCallback = nullptr;
static bool sntpRunning = false;

static void reportSync()
{
    sntp_sync_time_cb_t callback;
    {
        std::lock_guard<std::mutex> guard(sntpLock);
        callback = sntpRunning ? syncCallback : nullptr;
    }
    if (callback == nullptr) return;
    struct timeval now;
    gettimeofday(&now, nullptr);
    callback(&now);
}

void sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t callback)
{
    std::lock_guard<std::mutex> guard(sntpLock);
    syncCallback = callback;
}
sntp_sync_status_t sntp_get_sync_status(void)
{
    std::lock_guard<std::mutex> guard(sntpLock);
    return sntpRunning ? SNTP_SYNC_STATUS_COMPLETED : SNTP_SYNC_STATUS_RESET;
}
void sntp_setoperatingmode(uint8_t) {}
void sntp_setservername(uint8_t, const char *) {}
void sntp_init(void)
{
    static std::once_flag resync;
    {
        std::lock_guard<std::mutex> guard(sntpLock);
        sntpRunning = true;
    }
    reportSync();
    if (nivaloCheckMode())
    {
        std::call_once(resync, []() {
            esp_timer_create_args_t args = {};
            args.callback = [](void *) { reportSync(); };
            args.name = "sntp";
            esp_timer_handle_t timer = nullptr;
            creatingOwnTimer = true;
            if (esp_timer_create(&args, &timer) == ESP_OK) (void)esp_timer_start_periodic(timer, 15ULL * 60ULL * 1000000ULL);
            creatingOwnTimer = false;
        });
        return;
    }
    std::call_once(resync, []() {
        std::thread([]() {
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::minutes(15));
                reportSync();
            }
        }).detach();
    });
}
void sntp_stop(void)
{
    std::lock_guard<std::mutex> guard(sntpLock);
    sntpRunning = false;
}
bool sntp_enabled(void)
{
    std::lock_guard<std::mutex> guard(sntpLock);
    return sntpRunning;
}
void sntp_restart(void) { sntp_init(); }


// ESP-IDF's GPIO driver on the pin table: physical GPIOs only, the whole argument checked (never narrowed to
// another pin), and its own errors. The Arduino RGB LED alias isn't a GPIO here, as it isn't in ESP-IDF.
esp_err_t gpio_set_level(gpio_num_t gpio_num, uint32_t level)
{
    if (!GPIO_IS_VALID_OUTPUT_GPIO(gpio_num)) return ESP_ERR_INVALID_ARG;
    nivaloVirtualPinWrite(gpio_num, level != 0U ? 1U : 0U);
    return ESP_OK;
}
int gpio_get_level(gpio_num_t gpio_num) { return GPIO_IS_VALID_GPIO(gpio_num) ? nivaloVirtualPinRead(gpio_num) : 0; }
esp_err_t gpio_set_direction(gpio_num_t gpio_num, gpio_mode_t mode)
{
    if (!GPIO_IS_VALID_GPIO(gpio_num)) return ESP_ERR_INVALID_ARG;
    if ((mode & GPIO_MODE_DEF_OUTPUT) != 0 && !GPIO_IS_VALID_OUTPUT_GPIO(gpio_num)) return ESP_ERR_INVALID_ARG;
    nivaloVirtualPinDirection(gpio_num, (mode & GPIO_MODE_DEF_INPUT) != 0, (mode & GPIO_MODE_DEF_OUTPUT) != 0,
                              (mode & GPIO_MODE_DEF_OD) != 0);
    return ESP_OK;
}
esp_err_t gpio_reset_pin(gpio_num_t gpio_num)
{
    // ESP-IDF: input and output disabled, pull-up on.
    if (!GPIO_IS_VALID_GPIO(gpio_num)) return ESP_ERR_INVALID_ARG;
    nivaloVirtualPinConfigure(gpio_num, NIVALO_VIRTUAL_PIN_CONFIG_PULLUP);
    return ESP_OK;
}

// PSRAM: where the chip target's recipe starts it (the S2's).
bool psramInit(void) { return psramFound(); }
bool psramFound(void)
{
#if defined(CONFIG_IDF_TARGET_ESP32S2)
    return true;
#else
    return false;
#endif
}
void *ps_malloc(size_t size) { return psramFound() ? malloc(size) : nullptr; }
void *ps_calloc(size_t n, size_t size) { return psramFound() ? calloc(n, size) : nullptr; }
void *ps_realloc(void *ptr, size_t size) { return psramFound() ? realloc(ptr, size) : nullptr; }
} // extern "C"

#ifndef NIVALO_WATCHDOG_H
#define NIVALO_WATCHDOG_H

#include <esp_task_wdt.h>
#include <sdkconfig.h>
#include <stdint.h>

// Sets the task watchdog's timeout and makes a missed reset restart the board (panic). The core
// starts the watchdog at boot (CONFIG_ESP_TASK_WDT_INIT), and ESP-IDF 5 changes a running one only
// through esp_task_wdt_reconfigure(), which also names the idle tasks it watches: they stay the
// ones the core's configuration watches from boot, so only the timeout and the panic change. A
// watchdog that isn't running is started with the same settings.
inline esp_err_t nivaloConfigureTaskWatchdog(uint32_t timeoutSeconds)
{
    esp_task_wdt_config_t config = {};
    config.timeout_ms = timeoutSeconds * 1000U;
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
    config.idle_core_mask |= 1U << 0;
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
    config.idle_core_mask |= 1U << 1;
#endif
    config.trigger_panic = true;
    const esp_err_t result = esp_task_wdt_reconfigure(&config);
    return result == ESP_ERR_INVALID_STATE ? esp_task_wdt_init(&config) : result;
}

#endif

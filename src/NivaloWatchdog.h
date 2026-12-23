#ifndef NIVALO_WATCHDOG_H
#define NIVALO_WATCHDOG_H

#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>
#include <stdint.h>

// Sets the task watchdog's timeout and makes a missed reset restart the board (panic). The core
// starts the watchdog at boot (CONFIG_ESP_TASK_WDT_INIT), and ESP-IDF 5 changes a running one only
// through esp_task_wdt_reconfigure(), which also names the idle tasks it watches and drops every
// other: a running watchdog keeps the idle tasks it watches now (the build's, or the ones a sketch
// set before), so only the timeout and the panic change. A watchdog that isn't running is started
// with the build's idle tasks.
inline esp_err_t nivaloConfigureTaskWatchdog(uint32_t timeoutSeconds)
{
    esp_task_wdt_config_t config = {};
    config.timeout_ms = timeoutSeconds * 1000U;
    config.trigger_panic = true;
    // esp_task_wdt_status() answers ESP_ERR_INVALID_STATE only while the watchdog isn't running.
    if (esp_task_wdt_status(NULL) != ESP_ERR_INVALID_STATE)
    {
        for (BaseType_t core = 0; core < configNUMBER_OF_CORES; ++core)
        {
            TaskHandle_t idle = xTaskGetIdleTaskHandleForCore(core);
            if (idle != NULL && esp_task_wdt_status(idle) == ESP_OK) config.idle_core_mask |= 1U << core;
        }
        return esp_task_wdt_reconfigure(&config);
    }
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0
    config.idle_core_mask |= 1U << 0;
#endif
#if CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
    config.idle_core_mask |= 1U << 1;
#endif
    return esp_task_wdt_init(&config);
}

#endif

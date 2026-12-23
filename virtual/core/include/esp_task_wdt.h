// The task watchdog on the virtual board: a subscribed task that doesn't reset it within the timeout
// restarts the board, when the watchdog was configured to panic (the SDK's service task is). As on the
// board, it runs from boot, so esp_task_wdt_reconfigure() succeeds; the idle tasks aren't modelled.
#ifndef NIVALO_VIRTUAL_ESP_TASK_WDT_H
#define NIVALO_VIRTUAL_ESP_TASK_WDT_H

#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
typedef struct
{
    uint32_t timeout_ms;
    uint32_t idle_core_mask;
    bool trigger_panic;
} esp_task_wdt_config_t;

esp_err_t esp_task_wdt_init(const esp_task_wdt_config_t *config);
esp_err_t esp_task_wdt_reconfigure(const esp_task_wdt_config_t *config);
esp_err_t esp_task_wdt_deinit(void);
esp_err_t esp_task_wdt_add(TaskHandle_t handle);
esp_err_t esp_task_wdt_reset(void);
esp_err_t esp_task_wdt_delete(TaskHandle_t handle);
esp_err_t esp_task_wdt_status(TaskHandle_t handle);
#ifdef __cplusplus
}
#endif

#endif

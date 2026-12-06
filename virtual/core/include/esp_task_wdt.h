// The task watchdog on the virtual board: a subscribed task that doesn't reset it within the timeout
// restarts the board, when the watchdog was initialized to panic (the SDK's service task is).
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
esp_err_t esp_task_wdt_init(uint32_t timeout, bool panic);
esp_err_t esp_task_wdt_deinit(void);
esp_err_t esp_task_wdt_add(TaskHandle_t handle);
esp_err_t esp_task_wdt_reset(void);
esp_err_t esp_task_wdt_delete(TaskHandle_t handle);
esp_err_t esp_task_wdt_status(TaskHandle_t handle);
#ifdef __cplusplus
}
#endif

#endif

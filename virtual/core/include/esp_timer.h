// ESP-IDF's high-resolution timer on the virtual board: one timer thread, callbacks in deadline order, as
// esp_timer's own task runs them. esp_timer_get_time() is 64-bit microseconds since start.
#ifndef NIVALO_VIRTUAL_ESP_TIMER_H
#define NIVALO_VIRTUAL_ESP_TIMER_H

#include <esp_err.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct NivaloVirtualTimer *esp_timer_handle_t;
typedef void (*esp_timer_cb_t)(void *arg);

typedef enum
{
    ESP_TIMER_TASK
} esp_timer_dispatch_t;

typedef struct
{
    esp_timer_cb_t callback;
    void *arg;
    esp_timer_dispatch_t dispatch_method;
    const char *name;
    bool skip_unhandled_events;
} esp_timer_create_args_t;

#ifdef __cplusplus
extern "C" {
#endif
esp_err_t esp_timer_init(void);
esp_err_t esp_timer_create(const esp_timer_create_args_t *create_args, esp_timer_handle_t *out_handle);
esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us);
esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period);
esp_err_t esp_timer_stop(esp_timer_handle_t timer);
esp_err_t esp_timer_delete(esp_timer_handle_t timer);
int64_t esp_timer_get_time(void);
bool esp_timer_is_active(esp_timer_handle_t timer);
#ifdef __cplusplus
}
#endif

#endif

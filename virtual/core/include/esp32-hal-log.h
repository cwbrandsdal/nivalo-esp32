// Arduino-ESP32's core log macros. The board recipe builds with CORE_DEBUG_LEVEL 0, where they are empty
// statements (the pinned esp32-hal-log.h's own form): their arguments aren't evaluated, aren't even looked up, so a
// variable that exists only at a higher debug level compiles as on the board.
#ifndef NIVALO_VIRTUAL_ESP32_HAL_LOG_H
#define NIVALO_VIRTUAL_ESP32_HAL_LOG_H

#define log_e(format, ...) do {} while (0)
#define log_w(format, ...) do {} while (0)
#define log_i(format, ...) do {} while (0)
#define log_d(format, ...) do {} while (0)
#define log_v(format, ...) do {} while (0)
#define isr_log_e(format, ...) do {} while (0)
#define isr_log_w(format, ...) do {} while (0)
#define isr_log_i(format, ...) do {} while (0)
#define isr_log_d(format, ...) do {} while (0)
#define isr_log_v(format, ...) do {} while (0)
#define log_buf_e(b, l) do {} while (0)
#define log_buf_w(b, l) do {} while (0)
#define log_buf_i(b, l) do {} while (0)
#define log_buf_d(b, l) do {} while (0)
#define log_buf_v(b, l) do {} while (0)
#define ESP_LOGE(tag, format, ...) log_e("[%s] " format, tag, ##__VA_ARGS__)
#define ESP_LOGW(tag, format, ...) log_w("[%s] " format, tag, ##__VA_ARGS__)
#define ESP_LOGI(tag, format, ...) log_i("[%s] " format, tag, ##__VA_ARGS__)
#define ESP_LOGD(tag, format, ...) log_d("[%s] " format, tag, ##__VA_ARGS__)
#define ESP_LOGV(tag, format, ...) log_v("[%s] " format, tag, ##__VA_ARGS__)
#define ESP_EARLY_LOGE(tag, format, ...) isr_log_e("[%s] " format, tag, ##__VA_ARGS__)
#define ESP_EARLY_LOGW(tag, format, ...) isr_log_w("[%s] " format, tag, ##__VA_ARGS__)
#define ESP_EARLY_LOGI(tag, format, ...) isr_log_i("[%s] " format, tag, ##__VA_ARGS__)
#define ESP_EARLY_LOGD(tag, format, ...) isr_log_d("[%s] " format, tag, ##__VA_ARGS__)
#define ESP_EARLY_LOGV(tag, format, ...) isr_log_v("[%s] " format, tag, ##__VA_ARGS__)

#endif

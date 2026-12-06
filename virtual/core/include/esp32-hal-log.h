// Arduino-ESP32's core log macros. The board recipe builds with CORE_DEBUG_LEVEL 0, where they print
// nothing; so do they here. Their arguments are still evaluated nowhere but counted as used, as the board's
// compiler sees them.
#ifndef NIVALO_VIRTUAL_ESP32_HAL_LOG_H
#define NIVALO_VIRTUAL_ESP32_HAL_LOG_H

static inline void nivaloVirtualLogDiscard(const char *, ...) {}

#define log_e(format, ...) nivaloVirtualLogDiscard(format, ##__VA_ARGS__)
#define log_w(format, ...) nivaloVirtualLogDiscard(format, ##__VA_ARGS__)
#define log_i(format, ...) nivaloVirtualLogDiscard(format, ##__VA_ARGS__)
#define log_d(format, ...) nivaloVirtualLogDiscard(format, ##__VA_ARGS__)
#define log_v(format, ...) nivaloVirtualLogDiscard(format, ##__VA_ARGS__)
#define isr_log_e(format, ...) nivaloVirtualLogDiscard(format, ##__VA_ARGS__)
#define isr_log_w(format, ...) nivaloVirtualLogDiscard(format, ##__VA_ARGS__)
#define ESP_LOGE(tag, format, ...) nivaloVirtualLogDiscard(tag, format, ##__VA_ARGS__)
#define ESP_LOGW(tag, format, ...) nivaloVirtualLogDiscard(tag, format, ##__VA_ARGS__)
#define ESP_LOGI(tag, format, ...) nivaloVirtualLogDiscard(tag, format, ##__VA_ARGS__)
#define ESP_LOGD(tag, format, ...) nivaloVirtualLogDiscard(tag, format, ##__VA_ARGS__)
#define ESP_LOGV(tag, format, ...) nivaloVirtualLogDiscard(tag, format, ##__VA_ARGS__)

#endif

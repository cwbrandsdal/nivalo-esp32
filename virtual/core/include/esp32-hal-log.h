// Arduino-ESP32's core log macros. The board recipe builds with CORE_DEBUG_LEVEL 0, where they print
// nothing and evaluate nothing; so do they here. Their arguments sit in code that never runs, so the compiler
// still counts them as used, and an argument with an effect (a queue receive, a counter) has none, as on the
// board.
#ifndef NIVALO_VIRTUAL_ESP32_HAL_LOG_H
#define NIVALO_VIRTUAL_ESP32_HAL_LOG_H

static inline void nivaloVirtualLogDiscard(const char *, ...) {}

#define NIVALO_VIRTUAL_LOG_NEVER(...)                                                                                  \
    do                                                                                                                 \
    {                                                                                                                  \
        if (0) nivaloVirtualLogDiscard(__VA_ARGS__);                                                                   \
    } while (0)
#define log_e(format, ...) NIVALO_VIRTUAL_LOG_NEVER(format, ##__VA_ARGS__)
#define log_w(format, ...) NIVALO_VIRTUAL_LOG_NEVER(format, ##__VA_ARGS__)
#define log_i(format, ...) NIVALO_VIRTUAL_LOG_NEVER(format, ##__VA_ARGS__)
#define log_d(format, ...) NIVALO_VIRTUAL_LOG_NEVER(format, ##__VA_ARGS__)
#define log_v(format, ...) NIVALO_VIRTUAL_LOG_NEVER(format, ##__VA_ARGS__)
#define isr_log_e(format, ...) NIVALO_VIRTUAL_LOG_NEVER(format, ##__VA_ARGS__)
#define isr_log_w(format, ...) NIVALO_VIRTUAL_LOG_NEVER(format, ##__VA_ARGS__)
#define ESP_LOGE(tag, format, ...) NIVALO_VIRTUAL_LOG_NEVER(tag, format, ##__VA_ARGS__)
#define ESP_LOGW(tag, format, ...) NIVALO_VIRTUAL_LOG_NEVER(tag, format, ##__VA_ARGS__)
#define ESP_LOGI(tag, format, ...) NIVALO_VIRTUAL_LOG_NEVER(tag, format, ##__VA_ARGS__)
#define ESP_LOGD(tag, format, ...) NIVALO_VIRTUAL_LOG_NEVER(tag, format, ##__VA_ARGS__)
#define ESP_LOGV(tag, format, ...) NIVALO_VIRTUAL_LOG_NEVER(tag, format, ##__VA_ARGS__)

#endif

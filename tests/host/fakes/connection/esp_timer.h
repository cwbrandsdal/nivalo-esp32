// Host stand-in for <esp_timer.h>.
#ifndef NIVALO_HOST_FAKE_ESP_TIMER_H
#define NIVALO_HOST_FAKE_ESP_TIMER_H
#include <stdint.h>
inline int64_t esp_timer_get_time() { return 0; }
#endif

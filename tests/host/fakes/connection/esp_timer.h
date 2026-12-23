// Host stand-in for <esp_timer.h>. A test may set the time it returns (0 unless it does).
#ifndef NIVALO_HOST_FAKE_ESP_TIMER_H
#define NIVALO_HOST_FAKE_ESP_TIMER_H
#include <stdint.h>
inline int64_t &nivaloFakeTimerUs()
{
    static int64_t now = 0;
    return now;
}
inline int64_t esp_timer_get_time() { return nivaloFakeTimerUs(); }
#endif

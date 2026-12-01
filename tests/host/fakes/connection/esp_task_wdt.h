// Host stand-in for <esp_task_wdt.h>.
#ifndef NIVALO_HOST_FAKE_ESP_TASK_WDT_H
#define NIVALO_HOST_FAKE_ESP_TASK_WDT_H
inline int esp_task_wdt_reset() { return 0; }
#endif

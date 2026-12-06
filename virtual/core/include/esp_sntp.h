// SNTP on the virtual board: the host's clock is the time source (gVisor reads the VM's chrony-disciplined
// clock), so starting SNTP reports a completed synchronisation at once and again every 15 minutes.
#ifndef NIVALO_VIRTUAL_ESP_SNTP_H
#define NIVALO_VIRTUAL_ESP_SNTP_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/time.h>

typedef void (*sntp_sync_time_cb_t)(struct timeval *tv);

typedef enum
{
    SNTP_SYNC_STATUS_RESET,
    SNTP_SYNC_STATUS_COMPLETED,
    SNTP_SYNC_STATUS_IN_PROGRESS
} sntp_sync_status_t;

#define SNTP_OPMODE_POLL 0

#ifdef __cplusplus
extern "C" {
#endif
void sntp_set_time_sync_notification_cb(sntp_sync_time_cb_t callback);
sntp_sync_status_t sntp_get_sync_status(void);
void sntp_setoperatingmode(uint8_t operating_mode);
void sntp_setservername(uint8_t idx, const char *server);
void sntp_init(void);
void sntp_stop(void);
bool sntp_enabled(void);
void sntp_restart(void);
#ifdef __cplusplus
}
#endif

#endif

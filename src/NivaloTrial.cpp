#include "NivaloTrial.h"

#include "NivaloJournal.h"

#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)

#include <esp_flash.h>
#include <esp_ota_ops.h>
#include <esp_private/esp_clk.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <hal/wdt_hal.h>
#include <new>
#include <soc/rtc.h>
#include <string.h>

#include "NivaloLayout.h"
#include "NivaloSha256.h"

namespace
{
// Set once, in nivaloTrialStart(), before any task but the main one runs.
bool startedUnconfirmed = false;

bool runningState(esp_ota_img_states_t *state)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    return running != NULL && esp_ota_get_state_partition(running, state) == ESP_OK;
}

// Slow-clock ticks in ms, by the clock's calibration from startup (the RC oscillator's rate varies from chip to
// chip by several percent), else by its nominal rate.
uint32_t slowTicks(uint32_t ms)
{
    const uint32_t period = esp_clk_slowclk_cal_get();
    const uint64_t ticks = period != 0U ? rtc_time_us_to_slowclk((uint64_t)ms * 1000ULL, period)
                                        : (uint64_t)ms * rtc_clk_slow_freq_get_hz() / 1000ULL;
    return ticks > 0xFFFFFFFFULL ? 0xFFFFFFFFUL : (uint32_t)ticks;
}

// The RTC watchdog, as ESP-IDF's boot loader configures its own (bootloader_config_wdt()). Stage 0 resets the
// main system; stage 1, a second later, the RTC domain as well, should that reset not happen.
// RWDT_HAL_CONTEXT_DEFAULT(), without the C designated initializer.
wdt_hal_context_t rtcWatchdog()
{
    wdt_hal_context_t rtc = {};
    rtc.inst = WDT_RWDT;
    rtc.rwdt_dev = RWDT_DEV_GET();
    return rtc;
}

void armWatchdog(uint32_t ms)
{
    wdt_hal_context_t rtc = rtcWatchdog();
    wdt_hal_init(&rtc, WDT_RWDT, 0, false);
    wdt_hal_write_protect_disable(&rtc);
    wdt_hal_config_stage(&rtc, WDT_STAGE0, slowTicks(ms), WDT_STAGE_ACTION_RESET_SYSTEM);
    wdt_hal_config_stage(&rtc, WDT_STAGE1, slowTicks(1000U), WDT_STAGE_ACTION_RESET_RTC);
    wdt_hal_enable(&rtc);
    wdt_hal_write_protect_enable(&rtc);
}

void disarmWatchdog()
{
    wdt_hal_context_t rtc = rtcWatchdog();
    wdt_hal_write_protect_disable(&rtc);
    wdt_hal_disable(&rtc);
    wdt_hal_write_protect_enable(&rtc);
}

// The loader's bytes after its image header and before the digest appended to it, which a flasher may rewrite
// with the header's flash settings.
bool loaderMatches(const NivaloLoader &loader)
{
    if (strcmp(loader.chipTarget, CONFIG_IDF_TARGET) != 0 ||
        loader.length <= NivaloLoaderHeaderBytes + NivaloLoaderDigestBytes)
    {
        return false;
    }
    static const size_t ChunkBytes = 1024U;
    uint8_t *chunk = new (std::nothrow) uint8_t[ChunkBytes];
    if (chunk == NULL)
    {
        return false;
    }
    NivaloSha256 sha;
    bool ok = true;
    const uint32_t end = loader.length - (uint32_t)NivaloLoaderDigestBytes;
    for (uint32_t offset = (uint32_t)NivaloLoaderHeaderBytes; ok && offset < end;)
    {
        const size_t count = end - offset < ChunkBytes ? (size_t)(end - offset) : ChunkBytes;
        // Raw flash: under flash encryption these are cipher bytes, which match no loader of the table.
        ok = esp_flash_read(NULL, chunk, loader.offset + offset, (uint32_t)count) == ESP_OK && sha.update(chunk, count);
        offset += (uint32_t)count;
    }
    uint8_t digest[32];
    ok = ok && sha.finish(digest) && memcmp(digest, loader.bodySha256, sizeof(digest)) == 0;
    delete[] chunk;
    return ok;
}
} // namespace

extern "C" bool nivaloTrialStart(void)
{
    esp_ota_img_states_t state;
    if (!runningState(&state) || state != ESP_OTA_IMG_PENDING_VERIFY)
    {
        return false;
    }
    startedUnconfirmed = true;
    // From program start: what the boot so far took is taken off.
    const int64_t elapsedMs = esp_timer_get_time() / 1000LL;
    armWatchdog(elapsedMs < (int64_t)NivaloTrialWatchdogMs ? NivaloTrialWatchdogMs - (uint32_t)elapsedMs : 1000U);
    return true;
}

bool nivaloTrialStartedUnconfirmed()
{
    return startedUnconfirmed;
}

NivaloImageState nivaloTrialImageState()
{
    esp_ota_img_states_t state;
    if (!runningState(&state))
    {
        return NIVALO_IMAGE_SETTLED;
    }
    // Only this SDK's trial marks one of its images valid; an image without it is marked valid by Arduino at its
    // first start, and nothing installed by this SDK's update runs without it.
    return state == ESP_OTA_IMG_PENDING_VERIFY ? NIVALO_IMAGE_UNCONFIRMED
           : state == ESP_OTA_IMG_VALID        ? NIVALO_IMAGE_CONFIRMED
                                               : NIVALO_IMAGE_SETTLED;
}

bool nivaloTrialMarkValid()
{
    esp_ota_img_states_t state;
    if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK || !runningState(&state) || state != ESP_OTA_IMG_VALID)
    {
        return false;
    }
    disarmWatchdog();
    return true;
}

void nivaloTrialGoBack()
{
    // Restarts when it marks the image invalid; when it can't, the restart below leaves the image unconfirmed,
    // and the boot loader rejects it all the same.
    (void)esp_ota_mark_app_invalid_rollback_and_reboot();
    esp_restart();
}

const esp_partition_t *nivaloTrialRejectedSlot()
{
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    esp_ota_img_states_t state;
    return other != NULL && esp_ota_get_state_partition(other, &state) == ESP_OK &&
                   (state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED)
               ? other
               : NULL;
}

uint8_t nivaloTrialResetReason()
{
    switch (esp_reset_reason())
    {
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        return NIVALO_REASON_WATCHDOG;
    case ESP_RST_PANIC:
    case ESP_RST_CPU_LOCKUP:
    case ESP_RST_BROWNOUT:
    case ESP_RST_PWR_GLITCH:
    case ESP_RST_POWERON:
        return NIVALO_REASON_RESET;
    default:
        return NIVALO_REASON_UNKNOWN;
    }
}

bool nivaloTrialLoaderGoesBack()
{
    static bool read = false;
    static bool goesBack = false;
    if (!read)
    {
        read = true;
        for (size_t i = 0U; !goesBack && i < nivaloRollbackLoaderCount(); i++)
        {
            goesBack = loaderMatches(nivaloRollbackLoader(i));
        }
    }
    return goesBack;
}

#else

// The virtual board and the host: no boot loader, no trial.
extern "C" bool nivaloTrialStart(void)
{
    return false;
}

bool nivaloTrialStartedUnconfirmed()
{
    return false;
}

NivaloImageState nivaloTrialImageState()
{
    return NIVALO_IMAGE_SETTLED;
}

bool nivaloTrialMarkValid()
{
    return false;
}

void nivaloTrialGoBack() {}

const esp_partition_t *nivaloTrialRejectedSlot()
{
    return NULL;
}

uint8_t nivaloTrialResetReason()
{
    return NIVALO_REASON_UNKNOWN;
}

bool nivaloTrialLoaderGoesBack()
{
    return false;
}

#endif

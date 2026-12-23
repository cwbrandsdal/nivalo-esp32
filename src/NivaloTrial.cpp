#include "NivaloTrial.h"

#include "NivaloJournal.h"

#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)

#include <bootloader_common.h>
#include <esp_flash.h>
#include <esp_flash_partitions.h>
#include <esp_ota_ops.h>
#include <esp_private/esp_clk.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <hal/wdt_hal.h>
#include <new>
#include <nvs_flash.h>
#include <soc/rtc.h>
#include <string.h>

#include "NivaloLayout.h"
#include "NivaloSha256.h"

namespace
{
// Set in nivaloTrialStart(), before any task but the main one runs; changed after only by the SDK's own mark, on
// the device's task.
bool handled = false;
NivaloImageView view;

static_assert((uint32_t)ESP_OTA_IMG_PENDING_VERIFY == NivaloOtaStatePending &&
                  (uint32_t)ESP_OTA_IMG_VALID == NivaloOtaStateValid,
              "NivaloTrialGuard.h's OTA states are ESP-IDF's");

// The boot loader's record of the running slot, from its two OTA data entries read straight from flash
// (nivaloRecordFromEntries()). Settled only on a known answer: a factory or test slot, no OTA data, no OTA slot, or
// no entry that names the slot. A lookup or a read that fails is unreadable.
NivaloImageRecord readRecord()
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running == NULL)
    {
        return NIVALO_RECORD_UNREADABLE;
    }
    if (running->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MIN || running->subtype >= ESP_PARTITION_SUBTYPE_APP_OTA_MAX)
    {
        // A factory or test slot: nothing goes back from it.
        return NIVALO_RECORD_SETTLED;
    }
    const esp_partition_t *otadata = NULL;
    const esp_err_t found =
        esp_partition_find_first_err(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL, &otadata);
    if (found == ESP_ERR_NOT_FOUND)
    {
        // No OTA data: no update, so no trial.
        return NIVALO_RECORD_SETTLED;
    }
    if (found != ESP_OK || otadata == NULL)
    {
        return NIVALO_RECORD_UNREADABLE;
    }
    // The OTA slots, counted as esp_ota_get_app_partition_count() counts them, except that a lookup that fails
    // doesn't end the count.
    uint32_t slots = 0U;
    for (; slots < 16U; slots++)
    {
        const esp_partition_t *slot = NULL;
        const esp_err_t error = esp_partition_find_first_err(
            ESP_PARTITION_TYPE_APP, (esp_partition_subtype_t)(ESP_PARTITION_SUBTYPE_APP_OTA_MIN + slots), NULL, &slot);
        if (error == ESP_ERR_NOT_FOUND)
        {
            break;
        }
        if (error != ESP_OK)
        {
            return NIVALO_RECORD_UNREADABLE;
        }
    }
    if (slots == 0U)
    {
        // No ota_0 (the lookup said so): ESP-IDF counts no slot either, so nothing goes back from this record.
        return NIVALO_RECORD_SETTLED;
    }
    esp_ota_select_entry_t raw[2];
    if (esp_partition_read(otadata, 0U, &raw[0], sizeof(raw[0])) != ESP_OK ||
        esp_partition_read(otadata, otadata->erase_size, &raw[1], sizeof(raw[1])) != ESP_OK)
    {
        return NIVALO_RECORD_UNREADABLE;
    }
    NivaloOtaEntry entries[2];
    for (size_t i = 0U; i < 2U; i++)
    {
        entries[i].seq = raw[i].ota_seq;
        entries[i].state = raw[i].ota_state;
        entries[i].checkGood = raw[i].crc == bootloader_common_ota_select_crc(&raw[i]);
    }
    return nivaloRecordFromEntries(entries, slots, (uint32_t)(running->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_MIN));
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
    handled = true;
    // Armed before anything is read, so a read that hangs is guarded too; from program start, what the boot so far
    // took is taken off.
    const int64_t elapsedMs = esp_timer_get_time() / 1000LL;
    armWatchdog(elapsedMs < (int64_t)NivaloTrialWatchdogMs ? NivaloTrialWatchdogMs - (uint32_t)elapsedMs : 1000U);
    if (!view.start(readRecord()))
    {
        disarmWatchdog();
        return false;
    }
    // NVS is opened here, before Arduino does: on some of its answers Arduino erases the whole partition, with the
    // claim, the credentials and the update's records that the previous program needs. Anything but ESP_OK goes back
    // with them as they are (a version that can't open its storage can't be confirmed anyway). An image found pending
    // is marked invalid; one whose record couldn't be read is restarted only.
    if (nvs_flash_init() != ESP_OK)
    {
        nivaloTrialGoBack();
    }
    return true;
}

bool nivaloTrialHandled()
{
    return handled;
}

bool nivaloTrialStartedUnconfirmed()
{
    return view.knownPending();
}

NivaloImageState nivaloTrialImageState()
{
    return view.state();
}

bool nivaloTrialMarkValid()
{
    const bool marked = esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
    if (!view.marked(marked, readRecord()))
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
    if (view.knownPending())
    {
        (void)esp_ota_mark_app_invalid_rollback_and_reboot();
    }
    esp_restart();
}

bool nivaloTrialBootRecordNamesRunning()
{
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *running = esp_ota_get_running_partition();
    return boot != NULL && running != NULL && boot->address == running->address;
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

bool nivaloTrialHandled()
{
    return false;
}

bool nivaloTrialBootRecordNamesRunning()
{
    return true;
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

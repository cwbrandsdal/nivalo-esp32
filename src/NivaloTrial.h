#ifndef NIVALO_TRIAL_H
#define NIVALO_TRIAL_H

// Updates on trial on the chip (specs/cloud-mqtt-v1.1.md section 11.5, v1.2): the boot loader's view of the
// running image, the hardware watchdog that guards the five minutes, and whether this board's boot loader goes
// back. NivaloTrialGuard decides when to confirm or go back; NivaloExecutor keeps the records; this only touches
// the chip (ESP-IDF app rollback, the RTC watchdog). The virtual board has no trial: every call says so.
//
// The device offers `trial` only when this image's hook ran at its start (nivaloTrialHandled()), the boot record
// names the running slot (nivaloTrialBootRecordNamesRunning()), and the SDK knows the boot loader goes back:
//   - its bytes are those of a boot loader proven on a board to do it (nivaloRollbackLoader(), NivaloLayout.h);
//   - or this start found the running image unconfirmed (ESP_OTA_IMG_PENDING_VERIFY), which only a boot loader
//     with app rollback makes of a newly selected image: one without it leaves the image new and starts it as
//     often as it is asked.

#include <esp_partition.h>
#include <stdint.h>

#include "NivaloExecutor.h"
#include "NivaloTrialGuard.h"

// The RTC watchdog resets a program on trial this long after its start: past the trial's deadline
// (NivaloTrialGuard::DeadlineMs), with time for the SDK to write the reason and go back itself first.
static const uint32_t NivaloTrialWatchdogMs = 360000UL;

// Called by verifyRollbackLater() (NivaloBuildIdentity.h), first in Arduino's initArduino(), before NVS, the
// network and setup(). It arms the RTC watchdog, which runs on its own clock and which neither a hung sketch,
// disabled interrupts nor feeding the task watchdog stops, then reads the boot loader's record of the running
// image (NivaloImageView). Known settled (valid included): the watchdog stops, false, and nothing changes. Unconfirmed
// or unreadable: NVS is opened here, before Arduino does, and an answer after which Arduino would erase the
// partition (no free pages, a new version) goes back at once instead; else true, so Arduino leaves the image as it is.
extern "C" bool nivaloTrialStart(void);

// This image's hook ran at its start: the SDK handles updates on trial in this image (NivaloBuildIdentity.h).
bool nivaloTrialHandled();
// Whether this start found the running image pending verification (nivaloTrialStart()), which only a boot loader
// with app rollback makes of an image. An unreadable record proves nothing of the boot loader.
bool nivaloTrialStartedUnconfirmed();
// The running image as this start found it, changed only by nivaloTrialMarkValid().
NivaloImageState nivaloTrialImageState();
// Marks the running image valid and reads the record back; true, and the watchdog stopped, only when both say
// valid. False: nothing is known of the mark (the caller restarts, nothing marked invalid).
bool nivaloTrialMarkValid();
// Going back: an image this start found pending is marked invalid and the board restarts into the previous
// program; one whose record couldn't be read is only restarted (the boot loader rejects it if it is unconfirmed).
// Restarts also when the mark fails. Never returns on the chip.
void nivaloTrialGoBack();
// The boot loader's selected record names the running slot (esp_ota_get_boot_partition()), read now.
bool nivaloTrialBootRecordNamesRunning();
// The other application slot, when the boot loader marked its image rejected (invalid or aborted); else NULL.
const esp_partition_t *nivaloTrialRejectedSlot();
// What this start's reset says of a version that went back without a written reason: NIVALO_REASON_WATCHDOG,
// NIVALO_REASON_RESET (a crash, a brownout or a power cut) or NIVALO_REASON_UNKNOWN (NivaloJournal.h).
uint8_t nivaloTrialResetReason();
// This board's boot loader is one proven to go back (NivaloLayout.h). Reads it from flash once.
bool nivaloTrialLoaderGoesBack();

#endif

#ifndef NIVALO_TRIAL_H
#define NIVALO_TRIAL_H

// Updates on trial on the chip (specs/cloud-mqtt-v1.1.md section 11.5, v1.2): the boot loader's view of the
// running image, the hardware watchdog that guards the five minutes, and whether this board's boot loader goes
// back. NivaloTrialGuard decides when to confirm or go back; NivaloExecutor keeps the records; this only touches
// the chip (ESP-IDF app rollback, the RTC watchdog). The virtual board has no trial: every call says so.
//
// How the SDK learns that the boot loader goes back (the device offers `trial` only then):
//   - its bytes are those of a boot loader proven on a board to do it (nivaloRollbackLoader(), NivaloLayout.h);
//   - or this start found the running image unconfirmed (ESP_OTA_IMG_PENDING_VERIFY), which only a boot loader
//     with app rollback makes of a newly selected image: one without it leaves the image new and starts it as
//     often as it is asked.

#include <esp_partition.h>
#include <stdint.h>

#include "NivaloExecutor.h"

// The RTC watchdog resets a program on trial this long after its start: past the trial's deadline
// (NivaloTrialGuard::DeadlineMs), with time for the SDK to write the reason and go back itself first.
static const uint32_t NivaloTrialWatchdogMs = 360000UL;

// Called by verifyRollbackLater() (NivaloBuildIdentity.h), first in Arduino's initArduino(), before NVS, the
// network and setup(): for an image the boot loader holds unconfirmed it arms the RTC watchdog, which runs on its
// own clock and which neither a hung sketch, disabled interrupts nor feeding the task watchdog stops, and returns
// true, so Arduino leaves the image unconfirmed. False otherwise, and nothing changes.
extern "C" bool nivaloTrialStart(void);

// Whether this start found the running image unconfirmed (nivaloTrialStart()).
bool nivaloTrialStartedUnconfirmed();
// The running image as the boot loader holds it now.
NivaloImageState nivaloTrialImageState();
// Marks the running image valid, then stops the watchdog; true once the image is valid.
bool nivaloTrialMarkValid();
// Marks the running image invalid and restarts into the previous program; restarts also when the mark fails,
// and the boot loader then rejects the unconfirmed image by itself. Never returns on the chip.
void nivaloTrialGoBack();
// The other application slot, when the boot loader marked its image rejected (invalid or aborted); else NULL.
const esp_partition_t *nivaloTrialRejectedSlot();
// What this start's reset says of a version that went back without a written reason: NIVALO_REASON_WATCHDOG,
// NIVALO_REASON_RESET (a crash, a brownout or a power cut) or NIVALO_REASON_UNKNOWN (NivaloJournal.h).
uint8_t nivaloTrialResetReason();
// This board's boot loader is one proven to go back (NivaloLayout.h). Reads it from flash once.
bool nivaloTrialLoaderGoesBack();

#endif

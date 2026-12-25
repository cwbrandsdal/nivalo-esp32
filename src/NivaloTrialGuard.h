#ifndef NIVALO_TRIAL_GUARD_H
#define NIVALO_TRIAL_GUARD_H

// Updates on trial (specs/cloud-mqtt-v1.1.md section 11.5, v1.2): what a new version must show before it is
// confirmed, for the boot whose image the boot loader holds unconfirmed. Confirmed when, before the deadline
// and in the present connection, a welcome was counted and the sketch's own check said yes (asked in this
// connection), or, without a check, loop() was seen running over 10 s of it. Back when the check says no or
// the deadline passes. The executor makes the records durable (NivaloExecutor::confirmTrial()); a watchdog the
// sketch can't stop guards the deadline (NivaloTrial.cpp). Arduino-free; the host tests drive it.

#include <stdint.h>

#include "NivaloExecutor.h"

// What the sketch's check answers (Nivalo.onTrial(), NivaloTrial in Nivalo.h).
enum NivaloTrialAnswer : uint8_t
{
    NIVALO_TRIAL_NOT_YET = 0,
    NIVALO_TRIAL_GOOD = 1,
    NIVALO_TRIAL_GO_BACK = 2
};

class NivaloTrialGuard
{
public:
    // From program start, by the monotonic timer.
    static const int64_t DeadlineMs = 300000;
    // The sketch's loop, without a check of its own, must be seen running over this much of the connection.
    static const int64_t LoopSpanMs = 10000;
    // A confirmation whose records couldn't be read or written is tried again after this long (not at every
    // turn of the loop, which would wear the flash).
    static const int64_t RetryMs = 5000;

    enum Decision
    {
        WAIT = 0,
        CONFIRM,
        GO_BACK
    };

    // This boot's image is unconfirmed: its trial runs. hasCheck: the sketch registered its own check.
    void begin(bool hasCheck);
    bool active() const { return _active; }
    // Decided: confirmed, or going back.
    void end() { _active = false; }
    bool hasCheck() const { return _hasCheck; }

    // A new connection, once its birth is out at nowMs (monotonic): what an earlier one showed doesn't count, and
    // the check is asked again.
    void connected(int64_t nowMs);
    // Every disconnect the device sees, also one it doesn't reconnect from yet.
    void disconnected() { _connected = false; }
    // A welcome counted for the present connection's open poll.
    void welcomed();
    // The sketch's loop made progress at atMs (monotonic): its own call, never elapsed time. Progress from before
    // the present connection opened doesn't count for it.
    void loopSeen(int64_t atMs);
    // The question the SDK asks the sketch's check now: the present connection's number in this trial (1 for
    // its first), or 0 when there is none to ask (no check, not connected, or answered yes already).
    uint32_t question() const;
    // An answer to question: one to another question (an earlier connection's) is dropped, yes or no.
    void answer(uint32_t question, NivaloTrialAnswer answer);
    // The device refused this version's catalog (section 12.1): it isn't good, and goes back at once, as when the check
    // says no.
    void catalogRefused();

    Decision decide(int64_t nowMs) const;
    // Immediately before the image is marked valid, read again (NivaloExecutorPlatform::trialStillOpen()): before
    // the deadline at nowMs, the check hasn't said no, and the welcomed connection is still up (linkUp: the
    // device's connection as it is now, not as the last turn saw it).
    bool stillOpen(int64_t nowMs, bool linkUp) const;

    enum Outcome
    {
        // Still on trial (or none runs).
        RUNS = 0,
        // Confirmed: with a known update, its result is journaled and ACKed, and a poll follows (section 18.2).
        CONFIRMED,
        // Marked valid, then a write failed: the next boot finishes the confirmation (11.4 step 4).
        MARKED_VALID
    };
    // One turn of the trial at nowMs: confirms through the executor when decide() says so (the update's trial,
    // or an unconfirmed image without one), or goes back (the reason written beside the update's pending record
    // when there is one; doesn't return on hardware). The trial ends once the image is marked valid.
    Outcome service(NivaloExecutor &executor, int64_t nowMs);
    // Whether the trial confirmed a known update (CONFIRMED): its poll follows.
    bool confirmedUpdate() const { return _confirmedUpdate; }
    // For GO_BACK: NIVALO_REASON_SELF_CHECK when the check said no, the catalog was refused or the time ran out after
    // a welcome in the trial, NIVALO_REASON_NO_SERVER when it ran out without one (NivaloJournal.h).
    uint8_t reason() const;

private:
    bool _active = false;
    bool _hasCheck = false;
    bool _connected = false;
    uint32_t _connection = 0U;
    int64_t _openedAtMs = 0;
    bool _welcomedNow = false;
    bool _welcomedEver = false;
    NivaloTrialAnswer _answer = NIVALO_TRIAL_NOT_YET;
    bool _saidNo = false;
    bool _catalogRefused = false;
    bool _loopSeen = false;
    int64_t _firstLoopMs = 0;
    int64_t _lastLoopMs = 0;
    int64_t _retryAtMs = 0;
    bool _confirmedUpdate = false;
};

// What this start knows of the running image (section 11.5): the boot loader's record, read once at the start,
// before storage, the network and setup() (nivaloTrialStart(), NivaloTrial.cpp), and changed only by this SDK's own
// mark. A record that couldn't be read counts as unconfirmed, so the trial and its watchdog run; no later read
// turns it into settled.
enum NivaloImageRecord : uint8_t
{
    // Not on trial: no OTA data, a factory or test slot, no record names the running slot, or the record says
    // new, undefined, invalid or aborted (a boot loader without rollback leaves a new image new).
    NIVALO_RECORD_SETTLED = 0,
    // Pending verification: the boot loader goes back if the image restarts so.
    NIVALO_RECORD_PENDING,
    NIVALO_RECORD_VALID,
    // The records couldn't be read.
    NIVALO_RECORD_UNREADABLE
};

// One of the boot loader's two OTA data entries (ESP-IDF's esp_ota_select_entry_t), as NivaloTrial.cpp reads it
// from flash.
struct NivaloOtaEntry
{
    uint32_t seq;
    uint32_t state;
    // Its CRC matches (bootloader_common_ota_select_crc()).
    bool checkGood;
};
// esp_ota_img_states_t's pending verification and valid (NivaloTrial.cpp checks them against ESP-IDF's).
constexpr uint32_t NivaloOtaStatePending = 1U;
constexpr uint32_t NivaloOtaStateValid = 2U;
// The record of OTA slot runningSlot (from 0) of slots, as esp_ota_get_state_partition() finds it: the first entry,
// by position, whose CRC matches and that names the slot ((seq - 1) % slots). No such entry: settled.
NivaloImageRecord nivaloRecordFromEntries(const NivaloOtaEntry entries[2], uint32_t slots, uint32_t runningSlot);

class NivaloImageView
{
public:
    // The start's read. True: the image counts as unconfirmed (its trial runs, the watchdog stays armed).
    bool start(NivaloImageRecord record);
    NivaloImageState state() const { return _state; }
    // The record read at the start. Only an image known to be pending is marked invalid to go back; one whose
    // record couldn't be read is restarted, so a valid image is never marked invalid.
    bool knownPending() const { return _started == NIVALO_RECORD_PENDING; }
    // This SDK marked the image valid: markOk is the mark's own answer, readBack the record read after it. True,
    // and the image confirmed, only when both say valid; otherwise nothing is known (the caller restarts).
    bool marked(bool markOk, NivaloImageRecord readBack);

private:
    NivaloImageRecord _started = NIVALO_RECORD_SETTLED;
    NivaloImageState _state = NIVALO_IMAGE_SETTLED;
};

#endif

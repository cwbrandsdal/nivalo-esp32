#ifndef NIVALO_DEVICE_STORE_H
#define NIVALO_DEVICE_STORE_H

// Durable protocol state in its own NVS namespace ("nivalo-dev"). Wi-Fi changes, credential
// resets and factoryReset() of the provisioning store leave it alone (specs/cloud-mqtt-v1.1.md
// section 15): boot counter, command journal, OTA pending record and floor, capability catalog
// (with its settings' names), kept crash, settings. Every critical write is read back before it is
// relied on.
//
// The device identity is the journal's device ID. The catalog and the crash name the identity they
// belong to, and the pending update record counts only for a claimed record of the journal, so a new
// claim's journal is the record that decides: written first, it makes every record of the earlier
// identity count as none, also when a reset stops the claim before it erases them.
//
// The native NVS API is used, not Preferences: Preferences reports every lookup error as an
// absent key, and an unreadable floor or journal must never pass for a missing one. Only
// ESP_ERR_NVS_NOT_FOUND reads as NIVALO_STORE_MISSING; every other error is
// NIVALO_STORE_UNREADABLE.

#include <Arduino.h>
#include <nvs.h>

#if !defined(ESP_PLATFORM) || defined(NIVALO_VIRTUAL_BOARD)
// Host tests and the virtual board: what erasing the core's crash dump does (true: erased). NULL: nothing to erase.
extern bool (*nivaloTestEraseRawCrashDump)();
#endif

#include "NivaloCatalog.h"
#include "NivaloJournal.h"
#include "NivaloOtaPolicy.h"

enum NivaloIdentityAdmission
{
    // The journal and the boot counter belong to this device ID: keep them, write nothing.
    NIVALO_IDENTITY_KEEP = 0,
    // No protocol state on this unit at all: the developer fixture may initialize it.
    NIVALO_IDENTITY_FIRST_ENROLLMENT,
    // Missing or unreadable records, or another device ID's state. Nothing may be written; the
    // credentials are refused (claim the device instead).
    NIVALO_IDENTITY_REFUSED
};

class NivaloDeviceStore
{
public:
    bool begin();
    void end();

    NivaloStoreRead loadBoot(uint32_t *boot);
    bool writeBoot(uint32_t boot);

    NivaloStoreRead loadJournal(NivaloJournal *journal);
    bool writeJournal(const NivaloJournal &journal);

    NivaloStoreRead loadPending(NivaloPendingRecord *pending);
    bool writePending(const NivaloPendingRecord &pending);
    bool clearPending();

    // v1.2 (section 11.5): the reason a version on trial writes beside the pending record before it goes back
    // (NivaloWentBackReason, NivaloJournal.h), with the commandSeq of the update it counts for, in a key of its own
    // that a version without trial never reads.
    NivaloStoreRead loadTrialReason(uint32_t *commandSeq, uint8_t *reason);
    bool writeTrialReason(uint32_t commandSeq, uint8_t reason);
    bool clearTrialReason();
    // Before an image on trial is kept (section 11.5 step 5): a record as large as the journal, under a key of its
    // own that no version reads, with other bytes than it held, is written, read back and removed. True when all of
    // it worked. NVS takes a write of the bytes a record holds already without writing anything, so rewriting a
    // record as it is proves nothing.
    bool checkWrite();
    // While the running image is on trial (section 11.5 step 4) the catalog isn't stored: commitCatalog() answers
    // NIVALO_CATALOG_HELD for one it would store, so the version the board may go back to finds its own catalog.
    // Off once the image is confirmed.
    void holdCatalog(bool hold) { _catalogHeld = hold; }
    bool catalogHeld() const { return _catalogHeld; }

    // The committed floor of productId: OK with *floor; MISSING when none was committed for this
    // product (*floor 0); CORRUPT or UNREADABLE when a record may exist but cannot be read. Then
    // OTA must stay disabled and the record is left as it is for recovery.
    NivaloStoreRead loadFloor(const char *productId, uint32_t *floor);
    bool writeFloor(const char *productId, uint32_t floor);

    // Never write over a catalog that did not read OK or MISSING. With deviceId, a record of another
    // identity reads as MISSING; one that names none (from before v1.2) as this identity's. With the oldest retired
    // names beside the record, when it has any (NivaloCatalog.h); writeCatalog() writes them first, then the record.
    NivaloStoreRead loadCatalog(NivaloCatalogState *state);
    NivaloStoreRead loadCatalog(const char *deviceId, NivaloCatalogState *state);
    bool writeCatalog(const NivaloCatalogState &state);
    // v1.2: the settings' names beside the catalog record (NivaloCatalog.h), of deviceId's identity: a record of
    // another identity reads as MISSING. findCatalogSettings(): OK when a record of some identity is stored, MISSING
    // when none is, UNREADABLE when the lookup failed, which is never absence.
    NivaloStoreRead loadCatalogSettings(const char *deviceId, NivaloCatalogSettings *settings);
    NivaloStoreRead findCatalogSettings();
    // The catalog of deviceId's identity for the current registrations (sections 12.1, 15): planned
    // against stored (NULL when none was read, or another identity's), and durable before any packet
    // carries it when it is a new revision or names its identity for the first time. Leaves *next
    // owned by deviceId. NIVALO_CATALOG_INVALID with *storeFailed set when the write failed.
    // v1.2: with storedSettings and nextSettings as nivaloPlanCatalog() takes them; the settings' names are
    // written first when they change, so the record, written after them, decides: a record written before a
    // power cut plans the same names again from them.
    NivaloCatalogDecision commitCatalog(const char *deviceId, const NivaloCatalogSource &source,
                                        const NivaloCatalogState *stored, NivaloCatalogState *next, bool *storeFailed,
                                        const NivaloCatalogSettings *storedSettings = NULL,
                                        NivaloCatalogSettings *nextSettings = NULL);

    // v1.2: the two generations of the device's settings (NivaloSettings.h), each one blob: slot 0 or 1. They
    // name their identity, which their own format checks; the store only keeps the bytes.
    NivaloStoreRead loadSettings(uint8_t slot, uint8_t *data, size_t capacity, size_t *length);
    bool writeSettings(uint8_t slot, const uint8_t *data, size_t length);

    // The kept crash of deviceId's identity: a record of another identity reads as MISSING.
    NivaloStoreRead loadCrash(const char *deviceId, NivaloCrashRecord *crash);
    bool writeCrash(const NivaloCrashRecord &crash);
    bool clearCrash();

    // --- Identity (section 15) -------------------------------------------------------------------
    // The journal's high-water mark and the boot counter are the replay and presence history of a
    // device ID. Only an authoritative claim (a new device identity) may initialize them, or the
    // local developer fixture (off in every stock profile) on a unit with no protocol state.

    // USB credentials (nivalo.cli.provision.v1) for deviceId: KEEP only when the journal of
    // deviceId and the boot counter read back; anything else, an empty unit included, is REFUSED.
    // A board with empty NVS cannot prove that a supplied, previously used ID never executed.
    NivaloIdentityAdmission admitManualCredentials(const char *deviceId);
    // The one device ID admitManualCredentials() keeps, if any: the journal's, when the journal and the
    // boot counter read back and that ID is a UUID. False otherwise, with deviceId empty: no USB
    // credentials are admitted then. USB identification reports it (#48). Only reads.
    bool provisionableDeviceId(char (&deviceId)[sizeof(NivaloJournal::deviceId)]);
    // The compiled local developer fixture: as admitManualCredentials(), and FIRST_ENROLLMENT when
    // neither a journal nor a boot counter exists (both genuinely not found).
    NivaloIdentityAdmission admitDeveloperFixture(const char *deviceId);
    // After a claim of deviceId or an admitted fixture enrollment: a journal of deviceId that reads
    // back is kept, anything else is replaced by a fresh one (highWater 0); a readable boot
    // counter is kept, otherwise it starts at 0. The core's crash dump is erased first, every time; for a
    // new identity the pending update record goes too, then its journal is written, then the earlier
    // identity's catalog, crash and settings are erased. False (the claim fails) when any of it can't be done.
    // Idempotent, so an interrupted commit repeats it.
    bool initializeIdentity(const char *deviceId);
    // The journal of deviceId and the boot counter both read back.
    bool identityReady(const char *deviceId);

private:
    NivaloIdentityAdmission admit(const char *deviceId, bool allowFirstEnrollment);
    bool commit();
    bool writeBlob(const char *key, const uint8_t *data, size_t length);
    bool eraseKey(const char *key);
    // OK with *length bytes in data, MISSING, UNREADABLE, or CORRUPT when the stored blob is
    // empty or larger than capacity (no record of this format).
    NivaloStoreRead readBlob(const char *key, uint8_t *data, size_t capacity, size_t *length);
    // The record, with the names beside it or without.
    NivaloStoreRead readCatalog(NivaloCatalogState *state, bool withOlder);

    nvs_handle_t _handle = 0;
    bool _opened = false;
    bool _catalogHeld = false;
};

#endif

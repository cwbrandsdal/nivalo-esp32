#include "NivaloDeviceStore.h"

#include <new>
#include <string.h>

#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
#include <esp_core_dump.h>
#endif

#if !defined(ESP_PLATFORM) || defined(NIVALO_VIRTUAL_BOARD)
bool (*nivaloTestEraseRawCrashDump)() = NULL;
#endif

namespace
{
const char Namespace[] = "nivalo-dev";

// The core's crash dump in flash (none on the virtual board and the host, where a test may watch it).
bool eraseRawCrashDump()
{
#if defined(ESP_PLATFORM) && !defined(NIVALO_VIRTUAL_BOARD)
    size_t address = 0U, size = 0U;
    // A blank or missing partition reads as not found: nothing to erase.
    const esp_err_t found = esp_core_dump_image_get(&address, &size);
    if (found == ESP_ERR_NOT_FOUND)
    {
        return true;
    }
    return esp_core_dump_image_erase() == ESP_OK;
#else
    return nivaloTestEraseRawCrashDump == NULL || nivaloTestEraseRawCrashDump();
#endif
}
const char BootKey[] = "boot";
const char JournalKey[] = "journal";
const char PendingKey[] = "otaPending";
const char FloorKey[] = "otaFloor";
const char CatalogKey[] = "catalog";
const char CatalogSettingsKey[] = "catalogSet";
// The oldest of more than 16 retired names, beside the record (NivaloCatalog.h): one key for even revisions, one for odd.
// No version before 2.0.1 reads them.
const char *const CatalogOlderKeys[2] = {"catalogOld0", "catalogOld1"};
const char CrashKey[] = "crash";
const char *const SettingsKeys[2] = {"settings0", "settings1"};
const char TrialReasonKey[] = "otaTrial";
// Written and removed again by checkWrite(); no version reads it.
const char TrialCheckKey[] = "otaTrialCheck";

NivaloStoreRead readStatus(esp_err_t error)
{
    if (error == ESP_OK)
    {
        return NIVALO_STORE_OK;
    }
    // Only a genuine "not found" is absence; a failed lookup is not.
    return error == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
}
} // namespace

bool NivaloDeviceStore::begin()
{
    if (!_opened)
    {
        _opened = nvs_open(Namespace, NVS_READWRITE, &_handle) == ESP_OK;
    }
    return _opened;
}

void NivaloDeviceStore::end()
{
    if (_opened)
    {
        nvs_close(_handle);
        _opened = false;
    }
}

bool NivaloDeviceStore::commit()
{
    return nvs_commit(_handle) == ESP_OK;
}

bool NivaloDeviceStore::writeBlob(const char *key, const uint8_t *data, size_t length)
{
    if (!_opened || data == NULL || length == 0U)
    {
        return false;
    }
    if (nvs_set_blob(_handle, key, data, length) != ESP_OK || !commit())
    {
        return false;
    }
    uint8_t *check = new (std::nothrow) uint8_t[length];
    if (check == NULL)
    {
        return false;
    }
    size_t stored = 0U;
    const bool same = readBlob(key, check, length, &stored) == NIVALO_STORE_OK && stored == length &&
                      memcmp(check, data, length) == 0;
    delete[] check;
    return same;
}

NivaloStoreRead NivaloDeviceStore::readBlob(const char *key, uint8_t *data, size_t capacity, size_t *length)
{
    *length = 0U;
    if (!_opened)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    size_t stored = 0U;
    const NivaloStoreRead lookup = readStatus(nvs_get_blob(_handle, key, NULL, &stored));
    if (lookup != NIVALO_STORE_OK)
    {
        return lookup;
    }
    if (stored == 0U || stored > capacity)
    {
        return NIVALO_STORE_CORRUPT;
    }
    size_t read = stored;
    const esp_err_t error = nvs_get_blob(_handle, key, data, &read);
    if (error != ESP_OK || read != stored)
    {
        // The key was found a moment ago: a failed data read is never absence.
        return NIVALO_STORE_UNREADABLE;
    }
    *length = read;
    return NIVALO_STORE_OK;
}

NivaloStoreRead NivaloDeviceStore::loadBoot(uint32_t *boot)
{
    if (!_opened || boot == NULL)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    uint32_t value = 0U;
    const NivaloStoreRead read = readStatus(nvs_get_u32(_handle, BootKey, &value));
    if (read != NIVALO_STORE_OK)
    {
        return read;
    }
    *boot = value;
    return value == 0xFFFFFFFFUL ? NIVALO_STORE_CORRUPT : NIVALO_STORE_OK;
}

bool NivaloDeviceStore::writeBoot(uint32_t boot)
{
    uint32_t check = boot + 1U;
    return _opened && nvs_set_u32(_handle, BootKey, boot) == ESP_OK && commit() &&
           nvs_get_u32(_handle, BootKey, &check) == ESP_OK && check == boot;
}

NivaloStoreRead NivaloDeviceStore::loadJournal(NivaloJournal *journal)
{
    uint8_t blob[NivaloJournalBlobBytes];
    size_t length = 0U;
    const NivaloStoreRead read = readBlob(JournalKey, blob, sizeof(blob), &length);
    if (read != NIVALO_STORE_OK)
    {
        return read;
    }
    return nivaloDecodeJournal(blob, length, journal) ? NIVALO_STORE_OK : NIVALO_STORE_CORRUPT;
}

bool NivaloDeviceStore::writeJournal(const NivaloJournal &journal)
{
    uint8_t blob[NivaloJournalBlobBytes];
    const size_t length = nivaloEncodeJournal(journal, blob, sizeof(blob));
    return length > 0U && writeBlob(JournalKey, blob, length);
}

NivaloStoreRead NivaloDeviceStore::loadPending(NivaloPendingRecord *pending)
{
    uint8_t blob[NivaloPendingBlobBytes];
    size_t length = 0U;
    const NivaloStoreRead read = readBlob(PendingKey, blob, sizeof(blob), &length);
    if (read != NIVALO_STORE_OK)
    {
        return read;
    }
    return nivaloDecodePending(blob, length, pending) ? NIVALO_STORE_OK : NIVALO_STORE_CORRUPT;
}

bool NivaloDeviceStore::writePending(const NivaloPendingRecord &pending)
{
    uint8_t blob[NivaloPendingBlobBytes];
    const size_t length = nivaloEncodePending(pending, blob, sizeof(blob));
    return length > 0U && writeBlob(PendingKey, blob, length);
}

bool NivaloDeviceStore::eraseKey(const char *key)
{
    if (!_opened)
    {
        return false;
    }
    const esp_err_t erased = nvs_erase_key(_handle, key);
    if ((erased != ESP_OK && erased != ESP_ERR_NVS_NOT_FOUND) || !commit())
    {
        return false;
    }
    size_t length = 0U;
    return nvs_get_blob(_handle, key, NULL, &length) == ESP_ERR_NVS_NOT_FOUND;
}

bool NivaloDeviceStore::clearPending()
{
    return eraseKey(PendingKey);
}

NivaloStoreRead NivaloDeviceStore::loadTrialReason(uint32_t *commandSeq, uint8_t *reason)
{
    // The update's commandSeq (little endian), then the reason.
    uint8_t blob[5] = {0};
    size_t length = 0U;
    const NivaloStoreRead read = readBlob(TrialReasonKey, blob, sizeof(blob), &length);
    if (read != NIVALO_STORE_OK)
    {
        return read;
    }
    *commandSeq = (uint32_t)blob[0] | ((uint32_t)blob[1] << 8U) | ((uint32_t)blob[2] << 16U) | ((uint32_t)blob[3] << 24U);
    *reason = blob[4];
    return length == sizeof(blob) ? NIVALO_STORE_OK : NIVALO_STORE_CORRUPT;
}

bool NivaloDeviceStore::writeTrialReason(uint32_t commandSeq, uint8_t reason)
{
    const uint8_t blob[5] = {(uint8_t)(commandSeq & 0xFFU), (uint8_t)((commandSeq >> 8U) & 0xFFU),
                             (uint8_t)((commandSeq >> 16U) & 0xFFU), (uint8_t)((commandSeq >> 24U) & 0xFFU), reason};
    return writeBlob(TrialReasonKey, blob, sizeof(blob));
}

bool NivaloDeviceStore::clearTrialReason()
{
    return eraseKey(TrialReasonKey);
}

bool NivaloDeviceStore::checkWrite()
{
    // Each byte the complement of the one stored, if a check left one behind; else a pattern.
    uint8_t blob[NivaloJournalBlobBytes];
    size_t length = 0U;
    const NivaloStoreRead read = readBlob(TrialCheckKey, blob, sizeof(blob), &length);
    if (read == NIVALO_STORE_UNREADABLE)
    {
        return false;
    }
    for (size_t i = 0U; i < sizeof(blob); i++)
    {
        blob[i] = read == NIVALO_STORE_OK && i < length ? (uint8_t)~blob[i] : (uint8_t)(0xA5U ^ i);
    }
    return writeBlob(TrialCheckKey, blob, sizeof(blob)) && eraseKey(TrialCheckKey);
}

NivaloStoreRead NivaloDeviceStore::loadFloor(const char *productId, uint32_t *floor)
{
    *floor = 0U;
    uint8_t blob[NivaloFloorBlobBytes];
    size_t length = 0U;
    const NivaloStoreRead read = readBlob(FloorKey, blob, sizeof(blob), &length);
    if (read != NIVALO_STORE_OK)
    {
        return read;
    }
    NivaloFloorRecord record;
    if (!nivaloDecodeFloor(blob, length, &record))
    {
        return NIVALO_STORE_CORRUPT;
    }
    if (productId == NULL || strcmp(record.productId, productId) != 0)
    {
        // The floor of another product (a USB flash into the other environment).
        return NIVALO_STORE_MISSING;
    }
    *floor = record.floor;
    return NIVALO_STORE_OK;
}

bool NivaloDeviceStore::writeFloor(const char *productId, uint32_t floor)
{
    if (!nivaloIsUuid(productId))
    {
        return false;
    }
    NivaloFloorRecord record;
    memcpy(record.productId, productId, sizeof(record.productId));
    record.floor = floor;
    uint8_t blob[NivaloFloorBlobBytes];
    const size_t length = nivaloEncodeFloor(record, blob, sizeof(blob));
    return length > 0U && writeBlob(FloorKey, blob, length);
}

NivaloStoreRead NivaloDeviceStore::loadCatalog(NivaloCatalogState *state)
{
    return readCatalog(state, true);
}

NivaloStoreRead NivaloDeviceStore::readCatalog(NivaloCatalogState *state, bool withOlder)
{
    uint8_t *blob = new (std::nothrow) uint8_t[NivaloCatalogBlobBytes];
    if (blob == NULL)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    size_t length = 0U;
    NivaloStoreRead result = readBlob(CatalogKey, blob, NivaloCatalogBlobBytes, &length);
    if (result == NIVALO_STORE_OK && !nivaloDecodeCatalog(blob, length, state))
    {
        result = NIVALO_STORE_CORRUPT;
    }
    // A full record may have its oldest retired names beside it; one with room left, or one from before v1.2, has none.
    // Names beside it that can't be read now are never taken as none, which could lose a remove: read again. Ones that
    // can't be decoded, or belong to another record, count as none: the oldest go (section 12.4).
    if (result == NIVALO_STORE_OK && withOlder && state->retiredCount == NivaloCatalogRecordRetired &&
        state->owner[0] != '\0')
    {
        const uint32_t recordCrc = nivaloCatalogRecordCrc(blob, length);
        size_t olderLength = 0U;
        const NivaloStoreRead older = readBlob(CatalogOlderKeys[nivaloCatalogOlderSlot(state->revision)], blob,
                                               NivaloCatalogOlderBlobBytes, &olderLength);
        if (older == NIVALO_STORE_UNREADABLE)
        {
            result = NIVALO_STORE_UNREADABLE;
        }
        else if (older == NIVALO_STORE_OK)
        {
            (void)nivaloAddOlderRetired(blob, olderLength, recordCrc, state);
        }
    }
    delete[] blob;
    return result;
}

NivaloStoreRead NivaloDeviceStore::loadCatalog(const char *deviceId, NivaloCatalogState *state)
{
    // Read into the caller's object: one copy of the state in the whole chain.
    const NivaloStoreRead read = loadCatalog(state);
    if (read != NIVALO_STORE_OK)
    {
        return read;
    }
    if (deviceId == NULL || (state->owner[0] != '\0' && strcmp(state->owner, deviceId) != 0))
    {
        // Another identity's catalog counts as none (section 15).
        return NIVALO_STORE_MISSING;
    }
    if (state->owner[0] == '\0')
    {
        // A record from before v1.2 is this identity's only when the journal is: else it counts as none, and
        // nothing of it is ever sent. A journal that can't be read now proves nothing either way: the record is
        // unreadable too, so the refresh reads again instead of writing a first revision over it.
        NivaloJournal journal;
        const NivaloStoreRead journalRead = loadJournal(&journal);
        if (journalRead == NIVALO_STORE_UNREADABLE)
        {
            return NIVALO_STORE_UNREADABLE;
        }
        if (journalRead != NIVALO_STORE_OK || strcmp(journal.deviceId, deviceId) != 0)
        {
            return NIVALO_STORE_MISSING;
        }
    }
    return NIVALO_STORE_OK;
}

NivaloStoreRead NivaloDeviceStore::loadCatalogSettings(const char *deviceId, NivaloCatalogSettings *settings)
{
    uint8_t *blob = new (std::nothrow) uint8_t[NivaloCatalogSettingsBlobBytes];
    if (blob == NULL)
    {
        return NIVALO_STORE_UNREADABLE;
    }
    size_t length = 0U;
    NivaloStoreRead result = readBlob(CatalogSettingsKey, blob, NivaloCatalogSettingsBlobBytes, &length);
    if (result == NIVALO_STORE_OK && !nivaloDecodeCatalogSettings(blob, length, settings))
    {
        result = NIVALO_STORE_CORRUPT;
    }
    delete[] blob;
    if (result == NIVALO_STORE_OK && (deviceId == NULL || strcmp(settings->owner, deviceId) != 0))
    {
        // Another identity's names count as none (section 15).
        return NIVALO_STORE_MISSING;
    }
    return result;
}

NivaloStoreRead NivaloDeviceStore::findCatalogSettings()
{
    size_t length = 0U;
    return _opened ? readStatus(nvs_get_blob(_handle, CatalogSettingsKey, NULL, &length)) : NIVALO_STORE_UNREADABLE;
}

NivaloStoreRead NivaloDeviceStore::loadSettings(uint8_t slot, uint8_t *data, size_t capacity, size_t *length)
{
    return slot < 2U ? readBlob(SettingsKeys[slot], data, capacity, length) : NIVALO_STORE_UNREADABLE;
}

bool NivaloDeviceStore::writeSettings(uint8_t slot, const uint8_t *data, size_t length)
{
    return slot < 2U && writeBlob(SettingsKeys[slot], data, length);
}

NivaloCatalogDecision NivaloDeviceStore::commitCatalog(const char *deviceId, const NivaloCatalogSource &source,
                                                      const NivaloCatalogState *stored, NivaloCatalogState *next,
                                                      bool *storeFailed, const NivaloCatalogSettings *storedSettings,
                                                      NivaloCatalogSettings *nextSettings)
{
    *storeFailed = false;
    const NivaloCatalogDecision decision = nivaloPlanCatalog(source, stored, next, storedSettings, nextSettings);
    if (decision != NIVALO_CATALOG_CHANGED && decision != NIVALO_CATALOG_UNCHANGED)
    {
        return decision;
    }
    // The settings' names beside the record change too (a new one, one retired), or are there for the first time.
    bool besides = false;
    if (nextSettings != NULL)
    {
        memcpy(nextSettings->owner, deviceId, sizeof(nextSettings->owner));
        const bool same = storedSettings != NULL && memcmp(storedSettings, nextSettings, sizeof(*nextSettings)) == 0;
        const bool none = storedSettings == NULL && nextSettings->liveCount == 0U && nextSettings->retiredCount == 0U;
        besides = !same && !none;
    }
    // A record from before v1.2 names no identity: its first start names it.
    const bool named = strcmp(next->owner, deviceId) == 0;
    memcpy(next->owner, deviceId, sizeof(next->owner));
    const bool store = decision == NIVALO_CATALOG_CHANGED || !named;
    if ((store || besides) && _catalogHeld)
    {
        // On trial: nothing is stored or published until the image is confirmed, the settings' names neither.
        return NIVALO_CATALOG_HELD;
    }
    if (besides)
    {
        // The names beside the record first: a cut before the record plans them again, the same way.
        uint8_t *blob = new (std::nothrow) uint8_t[NivaloCatalogSettingsBlobBytes];
        const size_t length = blob == NULL ? 0U : nivaloEncodeCatalogSettings(*nextSettings, blob, NivaloCatalogSettingsBlobBytes);
        const bool written = length > 0U && writeBlob(CatalogSettingsKey, blob, length);
        delete[] blob;
        if (!written)
        {
            *storeFailed = true;
            return NIVALO_CATALOG_INVALID;
        }
    }
    if (store && !writeCatalog(*next))
    {
        *storeFailed = true;
        return NIVALO_CATALOG_INVALID;
    }
    return decision;
}

NivaloStoreRead NivaloDeviceStore::loadCrash(const char *deviceId, NivaloCrashRecord *crash)
{
    uint8_t blob[NivaloCrashBlobBytes];
    size_t length = 0U;
    const NivaloStoreRead read = readBlob(CrashKey, blob, sizeof(blob), &length);
    if (read != NIVALO_STORE_OK)
    {
        return read;
    }
    NivaloCrashRecord stored;
    if (!nivaloDecodeCrash(blob, length, &stored))
    {
        return NIVALO_STORE_CORRUPT;
    }
    if (deviceId == NULL || strcmp(stored.owner, deviceId) != 0)
    {
        return NIVALO_STORE_MISSING;
    }
    *crash = stored;
    return NIVALO_STORE_OK;
}

bool NivaloDeviceStore::writeCrash(const NivaloCrashRecord &crash)
{
    uint8_t blob[NivaloCrashBlobBytes];
    const size_t length = nivaloEncodeCrash(crash, blob, sizeof(blob));
    return length > 0U && writeBlob(CrashKey, blob, length);
}

bool NivaloDeviceStore::clearCrash()
{
    return eraseKey(CrashKey);
}

bool NivaloDeviceStore::writeCatalog(const NivaloCatalogState &state)
{
    uint8_t *blob = new (std::nothrow) uint8_t[NivaloCatalogBlobBytes + NivaloCatalogOlderBlobBytes];
    if (blob == NULL)
    {
        return false;
    }
    const size_t length = nivaloEncodeCatalog(state, blob, NivaloCatalogBlobBytes);
    bool written = length > 0U;
    if (written && state.retiredCount > NivaloCatalogRecordRetired)
    {
        // The oldest retired names first, under the key of the new revision: the record stored now has its own under
        // the other one (a new revision is the stored one's plus one), so a cut before the record leaves that record
        // whole. The record, written last, decides.
        uint8_t *older = blob + NivaloCatalogBlobBytes;
        const size_t olderLength =
            nivaloEncodeCatalogOlder(state, nivaloCatalogRecordCrc(blob, length), older, NivaloCatalogOlderBlobBytes);
        written = olderLength > 0U &&
                  writeBlob(CatalogOlderKeys[nivaloCatalogOlderSlot(state.revision)], older, olderLength);
    }
    written = written && writeBlob(CatalogKey, blob, length);
    delete[] blob;
    return written;
}

NivaloIdentityAdmission NivaloDeviceStore::admit(const char *deviceId, bool allowFirstEnrollment)
{
    if (!begin() || !nivaloIsUuid(deviceId))
    {
        return NIVALO_IDENTITY_REFUSED;
    }
    NivaloJournal journal;
    const NivaloStoreRead journalRead = loadJournal(&journal);
    uint32_t boot = 0U;
    const NivaloStoreRead bootRead = loadBoot(&boot);
    if (journalRead == NIVALO_STORE_OK && strcmp(journal.deviceId, deviceId) == 0)
    {
        // Same device ID: its history stays. Without a readable boot counter it must not connect,
        // and reseeding it could repeat presence epochs.
        return bootRead == NIVALO_STORE_OK ? NIVALO_IDENTITY_KEEP : NIVALO_IDENTITY_REFUSED;
    }
    if (allowFirstEnrollment && journalRead == NIVALO_STORE_MISSING && bootRead == NIVALO_STORE_MISSING)
    {
        return NIVALO_IDENTITY_FIRST_ENROLLMENT;
    }
    // Lost or unreadable records, or another device ID's history: manually supplied credentials
    // cannot prove that this device ID never executed anything.
    return NIVALO_IDENTITY_REFUSED;
}

NivaloIdentityAdmission NivaloDeviceStore::admitManualCredentials(const char *deviceId)
{
    return admit(deviceId, false);
}

bool NivaloDeviceStore::provisionableDeviceId(char (&deviceId)[sizeof(NivaloJournal::deviceId)])
{
    // admit()'s reads and checks, in its order, for the ID it would keep. The journal's decoder refuses an ID
    // that isn't a UUID already; it is checked again here, as admit() checks a request's.
    deviceId[0] = '\0';
    if (!begin())
    {
        return false;
    }
    NivaloJournal journal;
    const NivaloStoreRead journalRead = loadJournal(&journal);
    uint32_t boot = 0U;
    const NivaloStoreRead bootRead = loadBoot(&boot);
    if (journalRead != NIVALO_STORE_OK || bootRead != NIVALO_STORE_OK ||
        !nivaloIsUuid(journal.deviceId, strnlen(journal.deviceId, sizeof(journal.deviceId))))
    {
        return false;
    }
    memcpy(deviceId, journal.deviceId, sizeof(deviceId));
    return true;
}

NivaloIdentityAdmission NivaloDeviceStore::admitDeveloperFixture(const char *deviceId)
{
    return admit(deviceId, true);
}

// The readings log of a new identity starts over (NivaloSpool.cpp sets it on a board; NULL on the host).
bool (*nivaloStartOverReadings)(const char *deviceId) = NULL;

bool NivaloDeviceStore::initializeIdentity(const char *deviceId)
{
    if (!begin() || !nivaloIsUuid(deviceId))
    {
        return false;
    }
    // A record whose read failed is never written over: it may read back on a later attempt.
    NivaloJournal journal;
    const NivaloStoreRead journalRead = loadJournal(&journal);
    uint32_t boot = 0U;
    const NivaloStoreRead bootRead = loadBoot(&boot);
    if (journalRead == NIVALO_STORE_UNREADABLE || bootRead == NIVALO_STORE_UNREADABLE)
    {
        return false;
    }
    const bool keep = journalRead == NIVALO_STORE_OK && strcmp(journal.deviceId, deviceId) == 0;
    // The core dump of a crash the earlier owner never reported, which the next start would otherwise record
    // under this identity. Also when a claim cut short is done again.
    if (!eraseRawCrashDump())
    {
        return false;
    }
    if (!keep)
    {
        // Before the new identity, what would otherwise outlive a reset between the two steps below: the
        // pending update record (its format stays: a version that went back reads it); a catalog from before
        // v1.2, which names no identity and would count as the new one's, so it is named for the journal it
        // was written under; and a damaged catalog, or one whose identity can't be read, which no identity can
        // use. The state is 2.7 KB: on the heap, not on the claim's stack.
        if (!clearPending())
        {
            return false;
        }
        NivaloCatalogState *catalog = new (std::nothrow) NivaloCatalogState;
        if (catalog == NULL)
        {
            return false;
        }
        // The record alone: its oldest retired names go with it below.
        const NivaloStoreRead catalogRead = readCatalog(catalog, false);
        const bool earlierIdentity = journalRead == NIVALO_STORE_OK && nivaloIsUuid(journal.deviceId);
        bool cleared = catalogRead != NIVALO_STORE_UNREADABLE;
        if (cleared && catalogRead == NIVALO_STORE_OK && catalog->owner[0] == '\0' && earlierIdentity)
        {
            memcpy(catalog->owner, journal.deviceId, sizeof(catalog->owner));
            cleared = writeCatalog(*catalog);
        }
        else if (cleared && ((catalogRead == NIVALO_STORE_OK && catalog->owner[0] == '\0') ||
                             catalogRead == NIVALO_STORE_CORRUPT))
        {
            cleared = eraseKey(CatalogKey);
        }
        delete catalog;
        // The new identity first (the record that decides), then what belonged to the earlier one: its catalog, its
        // crash, its settings' names and settings, and its stored readings (which a start cut short starts over at the
        // next start too). The settings' names and the settings name their identity, so a cut before they are erased
        // leaves nothing usable.
        if (!cleared || !writeJournal(nivaloFreshJournal(deviceId)) || !eraseKey(CatalogKey) ||
            !eraseKey(CatalogOlderKeys[0]) || !eraseKey(CatalogOlderKeys[1]) || !eraseKey(CrashKey) ||
            !eraseKey(CatalogSettingsKey) || !eraseKey(SettingsKeys[0]) || !eraseKey(SettingsKeys[1]) ||
            (nivaloStartOverReadings != NULL && !nivaloStartOverReadings(deviceId)))
        {
            return false;
        }
    }
    if (bootRead != NIVALO_STORE_OK && !writeBoot(0U))
    {
        return false;
    }
    return identityReady(deviceId);
}

bool NivaloDeviceStore::identityReady(const char *deviceId)
{
    if (!begin() || !nivaloIsUuid(deviceId))
    {
        return false;
    }
    NivaloJournal journal;
    uint32_t boot = 0U;
    return loadJournal(&journal) == NIVALO_STORE_OK && strcmp(journal.deviceId, deviceId) == 0 &&
           loadBoot(&boot) == NIVALO_STORE_OK;
}

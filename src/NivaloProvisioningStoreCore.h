#ifndef NIVALO_PROVISIONING_STORE_CORE_H
#define NIVALO_PROVISIONING_STORE_CORE_H

// What NivaloProvisioning reads and writes in NVS, and the operations begin() and USB
// provisioning recovery run on it: the code of nivalo-esp32 main at 15a7fbd, as templates over the
// Preferences type. The device instantiates them with Arduino Preferences; the host tests
// instantiate the same code with a model of it and compare it, NVS call for NVS call, with a copy
// of main (tests/host/main_15a7fbd_provisioning.h). Deliberate changes (issue #44): load() uses a
// saved slot only when the selector names it, never slot A by default, and commit() writes no slot
// when the selector is there but can't be read (see both). And issue #82: a read commit() makes that
// fails is made again, a few times, and a commit whose selector was written but can't be read back
// is reported as unconfirmed, not as failed (see commit()); a selector that is there but can't be
// read at boot is a storage fault, not a missing one (see load()).

#include <new>
#include <nvs.h>
#include <string.h>

#ifdef ARDUINO
#include <sdkconfig.h>
#endif
#if defined(CONFIG_NVS_ENCRYPTION)
#include <esp_flash_encrypt.h>
#include <esp_partition.h>
#endif

#include "NivaloBuildConfig.h"
#include "NivaloCliProvisioningPolicy.h"
#include "NivaloCliTransaction.h"
#include "NivaloCredentials.h"
#include "NivaloDeviceStore.h"
#include "NivaloJournal.h"
#include "NivaloSessionEnvironment.h"
#include "NivaloWipe.h"

static const char NivaloCliStageTombstone[] = "superseded";
// The default commit() reads the selector with: never a stored selector (commit() writes only A or
// B), so getting it back means the read returned nothing.
static const char NivaloSelectorUnread[] = "<unread>";
// How many times commit() reads the selector, and once it is written what it committed, before it
// gives up (#82): NVS reads can fail now and then, and every attempt after the first is made only
// after a read that failed, so a commit whose reads succeed makes main's calls.
static const unsigned NivaloCommitReadAttempts = 3U;
static const char NivaloPendingClaimTombstone[] = "superseded";
// The device's pending claim key. Firmware before it used "pending" and never reads this one, so it
// cannot resend an attempt made for another environment after a downgrade.
static const char NivaloPendingClaimKey[] = "pendingV2";
static const char NivaloOlderPendingClaimKey[] = "pending";

// Whether key's string can be read in full, without keeping its text (a credential slot's is
// secret): OK when it can (an empty string included), MISSING when it isn't there (also how NVS
// reads an entry it erased after a failed CRC check), UNREADABLE when the namespace, the lookup or
// the data read fails, or the buffer can't be had (then *outOfMemory, when given, is set).
inline NivaloStoreRead nivaloNvsStringReadable(const char *space, const char *key, bool *outOfMemory = NULL)
{
    nvs_handle_t handle = 0;
    const esp_err_t opened = nvs_open(space, NVS_READONLY, &handle);
    if (opened != ESP_OK) return opened == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
    size_t length = 0U;
    const esp_err_t lookup = nvs_get_str(handle, key, NULL, &length);
    NivaloStoreRead result = lookup == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
    if (lookup == ESP_OK && length > 0U)
    {
        char *buffer = new (std::nothrow) char[length];
        if (buffer != NULL)
        {
            size_t read = length;
            if (nvs_get_str(handle, key, buffer, &read) == ESP_OK && read == length) result = NIVALO_STORE_OK;
            nivaloWipe(buffer, length);
            delete[] buffer;
        }
        else if (outOfMemory != NULL)
            *outOfMemory = true;
    }
    nvs_close(handle);
    return result;
}

// A string of the namespace, read with the native API: Preferences reports a failed read as an
// absent key. Only ESP_ERR_NVS_NOT_FOUND is MISSING.
inline NivaloStoreRead nivaloReadNvsString(const char *space, const char *key, String &value, bool *outOfMemory = NULL)
{
    nvs_handle_t handle = 0;
    const esp_err_t opened = nvs_open(space, NVS_READONLY, &handle);
    if (opened != ESP_OK) return opened == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
    size_t length = 0U;
    const esp_err_t lookup = nvs_get_str(handle, key, NULL, &length);
    NivaloStoreRead result = lookup == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
    if (lookup == ESP_OK && length > 0U)
    {
        char *buffer = new (std::nothrow) char[length];
        if (buffer != NULL)
        {
            size_t read = length;
            if (nvs_get_str(handle, key, buffer, &read) == ESP_OK && read == length && buffer[length - 1U] == '\0')
            {
                value = buffer;
                // A failed String allocation is a failed read too.
                result = value.length() == length - 1U ? NIVALO_STORE_OK : NIVALO_STORE_UNREADABLE;
                if (result != NIVALO_STORE_OK && outOfMemory != NULL) *outOfMemory = true;
            }
            nivaloWipe(buffer, length);
            delete[] buffer;
        }
        else if (outOfMemory != NULL)
            *outOfMemory = true;
    }
    nvs_close(handle);
    return result;
}

// Whether key holds a non-empty string, without copying it out (a credential slot's text is
// secret): OK when it does; MISSING when it holds nothing, which is also how NVS reads an entry it
// erased after a failed CRC check; UNREADABLE when the namespace or the lookup fails. Native, so a
// missing key logs nothing.
inline NivaloStoreRead nivaloNvsStringPresent(const char *space, const char *key)
{
    nvs_handle_t handle = 0;
    const esp_err_t opened = nvs_open(space, NVS_READONLY, &handle);
    if (opened != ESP_OK) return opened == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
    size_t length = 0U;
    const esp_err_t lookup = nvs_get_str(handle, key, NULL, &length);
    nvs_close(handle);
    if (lookup == ESP_ERR_NVS_NOT_FOUND) return NIVALO_STORE_MISSING;
    if (lookup != ESP_OK) return NIVALO_STORE_UNREADABLE;
    // The length counts the terminating NUL.
    return length > 1U ? NIVALO_STORE_OK : NIVALO_STORE_MISSING;
}

// Whether Preferences actually writes encrypted NVS. The flash-encryption eFuse alone says
// nothing about it: NVS is never flash-encrypted, it needs NVS encryption with an nvs_keys
// partition, which the Arduino-ESP32 2.0.17 prebuilt SDK does not enable.
inline bool nivaloNvsEncrypted()
{
#if defined(CONFIG_NVS_ENCRYPTION)
    return esp_flash_encryption_enabled() &&
           esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS_KEYS, NULL) != NULL;
#else
    return false;
#endif
}

// NivaloProvisioningStore's NVS part: main's methods, with _preferences and _opened public.
template <typename Preferences>
class NivaloProvisioningStoreCore
{
public:
    Preferences _preferences;
    bool _opened = false;
    bool _protected = false;

    bool begin(bool allowPlaintextNvs)
    {
        _protected = nivaloNvsEncrypted();
        if (!_protected && !allowPlaintextNvs) return false;
        _opened = _preferences.begin("nivalo-prov", false);
        return _opened;
    }
    bool storageProtected() const { return _protected; }

    // Why the last load() used no saved credentials although some are saved, for reporting only.
    enum UnusedSlots
    {
        SLOTS_USED_OR_NONE_SAVED = 0,
        // A slot holds something, but the selector is missing (or empty, or unreadable).
        SELECTOR_MISSING,
        // A slot holds something, but the selector is neither A nor B.
        SELECTOR_INVALID,
        // The selector names a slot that holds nothing or can't be read.
        SELECTED_SLOT_MISSING,
        // The selector is there but can't be read, even read again (#82): it may name a committed
        // slot, so the start stops (NivaloProvisioningBoot::STORAGE_FAULT) rather than use none.
        SELECTOR_UNREADABLE
    };

    // For reporting only, set from what the last load() and loadCliStaged() already hold (no
    // copy, no second read): the slot load() read and whether it held text that did not parse,
    // why it used no slot, and whether the USB stage held text that is neither a stage nor its
    // tombstone.
    const char *_loadedSlot = "slotA";
    bool _loadedUnparsed = false;
    UnusedSlots _unusedSlots = SLOTS_USED_OR_NONE_SAVED;
    bool _cliStageUnparsed = false;
    // The last commit() wrote nothing because the selector is there but couldn't be read.
    bool _commitSelectorUnreadable = false;
    // The last commit() wrote the selector but couldn't read it, or the credentials it names, back
    // (#82): the board may be committed to the new slot, so its caller must not take it for an
    // unclaimed one. A restart reads the store again and finishes from what it finds.
    bool _commitUnconfirmed = false;
    // Why the last commit() failed where the board may hold committed credentials (the selector
    // unreadable, or the commit unconfirmed), in words for the one line that reports it; NULL otherwise.
    const char *_commitFault = NULL;
    // The last load() couldn't read the selector, or the slot it names, though it is there (#82): not
    // the same as no credentials. A start stops on it (NivaloProvisioningBoot::STORAGE_FAULT).
    bool _loadReadFailed = false;
    bool loadReadFailed() const { return _loadReadFailed; }
    // The last failed read of the gate or of the pending claim failed for want of memory, not storage.
    mutable bool _readOutOfMemory = false;

    // The selector is the commit point: commit() switches it only once the new slot reads back, so
    // the slot it names is the current one, and only that slot is used. Without a selector this
    // start can read as A or B (missing, which is also how NVS reads an entry it erased after a
    // failed CRC check; unreadable; or another value) neither slot is proven current: the other
    // could be older, or newer and never committed. So neither is used, whatever they hold, and the
    // board starts as one without credentials (a pending claim continues; otherwise setup opens)
    // rather than connecting with credentials that may be stale. Nothing is erased: a claim or a
    // USB provision commits again and writes a selector. (main 15a7fbd read slot A then.)
    //
    // Issue #82: a selector that is there but whose read failed is read again (natively, so nothing
    // more is logged). One that still can't be read isn't taken for a missing one: it may name a
    // committed slot, so load() reports it (_selectorUnreadable) and the start stops.
    bool load(NivaloRuntimeCredentials &credentials)
    {
        _loadedUnparsed = false;
        _unusedSlots = SLOTS_USED_OR_NONE_SAVED;
        _loadReadFailed = false;
        if (!_opened) return false;
        String active = _preferences.getString("active", "");
        if (active.length() == 0U && nivaloNvsStringPresent("nivalo-prov", "active") != NIVALO_STORE_MISSING &&
            !readSelectorAgain(active))
        {
            _loadReadFailed = true;
            _unusedSlots = SELECTOR_UNREADABLE;
            return false;
        }
        if (active != "A" && active != "B")
        {
            // A fresh or erased board has neither slot: nothing to report.
            const bool saved = nivaloNvsStringPresent("nivalo-prov", "slotA") != NIVALO_STORE_MISSING ||
                               nivaloNvsStringPresent("nivalo-prov", "slotB") != NIVALO_STORE_MISSING;
            if (saved) _unusedSlots = active.length() == 0U ? SELECTOR_MISSING : SELECTOR_INVALID;
            return false;
        }
        _loadedSlot = active == "B" ? "slotB" : "slotA";
        String value = _preferences.getString(_loadedSlot, "");
        // Read nothing: a missing (or empty) slot, or one there whose read failed, which isn't the same
        // as no credentials (#82). Checked natively only then, so a slot that reads makes main's calls.
        if (value.length() == 0U && nivaloNvsStringPresent("nivalo-prov", _loadedSlot) != NIVALO_STORE_MISSING)
        {
            _loadReadFailed = true;
            _unusedSlots = SELECTED_SLOT_MISSING;
            return false;
        }
        // A parse that ran out of memory hasn't shown the slot to be anything but unread (#82).
        bool outOfMemory = false;
        const bool loaded = value.length() > 0U && NivaloCredentialRecords::parseCredentials(value, credentials, &outOfMemory);
        if (!loaded && outOfMemory)
        {
            _loadReadFailed = true;
            _readOutOfMemory = true;
            return false;
        }
        _loadedUnparsed = !loaded && value.length() > 0U;
        if (value.length() == 0U) _unusedSlots = SELECTED_SLOT_MISSING;
        return loaded;
    }
    // main's commit: the slot the selector doesn't name is written and read back, then the selector
    // switches to it. One change: a selector that is there but can't be read may name either slot,
    // so writing "the other one" could overwrite the live credentials, and a reset before the
    // selector write would leave the replacement looking committed. Then nothing is written and the
    // commit fails. A missing selector (a fresh or erased board, or an entry NVS erased after a failed
    // CRC check) is main's A, as before.
    //
    // Issue #82: a selector that is there but unread is read again before the commit refuses. Once
    // the selector is written, the board may be committed to the new slot: a read-back that fails is
    // made again, and a commit that still can't confirm the selector and the credentials it names
    // returns false with _commitUnconfirmed set, so the claim is never taken for one that failed.
    // Each first read is main's; the selector's repeated reads are native, so they log nothing more.
    bool commit(const NivaloRuntimeCredentials &credentials)
    {
        _commitSelectorUnreadable = false;
        _commitUnconfirmed = false;
        _commitFault = NULL;
        if (!_opened || !credentials.valid()) return false;
        String current = _preferences.getString("active", NivaloSelectorUnread);
        if (current == NivaloSelectorUnread)
        {
            if (nivaloNvsStringPresent("nivalo-prov", "active") == NIVALO_STORE_MISSING)
                current = "A";
            else if (!readSelectorAgain(current))
            {
                _commitSelectorUnreadable = true;
                _commitFault = "the slot selector can't be read, so nothing was written";
                return false;
            }
        }
        const char *next = current == "A" ? "B" : "A";
        const char *key = next[0] == 'B' ? "slotB" : "slotA";
        String encoded = NivaloCredentialRecords::serializeCredentials(credentials);
        if (_preferences.putString(key, encoded) != encoded.length() || _preferences.getString(key, "") != encoded)
            return false;
        if (_preferences.putString("active", next) != 1U) return false;
        String selected = _preferences.getString("active", "");
        if (selected != next && !readSelectorAgain(selected)) selected = "";
        NivaloRuntimeCredentials committed;
        bool loaded = selected == next && load(committed);
        for (unsigned attempt = 1U; selected == next && !loaded && attempt < NivaloCommitReadAttempts; ++attempt)
            loaded = load(committed);
        if (loaded && NivaloCredentialRecords::serializeCredentials(committed) == encoded) return true;
        _commitUnconfirmed = true;
        _commitFault = selected == next ? "the new credentials don't read back from the slot the selector names"
                                        : "the slot selector was switched but doesn't read back";
        return false;
    }
    // The selector read again after a read that failed, up to NivaloCommitReadAttempts reads in all.
    bool readSelectorAgain(String &selector)
    {
        for (unsigned attempt = 1U; attempt < NivaloCommitReadAttempts; ++attempt)
            if (nivaloReadNvsString("nivalo-prov", "active", selector) == NIVALO_STORE_OK) return true;
        return false;
    }
    bool clear() { return _opened && _preferences.clear(); }
    // After clear(): whether every record it held reads as absent, so the erase is verified (#82).
    bool erased() const
    {
        const char *keys[] = {"active", "slotA", "slotB", NivaloPendingClaimKey, NivaloOlderPendingClaimKey, "cliStage"};
        for (size_t index = 0U; index < sizeof(keys) / sizeof(keys[0]); ++index)
            if (nivaloNvsStringPresent("nivalo-prov", keys[index]) != NIVALO_STORE_MISSING) return false;
        return true;
    }
    // The readability gate (#82): the first claim record that is there but can't be read, or NULL
    // when each reads or is absent. The records are what a start reads: the slot selector, both
    // credential slots, the pending claim's key and the older one it falls back to, and the USB
    // provisioning stage. A start goes on only when this is NULL (NivaloProvisioningBoot::decide(),
    // first of all), and a board the claim guard holds restarts only then
    // (NivaloProvisioning::checkClaimGuard()): one gate for both. Whether a record that reads is
    // also valid is the start's own rules, as before.
    const char *unreadableClaimRecord() const
    {
        const char *keys[] = {"active", "slotA", "slotB", _pendingKey, _olderPendingKey, "cliStage"};
        _readOutOfMemory = false;
        for (size_t index = 0U; index < sizeof(keys) / sizeof(keys[0]); ++index)
            if (keys[index] != NULL &&
                nivaloNvsStringReadable("nivalo-prov", keys[index], &_readOutOfMemory) == NIVALO_STORE_UNREADABLE)
                return keys[index];
        return NULL;
    }
    // Whether the last unreadable record (the gate's, or the pending claim's) failed for want of memory.
    bool readOutOfMemory() const { return _readOutOfMemory; }

    // The key of the pending claim: main's "pending" unless usePendingClaimKeys() set the
    // versioned one, with the older key read only when the versioned one holds nothing. The key a
    // record came from is the one clearPending() supersedes.
    const char *_pendingKey = "pending";
    const char *_olderPendingKey = NULL;
    const char *_pendingFrom = "pending";
    void usePendingClaimKeys(const char *key, const char *olderKey)
    {
        _pendingKey = key;
        _olderPendingKey = olderKey;
        _pendingFrom = key;
    }

    NivaloStoreRead loadPending(NivaloPendingClaimAttempt &a)
    {
        _pendingFrom = _pendingKey;
        NivaloStoreRead read = loadPendingFrom(_pendingKey, a);
        if (read == NIVALO_STORE_MISSING && _olderPendingKey != NULL)
        {
            _pendingFrom = _olderPendingKey;
            read = loadPendingFrom(_olderPendingKey, a);
        }
        return read;
    }
    NivaloStoreRead loadPendingFrom(const char *key, NivaloPendingClaimAttempt &a)
    {
        a = NivaloPendingClaimAttempt();
        if (!_opened) return NIVALO_STORE_UNREADABLE;
        String encoded;
        _readOutOfMemory = false;
        const NivaloStoreRead read = nivaloReadNvsString("nivalo-prov", key, encoded, &_readOutOfMemory);
        if (read != NIVALO_STORE_OK) return read;
        // Superseded (cleared) is absent; anything else that does not parse is not. A parse that ran
        // out of memory hasn't shown it to be either: unread (#82).
        if (encoded == NivaloPendingClaimTombstone) return NIVALO_STORE_MISSING;
        bool outOfMemory = false;
        if (NivaloCredentialRecords::parsePending(encoded, a, &outOfMemory)) return NIVALO_STORE_OK;
        a = NivaloPendingClaimAttempt();
        if (outOfMemory)
        {
            _readOutOfMemory = true;
            return NIVALO_STORE_UNREADABLE;
        }
        return NIVALO_STORE_CORRUPT;
    }
    bool savePending(const NivaloPendingClaimAttempt &a)
    {
        if (!_opened || !a.valid()) return false;
        _pendingFrom = _pendingKey;
        String encoded = NivaloCredentialRecords::serializePending(a);
        return _preferences.putString(_pendingKey, encoded) == encoded.length() &&
               _preferences.getString(_pendingKey, "") == encoded;
    }
    bool clearPending()
    {
        if (!_opened) return false;
        const size_t length = sizeof(NivaloPendingClaimTombstone) - 1U;
        return _preferences.putString(_pendingFrom, NivaloPendingClaimTombstone) == length &&
               _preferences.getString(_pendingFrom, "") == NivaloPendingClaimTombstone;
    }
    // The USB provisioning stage: OK with one; MISSING without (absent, its tombstone, or text that is
    // no stage, which is ignored and kept as before); UNREADABLE when it is there but its read failed,
    // or its parse ran out of memory (#87), never taken for no stage. Preferences reads a failed read as
    // its default, and gives an empty, invalid String when it read the stage but couldn't allocate its
    // copy. So only a read that gave the tombstone, or nothing, is checked natively: a stage that reads
    // makes main's calls. Only a native NOT_FOUND is no stage there.
    NivaloStoreRead loadCliStaged(NivaloRuntimeCredentials &credentials)
    {
        _cliStageUnparsed = false;
        _readOutOfMemory = false;
        if (!_opened) return NIVALO_STORE_MISSING;
        String value = _preferences.getString("cliStage", NivaloCliStageTombstone);
        const bool copyLost = value.length() == 0U || value.c_str() == NULL;
        if (copyLost || value == NivaloCliStageTombstone)
        {
            const NivaloStoreRead read = nivaloReadNvsString("nivalo-prov", "cliStage", value, &_readOutOfMemory);
            if (read == NIVALO_STORE_UNREADABLE) return NIVALO_STORE_UNREADABLE;
            if (read == NIVALO_STORE_MISSING || value == NivaloCliStageTombstone) return NIVALO_STORE_MISSING;
            // Preferences read text it couldn't copy: memory, not storage. Unread, never taken for none.
            if (copyLost && value.length() > 0U)
            {
                _readOutOfMemory = true;
                return NIVALO_STORE_UNREADABLE;
            }
        }
        bool outOfMemory = false;
        if (NivaloCredentialRecords::parseCredentials(value, credentials, &outOfMemory)) return NIVALO_STORE_OK;
        credentials = NivaloRuntimeCredentials();
        if (outOfMemory)
        {
            _readOutOfMemory = true;
            return NIVALO_STORE_UNREADABLE;
        }
        _cliStageUnparsed = true;
        return NIVALO_STORE_MISSING;
    }
    bool stageCli(const NivaloRuntimeCredentials &credentials)
    {
        if (!_opened || !credentials.valid()) return false;
        const String encoded = NivaloCredentialRecords::serializeCredentials(credentials);
        return _preferences.putString("cliStage", encoded) == encoded.length() &&
               _preferences.getString("cliStage", "") == encoded;
    }
    bool clearCliStaged()
    {
        if (!_opened) return false;
        const size_t length = sizeof(NivaloCliStageTombstone) - 1U;
        return _preferences.putString("cliStage", NivaloCliStageTombstone) == length &&
               _preferences.getString("cliStage", "") == NivaloCliStageTombstone;
    }
};

// Before boot recovery (NivaloProvisioningBoot::decide()), which would commit an interrupted USB
// provision and supersede the pending claim: a stage whose session this build must not use
// (NivaloSessionEnvironment.h) is discarded instead, and the active credentials stay as they are.
// A developer build reads nothing here, so its boot is main's.
enum NivaloCliStageAdmission
{
    NIVALO_CLI_STAGE_NONE_OR_KEPT = 0,
    NIVALO_CLI_STAGE_DISCARDED,
    // The stage could not be discarded: boot must stop before recovery commits it.
    NIVALO_CLI_STAGE_DISCARD_FAILED,
    // The stage read at the gate but not here (#87): it may be one this build must not use, and a
    // recovery that read it later would commit it, so boot stops as for any unreadable record.
    NIVALO_CLI_STAGE_UNREADABLE
};

// A stage that couldn't be discarded holds the board in the claim guard (#82): the next start's
// recovery would commit it. So does one that couldn't be read (#87).
inline bool nivaloStageAdmissionHoldsGuard(NivaloCliStageAdmission admission)
{
    return admission == NIVALO_CLI_STAGE_DISCARD_FAILED || admission == NIVALO_CLI_STAGE_UNREADABLE;
}

template <typename Store>
NivaloCliStageAdmission nivaloAdmitCliStage(Store &store, const char *buildEnvironment)
{
    if (buildEnvironment == NULL) return NIVALO_CLI_STAGE_NONE_OR_KEPT;
    NivaloRuntimeCredentials staged;
    const NivaloStoreRead read = store.loadCliStaged(staged);
    if (read == NIVALO_STORE_UNREADABLE) return NIVALO_CLI_STAGE_UNREADABLE;
    if (read != NIVALO_STORE_OK) return NIVALO_CLI_STAGE_NONE_OR_KEPT;
    const bool usable = NivaloSessionEnvironment::decide(buildEnvironment, staged.environment.c_str(), staged.mqttHost.c_str(),
                                                         staged.mqttPort) == NivaloSessionEnvironment::USE;
    staged = NivaloRuntimeCredentials();
    if (usable) return NIVALO_CLI_STAGE_NONE_OR_KEPT;
    return store.clearCliStaged() ? NIVALO_CLI_STAGE_DISCARDED : NIVALO_CLI_STAGE_DISCARD_FAILED;
}

// NivaloProvisioning::loadSetupCode() of main: the per-unit setup code from the factory namespace.
template <typename Preferences>
bool nivaloLoadSetupCode(char code[17])
{
    Preferences factory;
    if (!factory.begin("nivalo-fact", true))
    {
        return false;
    }
    const size_t length = factory.getString("setupCode", code, 17U);
    factory.end();
    return length == 17U && NivaloCliProvisioningPolicy::isSetupCode(code, 16U);
}

// finishCliProvisioning()'s operations for NivaloCliTransaction (main's local struct).
template <typename Store>
struct NivaloCliStageOperations
{
    Store &store;
    NivaloDeviceStore &deviceState;
    const NivaloRuntimeCredentials &replacement;
    NivaloRuntimeCredentials committed;
    // commitActive() ran: from then on the stored credentials may be replacement's, whatever the
    // transaction returns.
    bool activeWritten;

    bool stage() { return store.stageCli(replacement); }
    bool commitActive()
    {
        activeWritten = true;
        return store.commit(replacement);
    }
    bool supersedePendingClaim() { return store.clearPending(); }
    bool verifyActive()
    {
        return store.load(committed) &&
               NivaloCredentialRecords::serializeCredentials(committed) ==
                   NivaloCredentialRecords::serializeCredentials(replacement);
    }
    // Inside the transaction: the stage is cleared only once this device ID's protocol state
    // reads back. Manual credentials never initialize it.
    bool prepareState()
    {
        const bool ready = deviceState.identityReady(replacement.deviceId.c_str());
        deviceState.end();
        return ready;
    }
    bool clearStage() { return store.clearCliStaged(); }
};

// main's finishCliProvisioning(): stage (stageFirst) or resume the USB provisioning transaction;
// on success credentials is what was committed and read back. *activeWritten (when given): the
// transaction wrote, or tried to write, the active credentials. Then the stored ones may be
// replacement's even when it failed (and credentials kept the old ones); its stage stays as the
// recovery marker a restart finishes.
template <typename Store>
bool nivaloFinishCliProvisioning(Store &store, NivaloDeviceStore &deviceState, const NivaloRuntimeCredentials &replacement,
                                 bool stageFirst, NivaloRuntimeCredentials &credentials, bool *activeWritten = NULL)
{
    NivaloCliStageOperations<Store> operations = {store, deviceState, replacement, NivaloRuntimeCredentials(), false};

    if (activeWritten != NULL) *activeWritten = false;
    if (!replacement.valid()) return false;
    const bool completed = stageFirst
                               ? NivaloCliTransaction::start(operations)
                               : NivaloCliTransaction::resume(operations);
    if (activeWritten != NULL) *activeWritten = operations.activeWritten;
    if (!completed) return false;
    credentials = operations.committed;
    return true;
}

// begin()'s operations for NivaloProvisioningBoot::decide(), with main's finishCliProvisioning(),
// protocolStateReady() and prepareClaimedState(), and for admitPendingClaim().
template <typename Store>
struct NivaloBootOperations
{
    Store &store;
    NivaloDeviceStore &deviceState;
    NivaloRuntimeCredentials &credentials;
    NivaloPendingClaimAttempt &attempt;
    NivaloRuntimeCredentials cliStaged;
    // This image's claim URL (NivaloProvisioningConfig::claimUrl).
    const char *claimUrl;
    bool credentialsLoaded;

    bool claimRecordsReadable() { return store.unreadableClaimRecord() == NULL; }
    NivaloStoreRead loadCliStaged() { return store.loadCliStaged(cliStaged); }
    bool finishCliStage() { return nivaloFinishCliProvisioning(store, deviceState, cliStaged, false, credentials); }
    // OK (valid credentials), MISSING (none: absent or invalid, #81's rules) or UNREADABLE (the
    // selector or the slot it names is there, but its read failed, #82).
    NivaloStoreRead loadCredentials()
    {
        credentialsLoaded = store.load(credentials);
        if (credentialsLoaded) return NIVALO_STORE_OK;
        return store.loadReadFailed() ? NIVALO_STORE_UNREADABLE : NIVALO_STORE_MISSING;
    }
    // Made for this image's claim service, which this build may use.
    bool pendingMadeForThisImage()
    {
        return NivaloCredentialRecords::pendingMadeFor(attempt, claimUrl) && NivaloBuild::claimUrlAllowed(claimUrl);
    }
    void forgetPending() { attempt = NivaloPendingClaimAttempt(); }
    NivaloStoreRead loadPending() { return store.loadPending(attempt); }
    bool protocolStateReady()
    {
        const bool ready = deviceState.identityReady(credentials.deviceId.c_str());
        deviceState.end();
        return ready;
    }
    bool pendingWasCommitted() { return NivaloCredentialRecords::pendingIdentityWasCommitted(credentials, attempt); }
    bool prepareClaimedState()
    {
        const bool prepared = deviceState.initializeIdentity(credentials.deviceId.c_str());
        deviceState.end();
        return prepared;
    }
    bool clearPending() { return store.clearPending(); }
};

#endif

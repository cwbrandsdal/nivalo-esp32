// The provisioning store, begin() and USB provisioning commit of nivalo-esp32 main at 15a7fbd: the
// oracle for the host tests.
//
// GENERATED from `git show 15a7fbd:src/NivaloProvisioning.h` and `.cpp` (the line ranges named
// below) and not edited: the code between the markers is main's, byte for byte. Around it: the
// namespace, includes, Preferences as the tests' model of it, and a NivaloProvisioning that records
// what begin() does next (startWifi, startPortal, setError) instead of doing it.
#ifndef NIVALO_HOST_MAIN_15A7FBD_PROVISIONING_H
#define NIVALO_HOST_MAIN_15A7FBD_PROVISIONING_H

#include <ArduinoJson.h>
#include <ctype.h>
#include <nvs.h>
#include <new>
#include <string.h>

#include "NivaloCliProvisioningPolicy.h"
#include "NivaloCliTransaction.h"
#include "NivaloDeviceStore.h"
#include "NivaloJournal.h"
#include "preferences_model.h"

// main's formatting, as it is.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#endif

namespace main_15a7fbd
{
typedef PreferencesModel Preferences;

// --- main 15a7fbd src/NivaloProvisioning.h lines 15-29 ---
struct NivaloRuntimeCredentials
{
    String wifiSsid, wifiPassword;
    String deviceId, mqttHost, mqttClientId, mqttUsername, mqttPassword, mqttCaCertificate;
    uint16_t mqttPort = 8883;
    String devicePrivateKeyPem, claimCodeSha256;
    bool valid() const;
};

struct NivaloPendingClaimAttempt
{
    String wifiSsid, wifiPassword, claimCode, attemptId, nonce;
    String publicKeyPem, privateKeyPem, mqttCredential, credentialSha256, signatureBase64;
    bool valid() const;
};

// --- main 15a7fbd src/NivaloProvisioning.h lines 71-94 ---
class NivaloProvisioningStore
{
public:
    bool begin(bool allowPlaintextNvs);
    bool load(NivaloRuntimeCredentials &credentials);
    bool commit(const NivaloRuntimeCredentials &credentials);
    // The pending claim attempt, which is also the recovery marker of a claim commit: OK, MISSING
    // (never written, or superseded), CORRUPT or UNREADABLE (a failed read is never absence).
    NivaloStoreRead loadPending(NivaloPendingClaimAttempt &attempt);
    bool savePending(const NivaloPendingClaimAttempt &attempt);
    bool clearPending();
    // A staged CLI transaction (manual credentials for an identity whose protocol state exists).
    bool loadCliStaged(NivaloRuntimeCredentials &credentials);
    bool stageCli(const NivaloRuntimeCredentials &credentials);
    bool clearCliStaged();
    bool clear();
    // True only when the credential namespace is actually encrypted (NVS encryption with its key
    // partition, under flash encryption), never because of the flash-encryption eFuse alone.
    bool storageProtected() const;
private:
    Preferences _preferences;
    bool _opened = false;
    bool _protected = false;
};

// --- main 15a7fbd src/NivaloProvisioning.cpp lines 31-52 ---
static bool isCanonicalUuid(const String &value)
{
    if (value.length() != 36U) return false;
    for (size_t i = 0; i < value.length(); i++)
    {
        if (i == 8U || i == 13U || i == 18U || i == 23U)
        {
            if (value[i] != '-') return false;
        }
        else if (!isxdigit((unsigned char)value[i])) return false;
    }
    return true;
}

static bool isLowerHexSha256(const String &value)
{
    if (value.length() != 64U) return false;
    for (size_t index = 0U; index < value.length(); ++index)
        if (!((value[index] >= '0' && value[index] <= '9') ||
              (value[index] >= 'a' && value[index] <= 'f'))) return false;
    return true;
}

// --- main 15a7fbd src/NivaloProvisioning.cpp lines 79-143 ---
bool NivaloRuntimeCredentials::valid() const
{
    return wifiSsid.length() > 0U && deviceId.length() > 0U && mqttHost.length() > 0U &&
           (mqttPort == 8883U || mqttPort == 8884U) && mqttClientId.length() > 0U && mqttUsername.length() > 0U &&
           mqttPassword.length() >= 16U &&
           (claimCodeSha256.length() == 0U || isLowerHexSha256(claimCodeSha256));
}
bool NivaloPendingClaimAttempt::valid() const
{
    return wifiSsid.length()>0U && claimCode.length()==8U && isCanonicalUuid(attemptId) && nonce.length()==32U &&
           publicKeyPem.length()>100U && privateKeyPem.length()>100U && mqttCredential.length()>=43U &&
           credentialSha256.length()==64U && signatureBase64.length()>20U;
}

static String serializeCredentials(const NivaloRuntimeCredentials &c)
{
    DynamicJsonDocument doc(4096);
    doc["wifiSsid"] = c.wifiSsid; doc["wifiPassword"] = c.wifiPassword;
    doc["deviceId"] = c.deviceId; doc["mqttHost"] = c.mqttHost; doc["mqttPort"] = c.mqttPort;
    doc["mqttClientId"] = c.mqttClientId; doc["mqttUsername"] = c.mqttUsername;
    doc["mqttPassword"] = c.mqttPassword; doc["mqttCaCertificate"] = c.mqttCaCertificate;
    doc["devicePrivateKeyPem"] = c.devicePrivateKeyPem;
    if (c.claimCodeSha256.length() > 0U) doc["claimCodeSha256"] = c.claimCodeSha256;
    String output; serializeJson(doc, output); return output;
}

static const char CliStageTombstone[] = "superseded";
static const char PendingClaimTombstone[] = "superseded";

static bool parseCredentials(const String &json, NivaloRuntimeCredentials &c)
{
    DynamicJsonDocument doc(4096);
    if (deserializeJson(doc, json) != DeserializationError::Ok) return false;
    c.wifiSsid = doc["wifiSsid"] | ""; c.wifiPassword = doc["wifiPassword"] | "";
    c.deviceId = doc["deviceId"] | ""; c.mqttHost = doc["mqttHost"] | ""; c.mqttPort = doc["mqttPort"] | 0;
    c.mqttClientId = doc["mqttClientId"] | ""; c.mqttUsername = doc["mqttUsername"] | "";
    c.mqttPassword = doc["mqttPassword"] | ""; c.mqttCaCertificate = doc["mqttCaCertificate"] | "";
    c.devicePrivateKeyPem = doc["devicePrivateKeyPem"] | "";
    c.claimCodeSha256 = doc["claimCodeSha256"] | "";
    return c.valid();
}

static String serializePending(const NivaloPendingClaimAttempt &a)
{
    DynamicJsonDocument d(4096); d["wifiSsid"]=a.wifiSsid; d["wifiPassword"]=a.wifiPassword; d["claimCode"]=a.claimCode;
    d["attemptId"]=a.attemptId; d["nonce"]=a.nonce; d["publicKeyPem"]=a.publicKeyPem; d["privateKeyPem"]=a.privateKeyPem;
    d["mqttCredential"]=a.mqttCredential; d["credentialSha256"]=a.credentialSha256; d["signatureBase64"]=a.signatureBase64;
    String out; serializeJson(d,out); return out;
}
static bool parsePending(const String &json, NivaloPendingClaimAttempt &a)
{
    DynamicJsonDocument d(4096); if(deserializeJson(d,json)!=DeserializationError::Ok)return false;
    a.wifiSsid=d["wifiSsid"]|""; a.wifiPassword=d["wifiPassword"]|""; a.claimCode=d["claimCode"]|"";
    a.attemptId=d["attemptId"]|""; a.nonce=d["nonce"]|""; a.publicKeyPem=d["publicKeyPem"]|""; a.privateKeyPem=d["privateKeyPem"]|"";
    a.mqttCredential=d["mqttCredential"]|""; a.credentialSha256=d["credentialSha256"]|""; a.signatureBase64=d["signatureBase64"]|""; return a.valid();
}

static bool pendingIdentityWasCommitted(const NivaloRuntimeCredentials &credentials,
                                        const NivaloPendingClaimAttempt &attempt)
{
    return credentials.valid() && attempt.valid() &&
           credentials.mqttPassword == attempt.mqttCredential &&
           credentials.devicePrivateKeyPem == attempt.privateKeyPem;
}

// --- main 15a7fbd src/NivaloProvisioning.cpp lines 144-260 ---
// Whether Preferences actually writes encrypted NVS. The flash-encryption eFuse alone says
// nothing about it: NVS is never flash-encrypted, it needs NVS encryption with an nvs_keys
// partition, which the Arduino-ESP32 2.0.17 prebuilt SDK does not enable.
static bool nvsEncrypted()
{
#if defined(CONFIG_NVS_ENCRYPTION)
    return esp_flash_encryption_enabled() &&
           esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS_KEYS, NULL) != NULL;
#else
    return false;
#endif
}

bool NivaloProvisioningStore::begin(bool allowPlaintextNvs)
{
    _protected = nvsEncrypted();
    if (!_protected && !allowPlaintextNvs) return false;
    _opened = _preferences.begin("nivalo-prov", false);
    return _opened;
}
bool NivaloProvisioningStore::storageProtected() const { return _protected; }
bool NivaloProvisioningStore::load(NivaloRuntimeCredentials &credentials)
{
    if (!_opened) return false;
    String active = _preferences.getString("active", "A");
    String value = _preferences.getString(active == "B" ? "slotB" : "slotA", "");
    return value.length() > 0U && parseCredentials(value, credentials);
}
bool NivaloProvisioningStore::commit(const NivaloRuntimeCredentials &credentials)
{
    if (!_opened || !credentials.valid()) return false;
    String current = _preferences.getString("active", "A");
    const char *next = current == "A" ? "B" : "A";
    const char *key = next[0] == 'B' ? "slotB" : "slotA";
    String encoded = serializeCredentials(credentials);
    if (_preferences.putString(key, encoded) != encoded.length() || _preferences.getString(key, "") != encoded)
        return false;
    if (_preferences.putString("active", next) != 1U || _preferences.getString("active", "") != next)
        return false;
    NivaloRuntimeCredentials committed;
    return load(committed) && serializeCredentials(committed) == encoded;
}
bool NivaloProvisioningStore::clear() { return _opened && _preferences.clear(); }
// A string of the namespace, read with the native API: Preferences reports a failed read as an
// absent key. Only ESP_ERR_NVS_NOT_FOUND is MISSING.
static NivaloStoreRead readNvsString(const char *space, const char *key, String &value)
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
            }
            memset(buffer, 0, length);
            delete[] buffer;
        }
    }
    nvs_close(handle);
    return result;
}

NivaloStoreRead NivaloProvisioningStore::loadPending(NivaloPendingClaimAttempt &a)
{
    a = NivaloPendingClaimAttempt();
    if (!_opened) return NIVALO_STORE_UNREADABLE;
    String encoded;
    const NivaloStoreRead read = readNvsString("nivalo-prov", "pending", encoded);
    if (read != NIVALO_STORE_OK) return read;
    // Superseded (cleared) is absent; anything else that does not parse is not.
    if (encoded == PendingClaimTombstone) return NIVALO_STORE_MISSING;
    if (parsePending(encoded, a)) return NIVALO_STORE_OK;
    a = NivaloPendingClaimAttempt();
    return NIVALO_STORE_CORRUPT;
}
bool NivaloProvisioningStore::savePending(const NivaloPendingClaimAttempt &a)
{
    if(!_opened||!a.valid())return false; String encoded=serializePending(a);
    return _preferences.putString("pending",encoded)==encoded.length() && _preferences.getString("pending","")==encoded;
}
bool NivaloProvisioningStore::clearPending()
{
    if (!_opened) return false;
    const size_t length = sizeof(PendingClaimTombstone) - 1U;
    return _preferences.putString("pending", PendingClaimTombstone) == length &&
           _preferences.getString("pending", "") == PendingClaimTombstone;
}
bool NivaloProvisioningStore::loadCliStaged(NivaloRuntimeCredentials &credentials)
{
    return _opened && parseCredentials(_preferences.getString("cliStage", CliStageTombstone), credentials);
}
bool NivaloProvisioningStore::stageCli(const NivaloRuntimeCredentials &credentials)
{
    if (!_opened || !credentials.valid()) return false;
    const String encoded = serializeCredentials(credentials);
    return _preferences.putString("cliStage", encoded) == encoded.length() &&
           _preferences.getString("cliStage", "") == encoded;
}
bool NivaloProvisioningStore::clearCliStaged()
{
    if (!_opened) return false;
    const size_t length = sizeof(CliStageTombstone) - 1U;
    return _preferences.putString("cliStage", CliStageTombstone) == length &&
           _preferences.getString("cliStage", "") == CliStageTombstone;
}

// --- end of main's store ---

class NivaloProvisioning
{
public:
    bool beginFromStore();
    bool loadSetupCode(char code[17]);
    bool finishCliProvisioning(const NivaloRuntimeCredentials &replacement, bool stageFirst);
    // What begin() did next.
    std::string error;
    std::string wifiSsid;
    bool portal = false;

    NivaloProvisioningStore _store;
    NivaloDeviceStore _deviceState;
    NivaloRuntimeCredentials _credentials, _pending;
    NivaloPendingClaimAttempt _claimAttempt;
    String _pendingClaimCode;

private:
    bool prepareClaimedState(const String &deviceId);
    bool protocolStateReady(const String &deviceId);
    void setError(const char *message) { error = message; }
    void startWifi(const String &ssid, const String &) { wifiSsid = ssid.c_str(); }
    void startPortal() { portal = true; }
};

// begin() from the store on: main 15a7fbd src/NivaloProvisioning.cpp lines 303-352 (the end of
// begin()) as the body.
bool NivaloProvisioning::beginFromStore()
{
    NivaloRuntimeCredentials cliStaged;
    if (_store.loadCliStaged(cliStaged))
    {
        if (!finishCliProvisioning(cliStaged, false))
        {
            setError("Interrupted CLI provisioning recovery failed");
            return false;
        }
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
        return true;
    }
    bool hasCredentials = _store.load(_credentials);
    const NivaloStoreRead pendingRead = _store.loadPending(_claimAttempt);
    const bool hasPendingAttempt = pendingRead == NIVALO_STORE_OK;
    if (pendingRead == NIVALO_STORE_UNREADABLE || pendingRead == NIVALO_STORE_CORRUPT)
    {
        // Possibly the recovery marker of an interrupted claim commit: never taken as absent, and
        // left as it is. Credentials whose protocol state reads back need nothing from it;
        // anything else waits for a restart that can read it (or the setup button, which starts
        // over with a new claim).
        if (!hasCredentials || !protocolStateReady(_credentials.deviceId))
        {
            setError("Pending claim record unreadable; restart the unit, or hold the setup button to claim it again");
            return false;
        }
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
        return true;
    }
    if (hasCredentials && hasPendingAttempt && pendingIdentityWasCommitted(_credentials, _claimAttempt))
    {
        // The A/B selector is the commit point. A reset can occur after it is
        // switched but before the protocol state or the pending cleanup; never exchange that
        // claim again, finish it.
        if (!prepareClaimedState(_credentials.deviceId) || !_store.clearPending())
        {
            setError("Committed claim cleanup recovery failed");
            return false;
        }
        _claimAttempt = NivaloPendingClaimAttempt();
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
    }
    else if (hasPendingAttempt)
    {
        _pendingClaimCode=_claimAttempt.claimCode; _pending.wifiSsid=_claimAttempt.wifiSsid; _pending.wifiPassword=_claimAttempt.wifiPassword;
        startWifi(_claimAttempt.wifiSsid,_claimAttempt.wifiPassword);
    }
    else if (hasCredentials) startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
    else startPortal();
    return true;
}

// --- main 15a7fbd src/NivaloProvisioning.cpp lines 817-879 ---
bool NivaloProvisioning::finishCliProvisioning(const NivaloRuntimeCredentials &replacement, bool stageFirst)
{
    struct Operations
    {
        NivaloProvisioningStore &store;
        NivaloDeviceStore &deviceState;
        const NivaloRuntimeCredentials &replacement;
        NivaloRuntimeCredentials committed;

        bool stage() { return store.stageCli(replacement); }
        bool commitActive() { return store.commit(replacement); }
        bool supersedePendingClaim() { return store.clearPending(); }
        bool verifyActive()
        {
            return store.load(committed) &&
                   serializeCredentials(committed) == serializeCredentials(replacement);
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
    } operations = {_store, _deviceState, replacement, NivaloRuntimeCredentials()};

    if (!replacement.valid()) return false;
    const bool completed = stageFirst
                               ? NivaloCliTransaction::start(operations)
                               : NivaloCliTransaction::resume(operations);
    if (!completed) return false;
    _credentials = operations.committed;
    return true;
}

bool NivaloProvisioning::prepareClaimedState(const String &deviceId)
{
    const bool prepared = _deviceState.initializeIdentity(deviceId.c_str());
    _deviceState.end();
    return prepared;
}

bool NivaloProvisioning::protocolStateReady(const String &deviceId)
{
    const bool ready = _deviceState.identityReady(deviceId.c_str());
    _deviceState.end();
    return ready;
}

bool NivaloProvisioning::loadSetupCode(char code[17])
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

// --- end of main's code ---
} // namespace main_15a7fbd

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#endif
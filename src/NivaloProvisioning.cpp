#include "NivaloProvisioning.h"
#include "NivaloClaimResponse.h"
#include "NivaloCliClaimRecoveryPolicy.h"
#include "NivaloConnection.h"
#include "NivaloJsonStrict.h"
#include "NivaloNvsText.h"
#include "NivaloProvisioningBoot.h"
#include "NivaloProvisioningTimePolicy.h"
#include "NivaloSystemClock.h"
#include "NivaloWire.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <PubSubClient.h>
#include <SPIFFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ctype.h>
#include <esp_flash_encrypt.h>
#include <esp_mac.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <mbedtls/base64.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <new>
#include <nvs.h>
#include <sdkconfig.h>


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

static bool sha256Text(const String &value, String &output)
{
    uint8_t digest[32] = {0};
    if (mbedtls_sha256_ret(
            reinterpret_cast<const unsigned char *>(value.c_str()),
            value.length(), digest, 0) != 0) return false;
    char encoded[65] = {0};
    for (size_t index = 0U; index < sizeof(digest); ++index)
        snprintf(encoded + (index * 2U), 3U, "%02x", digest[index]);
    output = encoded;
    volatile uint8_t *wipe = digest;
    for (size_t index = 0U; index < sizeof(digest); ++index) wipe[index] = 0U;
    return true;
}

static bool constantTimeEqual(const String &left, const String &right)
{
    if (left.length() != right.length()) return false;
    unsigned char difference = 0U;
    for (size_t index = 0U; index < left.length(); ++index)
        difference |= static_cast<unsigned char>(left[index]) ^
                      static_cast<unsigned char>(right[index]);
    return difference == 0U;
}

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

static bool parseCredentials(const char *json, size_t length, NivaloRuntimeCredentials &c)
{
    DynamicJsonDocument doc(4096);
    if (deserializeJson(doc, json, length) != DeserializationError::Ok) return false;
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
static bool parsePending(const char *json, size_t length, NivaloPendingClaimAttempt &a)
{
    DynamicJsonDocument d(4096); if(deserializeJson(d,json,length)!=DeserializationError::Ok)return false;
    a.wifiSsid=d["wifiSsid"]|""; a.wifiPassword=d["wifiPassword"]|""; a.claimCode=d["claimCode"]|"";
    a.attemptId=d["attemptId"]|""; a.nonce=d["nonce"]|""; a.publicKeyPem=d["publicKeyPem"]|""; a.privateKeyPem=d["privateKeyPem"]|"";
    a.mqttCredential=d["mqttCredential"]|""; a.credentialSha256=d["credentialSha256"]|""; a.signatureBase64=d["signatureBase64"]|""; return a.valid();
}

// Parsers of NivaloNvsText records, straight from its wiped read buffer.
static bool parseCredentialsRecord(const char *text, size_t length, void *context)
{
    return parseCredentials(text, length, *static_cast<NivaloRuntimeCredentials *>(context));
}
// Whether a slot holds a complete identity (NivaloProvisioningRecords decides the active slot).
static bool validCredentialsText(const char *text, size_t length)
{
    NivaloRuntimeCredentials credentials;
    return parseCredentials(text, length, credentials);
}
static bool parsePendingRecord(const char *text, size_t length, void *context)
{
    return parsePending(text, length, *static_cast<NivaloPendingClaimAttempt *>(context));
}

static bool pendingIdentityWasCommitted(const NivaloRuntimeCredentials &credentials,
                                        const NivaloPendingClaimAttempt &attempt)
{
    return credentials.valid() && attempt.valid() &&
           credentials.mqttPassword == attempt.mqttCredential &&
           credentials.devicePrivateKeyPem == attempt.privateKeyPem;
}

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
    // Preferences creates the namespace; the records' own handle on it reads without an error log
    // for absent keys and tells a failed read from an absent key.
    _opened = _preferences.begin("nivalo-prov", false) && _records.open("nivalo-prov", validCredentialsText);
    return _opened;
}
bool NivaloProvisioningStore::storageProtected() const { return _protected; }

NivaloStoreRead NivaloProvisioningStore::readActive(NivaloRuntimeCredentials &credentials)
{
    credentials = NivaloRuntimeCredentials();
    if (!_opened) return NIVALO_STORE_UNREADABLE;
    NivaloStoreRead selector = NIVALO_STORE_MISSING;
    char slot = 'A';
    const NivaloStoreRead read = _records.loadActive(parseCredentialsRecord, &credentials, &selector, &slot);
    if (read != NIVALO_STORE_OK) credentials = NivaloRuntimeCredentials();
    if ((read == NIVALO_STORE_UNREADABLE || read == NIVALO_STORE_CORRUPT) && _console != NULL)
    {
        if (selector != NIVALO_STORE_OK && selector != NIVALO_STORE_MISSING)
            _console->line(NIVALO_LOG_ERROR, "storage: the active credential slot selector %s",
                           selector == NIVALO_STORE_CORRUPT ? "is damaged" : "could not be read");
        else if (selector == NIVALO_STORE_MISSING)
            _console->line(NIVALO_LOG_ERROR, "storage: the credential slot selector is missing and the slots %s",
                           read == NIVALO_STORE_CORRUPT ? "do not show which identity is current"
                                                         : "could not be read");
        else
            _console->line(NIVALO_LOG_ERROR, "storage: the saved credentials (slot %c) %s", slot,
                           read == NIVALO_STORE_CORRUPT ? "are damaged or missing" : "could not be read");
    }
    return read;
}
bool NivaloProvisioningStore::load(NivaloRuntimeCredentials &credentials)
{
    return readActive(credentials) == NIVALO_STORE_OK;
}
bool NivaloProvisioningStore::commit(const NivaloRuntimeCredentials &credentials)
{
    if (!_opened || !credentials.valid()) return false;
    const String encoded = serializeCredentials(credentials);
    const NivaloSlotCommit written = _records.commit(encoded.c_str());
    if (written == NIVALO_SLOT_STORAGE_UNAVAILABLE)
    {
        // Which slot is in use cannot be decided, so either could be: write neither.
        if (_console != NULL)
            _console->line(NIVALO_LOG_ERROR, "storage: which credential slot is in use cannot be read; nothing was written");
        return false;
    }
    if (written != NIVALO_SLOT_COMMITTED) return false;
    NivaloRuntimeCredentials committed;
    return load(committed) && serializeCredentials(committed) == encoded;
}
bool NivaloProvisioningStore::clear() { return _opened && _preferences.clear(); }

NivaloStoreRead NivaloProvisioningStore::loadPending(NivaloPendingClaimAttempt &a)
{
    a = NivaloPendingClaimAttempt();
    if (!_opened) return NIVALO_STORE_UNREADABLE;
    // Superseded (cleared) is absent; anything else that does not parse is not.
    const NivaloStoreRead read = _records.loadRecord("pending", PendingClaimTombstone, parsePendingRecord, &a);
    if (read != NIVALO_STORE_OK) a = NivaloPendingClaimAttempt();
    return read;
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
NivaloStoreRead NivaloProvisioningStore::readCliStaged(NivaloRuntimeCredentials &credentials)
{
    credentials = NivaloRuntimeCredentials();
    if (!_opened) return NIVALO_STORE_UNREADABLE;
    // Absent on every board that was never provisioned over USB, and the tombstone once a USB
    // provisioning finished.
    const NivaloStoreRead read = _records.loadRecord("cliStage", CliStageTombstone, parseCredentialsRecord, &credentials);
    if (read != NIVALO_STORE_OK) credentials = NivaloRuntimeCredentials();
    return read;
}
bool NivaloProvisioningStore::loadCliStaged(NivaloRuntimeCredentials &credentials)
{
    return readCliStaged(credentials) == NIVALO_STORE_OK;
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

// The setup access point's address (the SoftAP default, pinned): the portal's HTTP server listens
// only there, never on the station's LAN address.
static IPAddress setupNetworkAddress() { return IPAddress(192, 168, 4, 1); }

NivaloProvisioning::NivaloProvisioning() : _web(setupNetworkAddress(), 80) {}
NivaloProvisioning::~NivaloProvisioning() { delete[] _cliLine; }

bool NivaloProvisioning::begin(const NivaloProvisioningConfig &config)
{
    _config = config;
    _log.configure(_config.log);
    _store.setConsole(&_log);
    NivaloBannerInfo banner;
    banner.firmwareVersion = _config.firmwareVersion;
    banner.hardware = _config.hardwareType;
    banner.apiUrl = _config.claimUrl;
    // As _store.begin() decides below.
    banner.storage = _config.localDeveloperFixture != NULL ? "compiled in (local developer fixture)"
                     : nvsEncrypted()                      ? "in encrypted NVS"
                     : _config.allowPlaintextNvs           ? "in plain NVS (readable with physical access)"
                                                           : "not stored: NVS is not encrypted";
    _log.banner(banner);
    _cliSerial = _config.enableCliSerial ? (_config.cliSerial == NULL ? &Serial : _config.cliSerial) : NULL;
    if (_cliSerial != NULL && _cliLine == NULL)
        _cliLine = new (std::nothrow) char[NivaloCliProvisioningPolicy::MaximumLineLength + 1U];
    if (_cliSerial != NULL && _cliLine == NULL)
    {
        setError("CLI serial buffer allocation failed; restart the board");
        return false;
    }
    bool storeAvailable = _store.begin(_config.allowPlaintextNvs);
    _cliProvisioningAllowed = storeAvailable && _config.localDeveloperFixture == NULL;
    if (_config.localDeveloperFixture != NULL)
    {
        _credentials = *_config.localDeveloperFixture;
        if (!_credentials.valid()) { setError("Local developer fixture is invalid"); return false; }
        // Developer builds only (off in every stock profile): the fixture keeps its own history,
        // or initializes protocol state on a unit that has none. It never takes over another
        // identity's state, but if its own journal and boot counter were both lost it seeds them
        // again, so a still-live operation could run twice. Never ship a fixture build.
        const NivaloIdentityAdmission admission = _deviceState.admitDeveloperFixture(_credentials.deviceId.c_str());
        const bool prepared = admission == NIVALO_IDENTITY_KEEP ||
                              (admission == NIVALO_IDENTITY_FIRST_ENROLLMENT &&
                               _deviceState.initializeIdentity(_credentials.deviceId.c_str()));
        _deviceState.end();
        if (!prepared) { setError("Device state belongs to another identity or is unreadable; claim the device"); return false; }
        _credentialRead = NIVALO_STORE_OK;
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword); return true;
    }
    if (!storeAvailable)
    {
        setError("Encrypted NVS is required (build with NIVALO_ALLOW_PLAINTEXT_NVS to accept plain NVS)"); return false;
    }
    if (_config.setupButtonPin >= 0)
        pinMode(_config.setupButtonPin, _config.setupButtonActiveLow ? INPUT_PULLUP : INPUT_PULLDOWN);
    NivaloRuntimeCredentials cliStaged;
    const NivaloStoreRead stageRead = _store.readCliStaged(cliStaged);
    if (stageRead == NIVALO_STORE_OK)
    {
        _log.line(NIVALO_LOG_INFO, "USB: finishing an interrupted USB provisioning");
        if (!finishCliProvisioning(cliStaged, false))
        {
            setError("Interrupted CLI provisioning recovery failed; restart the board, or provision it over USB again");
            return false;
        }
        _credentialRead = NIVALO_STORE_OK;
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
        return true;
    }
    if (stageRead == NIVALO_STORE_CORRUPT || stageRead == NIVALO_STORE_UNREADABLE)
    {
        // Unchanged decision: the saved credentials are used and the stage is left as it is, so a
        // start that can read it finishes it, and a new USB provisioning replaces it.
        _log.line(NIVALO_LOG_WARNING,
                  "storage: an interrupted USB provisioning record %s; it is kept, and the saved credentials are "
                  "used (provisioning over USB again replaces it)",
                  stageRead == NIVALO_STORE_CORRUPT ? "is damaged" : "could not be read");
    }
    // A pending claim that cannot be read is possibly the recovery marker of an interrupted claim
    // commit: never taken as absent, and left as it is. Credentials whose protocol state reads back
    // need nothing from it; anything else waits for a restart that can read it (or the setup
    // button, which starts over with a new claim). Saved credentials that cannot be read are never
    // taken as absent either: the unit may be claimed, so nothing is claimed or written over.
    struct BootOperations
    {
        NivaloProvisioning &provisioning;
        NivaloStoreRead loadCredentials()
        {
            provisioning._credentialRead = provisioning._store.readActive(provisioning._credentials);
            return provisioning._credentialRead;
        }
        NivaloStoreRead loadPending() { return provisioning._store.loadPending(provisioning._claimAttempt); }
        bool protocolStateReady() { return provisioning.protocolStateReady(provisioning._credentials.deviceId); }
        bool pendingWasCommitted()
        {
            return pendingIdentityWasCommitted(provisioning._credentials, provisioning._claimAttempt);
        }
        bool prepareClaimedState() { return provisioning.prepareClaimedState(provisioning._credentials.deviceId); }
        bool clearPending() { return provisioning._store.clearPending(); }
    } operations = {*this};
    switch (NivaloProvisioningBoot::decide(operations))
    {
    case NivaloProvisioningBoot::STORAGE_UNAVAILABLE:
        setError("The saved credentials could not be read; nothing was changed. Restart the board; if this "
                 "persists, provision its identity over USB again");
        return false;
    case NivaloProvisioningBoot::PENDING_UNREADABLE:
        setError("Pending claim record unreadable; restart the unit, or hold the setup button to claim it again");
        return false;
    case NivaloProvisioningBoot::CLAIM_CLEANUP_FAILED:
        setError("Committed claim cleanup recovery failed; restart the board");
        return false;
    case NivaloProvisioningBoot::CLAIM_FINISHED:
        _claimAttempt = NivaloPendingClaimAttempt();
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
        break;
    case NivaloProvisioningBoot::RESUME_CLAIM:
        _pendingClaimCode=_claimAttempt.claimCode; _pending.wifiSsid=_claimAttempt.wifiSsid; _pending.wifiPassword=_claimAttempt.wifiPassword;
        startWifi(_claimAttempt.wifiSsid,_claimAttempt.wifiPassword);
        break;
    case NivaloProvisioningBoot::SAVED_CREDENTIALS:
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
        break;
    case NivaloProvisioningBoot::UNCLAIMED:
    default:
        startPortal();
        break;
    }
    return true;
}

void NivaloProvisioning::startWifi(const String &ssid, const String &password)
{
    _outagePortal = false;
    stopPortal(); WiFi.mode(WIFI_STA); WiFi.setAutoReconnect(true); WiFi.begin(ssid.c_str(), password.c_str());
    _state = NIVALO_PROVISIONING_CONNECTING_WIFI; _stateStartedAt = millis();
    _wifiLostAt = 0U; _timeSyncFailures = 0U; _timeSyncRetryAt = 0U;
    _timeSyncWaitingToRetry = false;
    _joiningSsid = ssid;
    _log.state(NIVALO_LOG_INFO, "Wi-Fi: connecting to \"%s\"", ssid.c_str());
}

bool NivaloProvisioning::clockPermitsTls() const
{
    // The same validity as the MQTT session (section 9): an SNTP synchronisation in this boot, at
    // most 6 h old, no unrecovered backward step. A plausible retained wall clock is not enough.
    return nivaloSystemClockValid();
}

void NivaloProvisioning::startTimeSync(bool resetAttempts)
{
    if (resetAttempts) _timeSyncFailures = 0U;
    _timeSyncRetryAt = 0U;
    _timeSyncWaitingToRetry = false;
    configTime(0, 0, _config.primaryNtpServer, _config.secondaryNtpServer);
    _state = NIVALO_PROVISIONING_SYNCING_TIME;
    _stateStartedAt = millis();
    // A retry is reported where the previous attempt failed.
    if (resetAttempts)
        _log.state(NIVALO_LOG_INFO, "Wi-Fi: connected to \"%s\" (%s); waiting for network time",
                   WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
}

void NivaloProvisioning::continueAfterTimeSync()
{
    if (_changingWifiOnly)
    {
        _pending.deviceId = _credentials.deviceId; _pending.mqttHost = _credentials.mqttHost;
        _pending.mqttPort = _credentials.mqttPort; _pending.mqttClientId = _credentials.mqttClientId;
        _pending.mqttUsername = _credentials.mqttUsername; _pending.mqttPassword = _credentials.mqttPassword;
        _pending.mqttCaCertificate = _credentials.mqttCaCertificate;
        _pending.devicePrivateKeyPem = _credentials.devicePrivateKeyPem;
        // A claim receipt authenticates only the exact Wi-Fi request that was
        // durably acknowledged. Any later credential mutation invalidates it.
        _pending.claimCodeSha256 = "";
        // The new network is connected and the clock is valid. The identity is checked by the
        // device's own counted MQTT session: a separate probe with the same client ID would
        // displace that session.
        const bool committed = _store.commit(_pending);
        _credentialRead = NivaloProvisioningBoot::afterCommit(committed);
        if (committed)
        {
            _credentials = _pending; _state = NIVALO_PROVISIONING_READY;
            _log.line(NIVALO_LOG_INFO, "Wi-Fi: \"%s\" saved; the device keeps its identity", _credentials.wifiSsid.c_str());
            reportReady();
        }
        else
        {
            _lastError = "New Wi-Fi could not be stored";
            _log.line(NIVALO_LOG_WARNING, "Wi-Fi: the new network could not be saved; keeping \"%s\"",
                      _credentials.wifiSsid.c_str());
            startOutagePortal();
        }
    }
    else if (_pendingClaimCode.length() > 0U)
    {
        _state = NIVALO_PROVISIONING_CLAIMING;
        char host[96];
        nivaloUrlHost(_config.claimUrl, host, sizeof(host));
        _log.state(NIVALO_LOG_INFO, "claim: network time OK; exchanging the claim code with %s", host);
    }
    else
    {
        _state = NIVALO_PROVISIONING_READY;
        reportReady();
    }
    _stateStartedAt = millis();
}

void NivaloProvisioning::reportReady()
{
    _log.state(NIVALO_LOG_INFO, "setup: ready as device %s; Wi-Fi and network time are OK",
               _credentials.deviceId.c_str());
}

void NivaloProvisioning::reportWifiFailure()
{
    const char *reason;
    switch (WiFi.status())
    {
    case WL_NO_SSID_AVAIL:
        reason = "network not found; check the name, and that it is a 2.4 GHz network in range";
        break;
    case WL_CONNECT_FAILED:
        reason = "the network refused the connection; check the password";
        break;
    default:
        reason = "no connection; check the network name and password";
        break;
    }
    _log.line(NIVALO_LOG_WARNING, "Wi-Fi: could not join \"%s\" within %lu s: %s", _joiningSsid.c_str(),
              (_config.wifiConnectTimeoutMs + 999UL) / 1000UL, reason);
}

void NivaloProvisioning::reportOutage()
{
    _reportedWifiRetryMs = _wifiRetryDelayMs;
    const unsigned long seconds = (_wifiRetryDelayMs + 999UL) / 1000UL;
    if (_portalRunning)
        _log.state(NIVALO_LOG_WARNING,
                   "Wi-Fi: trying \"%s\" again in %lu s; to change the network meanwhile, join \"%s\" and open "
                   "http://192.168.4.1",
                   _credentials.wifiSsid.c_str(), seconds, accessPointName().c_str());
    else
        _log.state(NIVALO_LOG_WARNING, "Wi-Fi: trying \"%s\" again in %lu s (%s, so there is no setup Wi-Fi)",
                   _credentials.wifiSsid.c_str(), seconds, _portalProblem);
}

void NivaloProvisioning::loop()
{
    _log.service();
    handleCliSerial();
    if (_portalRunning)
    {
        if (_dnsRunning) _dns.processNextRequest();
        _web.handleClient();
    }
    serviceOutagePortal();
    if (_config.setupButtonPin >= 0)
    {
        bool pressed = digitalRead(_config.setupButtonPin) == (_config.setupButtonActiveLow ? LOW : HIGH);
        if (pressed && _buttonPressedAt == 0U) _buttonPressedAt = millis();
        if (!pressed) _buttonPressedAt = 0U;
        if (pressed && millis() - _buttonPressedAt >= _config.setupButtonHoldMs) { _buttonPressedAt = 0U; enterSetupMode(); }
    }
    if (_state == NIVALO_PROVISIONING_CONNECTING_WIFI)
    {
        if (WiFi.status() == WL_CONNECTED)
        {
            startTimeSync(true);
        }
        else if (millis() - _stateStartedAt >= _config.wifiConnectTimeoutMs)
        {
            reportWifiFailure();
            failCliClaim();
            startOutagePortal();
        }
    }
    else if (_state == NIVALO_PROVISIONING_SYNCING_TIME)
    {
        const unsigned long now = millis();
        if (WiFi.status() != WL_CONNECTED)
        {
            if (_wifiLostAt == 0U) _wifiLostAt = now;
            else if (NivaloProvisioningTimePolicy::elapsed(now, _wifiLostAt, _config.wifiConnectTimeoutMs))
            {
                _log.line(NIVALO_LOG_WARNING, "Wi-Fi: the connection to \"%s\" was lost while waiting for network time",
                          _joiningSsid.c_str());
                failCliClaim();
                startOutagePortal();
            }
            return;
        }
        _wifiLostAt = 0U;
        if (clockPermitsTls())
        {
            continueAfterTimeSync();
        }
        else if (_timeSyncWaitingToRetry)
        {
            if (NivaloProvisioningTimePolicy::retryDue(now, _timeSyncRetryAt)) startTimeSync(false);
        }
        else if (NivaloProvisioningTimePolicy::elapsed(now, _stateStartedAt, _config.timeSyncTimeoutMs))
        {
            ++_timeSyncFailures;
            if (!NivaloProvisioningTimePolicy::mayRetry(_timeSyncFailures, _config.timeSyncMaximumAttempts))
            {
                _lastError = "Clock synchronization timed out; TLS was not attempted";
                _log.line(NIVALO_LOG_WARNING,
                          "clock: no network time after %u attempts; check that the network allows NTP (UDP port 123)",
                          (unsigned)_timeSyncFailures);
                failCliClaim();
                startOutagePortal();
            }
            else
            {
                const unsigned long delayMs = NivaloProvisioningTimePolicy::retryDelay(
                    _timeSyncFailures,
                    _config.timeSyncRetryBaseMs,
                    _config.timeSyncRetryMaximumMs);
                _timeSyncRetryAt = now + delayMs;
                _timeSyncWaitingToRetry = true;
                _log.line(NIVALO_LOG_WARNING, "clock: no network time yet (attempt %u of %u); trying again in %lu s",
                          (unsigned)_timeSyncFailures, (unsigned)_config.timeSyncMaximumAttempts,
                          (delayMs + 999UL) / 1000UL);
            }
        }
    }
    else if (_state == NIVALO_PROVISIONING_CLAIMING)
    {
        if ((long)(millis()-_claimRetryAt)<0) return;
        bool claimed = exchangeClaim() && verifyExistingIdentity();
        if (claimed)
        {
            // A failed commit may have written: until a read or a commit says otherwise, neither a
            // factory claim nor the claim setup page is admitted (the retries below commit again).
            claimed = _store.commit(_pending);
            _credentialRead = NivaloProvisioningBoot::afterCommit(claimed);
            if (!claimed) _lastError = "The claimed identity could not be stored";
        }
        if (claimed)
        {
            _credentials = _pending;
            // A newly claimed device ID starts with highWater 0 and a boot counter. The pending
            // claim stays until that state is durable too; begin() finishes an interrupted commit.
            const bool prepared = prepareClaimedState(_credentials.deviceId);
            if (!prepared || !_store.clearPending())
            {
                _lastError = prepared ? "Committed claim cleanup failed" : "Device state could not be initialized";
                failCliClaim();
                _state = NIVALO_PROVISIONING_ERROR;
                _log.state(NIVALO_LOG_ERROR, "claim: claimed as device %s, but: %s; restart the board to finish",
                           _credentials.deviceId.c_str(), _lastError.c_str());
            }
            else
            {
                _pendingClaimCode = "";
                _claimAttempt = NivaloPendingClaimAttempt();
                _state = NIVALO_PROVISIONING_READY;
                _log.line(NIVALO_LOG_INFO, "claim: claimed as device %s", _credentials.deviceId.c_str());
                reportReady();
                if (_cliClaimRequestId.length() > 0U)
                {
                    sendCliClaimResponse(_cliClaimRequestId, true);
                    _cliClaimRequestId = "";
                }
            }
        }
        else if (++_claimFailures >= 5U)
        {
            _log.line(NIVALO_LOG_WARNING, "claim: gave up after %u attempts (%s); claim again from the setup Wi-Fi or over USB",
                      (unsigned)_claimFailures, _lastError.c_str());
            failCliClaim();
            startPortal();
        }
        else
        {
            _claimRetryAt=millis()+min(60000UL,5000UL*(1UL<<(_claimFailures-1U)));
            _log.line(NIVALO_LOG_WARNING, "claim: attempt %u failed (%s); retrying in %lu s", (unsigned)_claimFailures,
                      _lastError.c_str(), min(60000UL, 5000UL * (1UL << (_claimFailures - 1U))) / 1000UL);
        }
    }
    else if (_state == NIVALO_PROVISIONING_READY)
    {
        if (WiFi.status() == WL_CONNECTED)
        {
            if (_wifiLostAt != 0U)
                _log.state(NIVALO_LOG_INFO, "Wi-Fi: back on \"%s\"; ready as device %s", _credentials.wifiSsid.c_str(),
                           _credentials.deviceId.c_str());
            _wifiLostAt = 0U; _wifiRetryDelayMs = 0U;
        }
        else if (_wifiLostAt == 0U)
        {
            _wifiLostAt = millis();
            _log.state(NIVALO_LOG_WARNING, "Wi-Fi: lost \"%s\"; waiting up to %lu s for it to come back",
                       _credentials.wifiSsid.c_str(), (_config.wifiConnectTimeoutMs + 999UL) / 1000UL);
        }
        else if (millis() - _wifiLostAt >= _config.wifiConnectTimeoutMs)
        {
            startOutagePortal();
        }
    }
}

void NivaloProvisioning::startOutagePortal()
{
    if (_pendingClaimCode.length() > 0U || !_credentials.valid())
    {
        // An unclaimed unit, or a claim in progress: the ordinary setup portal.
        startPortal();
        return;
    }
    // A commissioned unit keeps its saved WLAN: the portal accepts a Wi-Fi change, and the saved
    // network is retried in the background with bounded backoff (AP+STA).
    _changingWifiOnly = true;
    _outagePortal = true;
    _wifiAttempting = false;
    _wifiRetryDelayMs = _wifiRetryDelayMs == 0U
                            ? _config.wifiRetryBaseMs
                            : (_wifiRetryDelayMs >= _config.wifiRetryMaximumMs / 2U ? _config.wifiRetryMaximumMs
                                                                                     : _wifiRetryDelayMs * 2U);
    _wifiRetryAt = millis() + _wifiRetryDelayMs;
    startPortal(true);
    reportOutage();
}

void NivaloProvisioning::serviceOutagePortal()
{
    if (!_outagePortal)
    {
        return;
    }
    const unsigned long now = millis();
    const bool connected = WiFi.status() == WL_CONNECTED;
    if (connected && (_wifiAttempting || NivaloProvisioningTimePolicy::retryDue(now, _wifiRetryAt)))
    {
        // Back on the saved network: close the portal and continue as at startup.
        _outagePortal = false;
        _wifiAttempting = false;
        _changingWifiOnly = false;
        stopPortal();
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        startTimeSync(true);
        return;
    }
    if (!NivaloProvisioningTimePolicy::retryDue(now, _wifiRetryAt))
    {
        return;
    }
    if (_wifiAttempting)
    {
        // The attempt window passed without a connection: wait, longer each time.
        _wifiAttempting = false;
        _wifiRetryDelayMs = _wifiRetryDelayMs >= _config.wifiRetryMaximumMs / 2U ? _config.wifiRetryMaximumMs
                                                                                  : _wifiRetryDelayMs * 2U;
        _wifiRetryAt = now + _wifiRetryDelayMs;
        // Once the wait stops growing, the attempts go on without more lines.
        if (_wifiRetryDelayMs != _reportedWifiRetryMs) reportOutage();
        return;
    }
    _wifiAttempting = true;
    _wifiRetryAt = now + _config.wifiConnectTimeoutMs;
    WiFi.begin(_credentials.wifiSsid.c_str(), _credentials.wifiPassword.c_str());
}

void NivaloProvisioning::resetCliFrame()
{
    _cliFrame.reset(_cliLine);
}

void NivaloProvisioning::handleCliSerial()
{
    if (_cliRestartAt != 0U && (long)(millis() - _cliRestartAt) >= 0)
    {
        if (_cliSerial != NULL) _cliSerial->flush();
        ESP.restart();
        return;
    }
    if (_cliSerial == NULL || _cliLine == NULL) return;
    _cliFrame.expire(millis(), _cliLine);

    size_t processed = 0U;
    while (_cliSerial->available() > 0 && processed++ < 256U)
    {
        const int next = _cliSerial->read();
        if (next < 0) break;
        const NivaloCliFrameResult result = _cliFrame.push(static_cast<char>(next), millis(), _cliLine);
        if (result == NIVALO_CLI_FRAME_READY)
        {
            const size_t length = _cliFrame.length();
            _cliLine[length] = '\0';
            handleCliLine(_cliLine, length);
            resetCliFrame();
            if (_cliRestartAt != 0U) return;
        }
        else if (result == NIVALO_CLI_FRAME_DROPPED) resetCliFrame();
    }
}

void NivaloProvisioning::handleCliLine(char *line, size_t length)
{
    DynamicJsonDocument request(4096);
    if (deserializeJson(request, line, length) != DeserializationError::Ok || !request.is<JsonObject>()) return;
    JsonObject root = request.as<JsonObject>();
    if (!root["schema"].is<const char *>() || !root["requestId"].is<const char *>()) return;
    const String schema = root["schema"].as<String>();
    const String requestId = root["requestId"].as<String>();
    if (!NivaloCliProvisioningPolicy::isRequestId(requestId.c_str(), requestId.length())) return;

    if (schema == "nivalo.cli.identify.v1")
    {
        if (root.size() != 2U)
        {
            sendCliResponse("nivalo.cli.identify.v1", requestId, false);
            return;
        }
        sendCliResponse("nivalo.cli.identify.v1", requestId, true, true);
    }
    else if (schema == "nivalo.cli.provision.v1")
    {
        const bool ok = handleCliProvision(root, requestId);
        sendCliResponse("nivalo.cli.provision.v1", requestId, ok);
        if (ok)
        {
            _cliRestartAt = millis() + 500UL;
            _log.line(NIVALO_LOG_INFO, "USB: new credentials stored; restarting");
        }
    }
    else if (schema == "nivalo.cli.claim.v1")
    {
        if (!handleCliClaim(root, requestId))
            sendCliClaimResponse(requestId, false);
    }
    else if (schema == "nivalo.cli.setup-code.v1")
    {
        // The code is never echoed or logged; the response only says whether it is stored.
        sendCliResponse("nivalo.cli.setup-code.v1", requestId, handleCliSetupCode(root));
    }
}

bool NivaloProvisioning::handleCliClaim(JsonObject root, const String &requestId)
{
    if (!_cliProvisioningAllowed || _cliClaimRequestId.length() > 0U || root.size() != 5U ||
        !root["expectedHardwareId"].is<const char *>() ||
        !root["wifi"].is<JsonObject>() || !root["claim"].is<JsonObject>()) return false;
    JsonObject wifi = root["wifi"].as<JsonObject>();
    JsonObject claim = root["claim"].as<JsonObject>();
    if (wifi.size() != 2U || claim.size() != 1U ||
        !wifi["ssid"].is<const char *>() || !wifi["password"].is<const char *>() ||
        !claim["code"].is<const char *>()) return false;

    const String expectedHardwareId = root["expectedHardwareId"].as<String>();
    const String wifiSsid = wifi["ssid"].as<String>();
    const String wifiPassword = wifi["password"].as<String>();
    String claimCode = claim["code"].as<String>();
    claimCode.toUpperCase();
    if (!NivaloCliProvisioningPolicy::isHardwareId(
            expectedHardwareId.c_str(), expectedHardwareId.length()) ||
        expectedHardwareId != hardwareId() ||
        !NivaloCliProvisioningPolicy::isWifiSsid(wifiSsid.c_str(), wifiSsid.length()) ||
        !NivaloCliProvisioningPolicy::isWifiPassword(wifiPassword.c_str(), wifiPassword.length()) ||
        !NivaloCliProvisioningPolicy::isClaimCode(claimCode.c_str(), claimCode.length())) return false;

    String claimReceipt;
    if (!sha256Text(claimCode, claimReceipt)) return false;
    if (_credentials.valid())
    {
        const bool matches = isLowerHexSha256(_credentials.claimCodeSha256) &&
                             constantTimeEqual(_credentials.claimCodeSha256, claimReceipt) &&
                             _credentials.wifiSsid == wifiSsid &&
                             constantTimeEqual(_credentials.wifiPassword, wifiPassword);
        claimReceipt = "";
        const bool readyState = _state == NIVALO_PROVISIONING_READY;
        const bool ordinaryStartup =
            NivaloCliClaimRecoveryPolicy::isOrdinaryStartup(
                _state == NIVALO_PROVISIONING_CONNECTING_WIFI,
                _state == NIVALO_PROVISIONING_SYNCING_TIME,
                _claimAttempt.valid(),
                _changingWifiOnly);
        const bool recoveryRequired =
            _state == NIVALO_PROVISIONING_STARTING ||
            _state == NIVALO_PROVISIONING_SETUP_PORTAL ||
            _state == NIVALO_PROVISIONING_ERROR;
        const NivaloCliClaimRecoveryAction recoveryAction =
            NivaloCliClaimRecoveryPolicy::resumeAction(
                readyState,
                ordinaryStartup,
                recoveryRequired,
                WiFi.status() == WL_CONNECTED,
                clockPermitsTls());
        const bool mustClearCommittedPending =
            recoveryAction != NIVALO_CLI_CLAIM_PRESERVE_STATE;
        if (!matches || recoveryAction == NIVALO_CLI_CLAIM_REJECT_REPLAY) return false;
        // A committed claim whose protocol state was not finished completes that first; the
        // pending record is its recovery marker. No recovery ACK and no marker cleanup happen
        // before this identity's protocol state reads back (a marker that could not be read at
        // boot leaves nothing to finish it with, so such a unit is refused here).
        if (pendingIdentityWasCommitted(_credentials, _claimAttempt) && !prepareClaimedState(_credentials.deviceId))
            return false;
        if (!protocolStateReady(_credentials.deviceId)) return false;
        if (mustClearCommittedPending && !_store.clearPending()) return false;
        _claimAttempt = NivaloPendingClaimAttempt();
        _pendingClaimCode = "";
        _changingWifiOnly = false;
        switch (recoveryAction)
        {
        case NIVALO_CLI_CLAIM_REJECT_REPLAY:
            return false;
        case NIVALO_CLI_CLAIM_CONNECT_WIFI:
            startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
            break;
        case NIVALO_CLI_CLAIM_SYNC_TIME:
            startTimeSync(true);
            break;
        case NIVALO_CLI_CLAIM_READY:
            _state = NIVALO_PROVISIONING_READY;
            reportReady();
            break;
        case NIVALO_CLI_CLAIM_PRESERVE_STATE:
        default:
            break;
        }
        _log.line(NIVALO_LOG_INFO, "claim: already claimed as device %s; the repeated USB claim is acknowledged",
                  _credentials.deviceId.c_str());
        sendCliClaimResponse(requestId, true);
        return true;
    }
    claimReceipt = "";
    // A new factory claim only on a unit whose saved identity read as never written: one that
    // could not be read may be claimed, and a claim here would replace it.
    if (!NivaloProvisioningBoot::admitsFactoryClaim(_credentialRead)) return false;

    _pending = NivaloRuntimeCredentials();
    _pending.wifiSsid = wifiSsid;
    _pending.wifiPassword = wifiPassword;
    _pendingClaimCode = claimCode;
    const bool reuseCliPendingAttempt = _claimAttempt.valid() && claimCode == _claimAttempt.claimCode;
    if (reuseCliPendingAttempt)
    {
        _claimAttempt.wifiSsid = wifiSsid;
        _claimAttempt.wifiPassword = wifiPassword;
    }
    else if (!createPendingAttempt(claimCode, wifiSsid, wifiPassword)) return false;
    if (!_store.savePending(_claimAttempt)) return false;

    _changingWifiOnly = false;
    _claimFailures = 0U;
    _claimRetryAt = 0U;
    _cliClaimRequestId = requestId;
    _log.line(NIVALO_LOG_INFO, "claim: claim request received over USB");
    startWifi(wifiSsid, wifiPassword);
    return true;
}

bool NivaloProvisioning::handleCliProvision(JsonObject root, const String &requestId)
{
    (void)requestId;
    if (!_cliProvisioningAllowed || _cliClaimRequestId.length() > 0U || root.size() != 4U ||
        !root["wifi"].is<JsonObject>() || !root["mqtt"].is<JsonObject>()) return false;
    JsonObject wifi = root["wifi"].as<JsonObject>();
    JsonObject mqtt = root["mqtt"].as<JsonObject>();
    if (wifi.size() != 2U || mqtt.size() != 7U ||
        !wifi["ssid"].is<const char *>() || !wifi["password"].is<const char *>() ||
        !mqtt["deviceId"].is<const char *>() || !mqtt["host"].is<const char *>() ||
        !mqtt["port"].is<unsigned int>() || !mqtt["useTls"].is<bool>() ||
        !mqtt["clientId"].is<const char *>() || !mqtt["username"].is<const char *>() ||
        !mqtt["password"].is<const char *>()) return false;

    const String wifiSsid = wifi["ssid"].as<String>();
    const String wifiPassword = wifi["password"].as<String>();
    const String deviceId = mqtt["deviceId"].as<String>();
    const String mqttHost = mqtt["host"].as<String>();
    const unsigned int mqttPort = mqtt["port"].as<unsigned int>();
    const String mqttClientId = mqtt["clientId"].as<String>();
    const String mqttUsername = mqtt["username"].as<String>();
    const String mqttPassword = mqtt["password"].as<String>();
    if (!NivaloCliProvisioningPolicy::isWifiSsid(wifiSsid.c_str(), wifiSsid.length()) ||
        !NivaloCliProvisioningPolicy::isWifiPassword(wifiPassword.c_str(), wifiPassword.length()) ||
        !NivaloCliProvisioningPolicy::isCanonicalUuid(deviceId.c_str(), deviceId.length()) ||
        !NivaloCliProvisioningPolicy::isMqttHost(mqttHost.c_str(), mqttHost.length()) ||
        mqttPort > 65535U || !NivaloCliProvisioningPolicy::isTlsPort(static_cast<uint16_t>(mqttPort)) ||
        mqtt["useTls"].as<bool>() != true ||
        !NivaloCliProvisioningPolicy::isMqttIdentity(mqttClientId.c_str(), mqttClientId.length()) ||
        !NivaloCliProvisioningPolicy::isMqttIdentity(mqttUsername.c_str(), mqttUsername.length()) ||
        !NivaloCliProvisioningPolicy::isMqttPassword(mqttPassword.c_str(), mqttPassword.length())) return false;

    NivaloRuntimeCredentials replacement;
    replacement.wifiSsid = wifiSsid;
    replacement.wifiPassword = wifiPassword;
    replacement.deviceId = deviceId;
    replacement.mqttHost = mqttHost;
    replacement.mqttPort = static_cast<uint16_t>(mqttPort);
    replacement.mqttClientId = mqttClientId;
    replacement.mqttUsername = mqttUsername;
    replacement.mqttPassword = mqttPassword;
    if (!replacement.valid()) return false;
    // Manual credentials never create protocol state: they only update a device ID whose journal
    // and boot counter read back on this unit. Anything else (an empty unit, lost or unreadable
    // records, another device ID's history) is refused before anything changes; fresh protocol
    // state comes only from a claim.
    const NivaloIdentityAdmission admission = _deviceState.admitManualCredentials(deviceId.c_str());
    _deviceState.end();
    if (admission != NIVALO_IDENTITY_KEEP || !finishCliProvisioning(replacement, true)) return false;

    _pending = NivaloRuntimeCredentials();
    _claimAttempt = NivaloPendingClaimAttempt();
    _pendingClaimCode = "";
    return true;
}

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
    // A transaction that stopped part-way may have committed.
    _credentialRead = NivaloProvisioningBoot::afterCommit(completed);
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

static bool keepSetupCode(const char *text, size_t length, void *context)
{
    // Anything but 16 characters stays empty and is no valid code.
    if (length == 16U) memcpy(context, text, 17U);
    return true;
}

NivaloStoreRead NivaloProvisioning::readSetupCode(char code[17])
{
    memset(code, 0, 17U);
    // The namespace and the key are both absent until a code is stored over USB.
    const NivaloStoreRead read = nivaloReadNvsTextIn("nivalo-fact", "setupCode", keepSetupCode, code);
    if (read != NIVALO_STORE_OK) return read;
    if (code[16] == '\0' && NivaloCliProvisioningPolicy::isSetupCode(code, 16U)) return NIVALO_STORE_OK;
    memset(code, 0, 17U);
    return NIVALO_STORE_CORRUPT;
}

bool NivaloProvisioning::handleCliSetupCode(JsonObject root)
{
    if (!_cliProvisioningAllowed || root.size() != 4U || !root["expectedHardwareId"].is<const char *>() ||
        !root["setupCode"].is<const char *>()) return false;
    const String expectedHardwareId = root["expectedHardwareId"].as<String>();
    const char *code = root["setupCode"].as<const char *>();
    if (expectedHardwareId != hardwareId() || !NivaloCliProvisioningPolicy::isSetupCode(code, strlen(code))) return false;
    Preferences factory;
    if (!factory.begin("nivalo-fact", false)) return false;
    char stored[17] = {0};
    const bool written = factory.putString("setupCode", code) == 16U &&
                         factory.getString("setupCode", stored, sizeof(stored)) == sizeof(stored) &&
                         strcmp(stored, code) == 0;
    factory.end();
    memset(stored, 0, sizeof(stored));
    if (!written)
    {
        return false;
    }
    _log.line(NIVALO_LOG_INFO, "setup: setup code stored");
    if (_portalRunning || _outagePortal || (_state == NIVALO_PROVISIONING_ERROR && !_credentials.valid()))
    {
        // The old passphrase stops now: the access point and its stations go, and it reopens only
        // with the code just read back. The response follows once that configuration is active
        // (or the access point is off).
        stopPortal();
        startPortal(_outagePortal);
        if (_outagePortal) reportOutage();
    }
    return true;
}

void NivaloProvisioning::sendCliResponse(const char *schema, const String &requestId, bool ok, bool includeIdentity)
{
    if (_cliSerial == NULL) return;
    StaticJsonDocument<384> response;
    response["schema"] = schema;
    response["requestId"] = requestId;
    response["ok"] = ok;
    if (ok && includeIdentity)
    {
        uint8_t mac[6] = {0};
        if (esp_efuse_mac_get_default(mac) != ESP_OK)
        {
            response["ok"] = false;
        }
        else
        {
            char macAddress[18];
            snprintf(macAddress, sizeof(macAddress), "%02X:%02X:%02X:%02X:%02X:%02X",
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
            response["macAddress"] = macAddress;
            response["hardwareId"] = hardwareId();
        }
    }
    writeCliFrame(response);
}

void NivaloProvisioning::writeCliFrame(const JsonDocument &response)
{
    // The frame goes before any queued console line. It is written whole in one call; after a
    // console line cut short on this port that call starts with the line end, so the frame always
    // starts on a line of its own and the line end is only ever lost together with the frame.
    const bool endLine = nivaloConsoleBeforeFrame(_cliSerial);
    char frame[512];
    size_t length = endLine ? 1U : 0U;
    frame[0] = '\n';
    if (measureJson(response) + length + 1U > sizeof(frame))
    {
        // Larger than any response this firmware writes: streamed as before.
        if (endLine) _cliSerial->write('\n');
        serializeJson(response, *_cliSerial);
        _cliSerial->write('\n');
        return;
    }
    length += serializeJson(response, frame + length, sizeof(frame) - length);
    frame[length++] = '\n';
    _cliSerial->write(reinterpret_cast<const uint8_t *>(frame), length);
}

void NivaloProvisioning::sendCliClaimResponse(const String &requestId, bool ok)
{
    if (_cliSerial == NULL) return;
    StaticJsonDocument<256> response;
    response["schema"] = "nivalo.cli.claim.v1";
    response["requestId"] = requestId;
    response["ok"] = ok;
    if (ok)
    {
        const String currentHardwareId = hardwareId();
        if (!_credentials.valid() || !isCanonicalUuid(_credentials.deviceId) ||
            !NivaloCliProvisioningPolicy::isHardwareId(
                currentHardwareId.c_str(), currentHardwareId.length()))
        {
            response["ok"] = false;
        }
        else
        {
            response["hardwareId"] = currentHardwareId;
            response["deviceId"] = _credentials.deviceId;
        }
    }
    writeCliFrame(response);
    _cliSerial->flush();
}

void NivaloProvisioning::failCliClaim()
{
    if (_cliClaimRequestId.length() == 0U) return;
    sendCliClaimResponse(_cliClaimRequestId, false);
    _cliClaimRequestId = "";
}

void NivaloProvisioning::startPortal(bool keepStation)
{
    // Entering local setup terminates any in-flight serial claim. This also
    // covers explicit setup-button and factory-reset interruptions.
    failCliClaim();
    // The setup access point is WPA2-protected by the unit's setup code; there is no open
    // fallback. The portal itself is plain HTTP on that isolated network (see README).
    if (!_credentials.valid() && !NivaloProvisioningBoot::admitsFactoryClaim(_credentialRead))
    {
        // The setup page of a unit without readable credentials takes a claim, which could replace
        // an identity that is only unreadable for now: it stays closed.
        stopPortal();
        _lastError = "Saved credentials unreadable; setup stays closed until a restart reads them";
        _state = NIVALO_PROVISIONING_ERROR;
        _stateStartedAt = millis();
        _log.state(NIVALO_LOG_ERROR, "setup: the saved credentials could not be read, so the setup Wi-Fi stays off; "
                                     "restart the board");
        return;
    }
    char setupCode[17] = {0};
    const NivaloStoreRead codeRead = readSetupCode(setupCode);
    if (codeRead != NIVALO_STORE_OK)
    {
        stopPortal();
        _lastError = "Setup code is not provisioned; provision it over USB (nivalo.cli.setup-code.v1)";
        // An outage keeps retrying the saved WLAN without the access point.
        _state = keepStation ? NIVALO_PROVISIONING_SETUP_PORTAL : NIVALO_PROVISIONING_ERROR;
        _stateStartedAt = millis();
        _portalProblem = codeRead == NIVALO_STORE_MISSING  ? "no setup code is stored"
                         : codeRead == NIVALO_STORE_CORRUPT ? "the stored setup code is not valid"
                                                            : "the setup code could not be read";
        // An outage is reported by startOutagePortal().
        if (keepStation) return;
        if (_credentials.valid())
            _log.state(NIVALO_LOG_ERROR,
                       "setup: %s, so the setup Wi-Fi cannot open. Store one: nivalo device setup-code --port <port>",
                       _portalProblem);
        else
            _log.state(NIVALO_LOG_ERROR,
                       "setup: not claimed, and %s, so the setup Wi-Fi is off. Next: nivalo device setup-code --port "
                       "<port>, or claim over USB: nivalo device claim --port <port>",
                       _portalProblem);
        return;
    }
    if (keepStation)
    {
        // The station stays configured; its retries are paced by serviceOutagePortal(), not by
        // the driver's automatic reconnect, which would keep moving the access point's channel.
        WiFi.setAutoReconnect(false);
        WiFi.mode(WIFI_AP_STA);
    }
    else
    {
        WiFi.disconnect(false, false);
        WiFi.mode(WIFI_AP);
    }
    const String ap = accessPointName();
    bool apStarted = WiFi.softAP(ap.c_str(), setupCode, 1, 0, 1);
    memset(setupCode, 0, sizeof(setupCode));
    // The HTTP server is bound to this address, so the access point must use it.
    const IPAddress address = setupNetworkAddress();
    if (apStarted && WiFi.softAPIP() != address)
        apStarted = WiFi.softAPConfig(address, address, IPAddress(255, 255, 255, 0)) && WiFi.softAPIP() == address;
    if (!apStarted)
    {
        // Leave no access point behind in an earlier configuration.
        stopPortal();
        _lastError = "Setup access point could not start";
        _state = keepStation ? NIVALO_PROVISIONING_SETUP_PORTAL : NIVALO_PROVISIONING_ERROR;
        _stateStartedAt = millis();
        _portalProblem = "the setup Wi-Fi could not start";
        if (!keepStation)
            _log.state(NIVALO_LOG_ERROR, "setup: the setup Wi-Fi could not start; restart the board%s",
                       _credentials.valid() ? "" : ", or claim over USB: nivalo device claim --port <port>");
        return;
    }
    // Captive DNS only while the station is off: its responder binds every interface, so in
    // AP+STA it would also answer on the station's LAN. The outage portal is reached directly at
    // http://192.168.4.1.
    if (_dnsRunning)
    {
        _dns.stop();
        _dnsRunning = false;
    }
    if (!keepStation) _dnsRunning = _dns.start(53, "*", address);
    if (!_webRoutes)
    {
        _web.on("/", HTTP_GET, [this]() { handlePortalRoot(); });
        _web.on("/configure", HTTP_POST, [this]() { handlePortalSubmit(); });
        _web.onNotFound([this]() { handleNotFound(); });
        _webRoutes = true;
    }
    if (!_portalRunning)
    {
        _web.begin();
    }
    _portalRunning = true; _state = NIVALO_PROVISIONING_SETUP_PORTAL; _stateStartedAt = millis();
    _portalProblem = "";
    if (keepStation) return;
    if (_changingWifiOnly)
        _log.state(NIVALO_LOG_INFO,
                   "setup: to change the network, join Wi-Fi \"%s\" (password: the setup code) and open "
                   "http://192.168.4.1; the device keeps its identity",
                   ap.c_str());
    else
        _log.state(NIVALO_LOG_INFO,
                   "setup: waiting to be claimed. Join Wi-Fi \"%s\" (password: the setup code) and open "
                   "http://192.168.4.1, or claim over USB: nivalo device claim --port <port>",
                   ap.c_str());
}

String NivaloProvisioning::accessPointName() const
{
    const String id = hardwareId();
    return String(_config.softApPrefix) + "-" + id.substring(id.length() - 6U);
}
void NivaloProvisioning::stopPortal()
{
    if (_dnsRunning) { _dns.stop(); _dnsRunning = false; }
    if (_portalRunning) { _web.stop(); _portalRunning = false; }
    // Always: stops the access point and disconnects its stations, whatever started it.
    WiFi.softAPdisconnect(true);
}

bool NivaloProvisioning::fromSetupNetwork()
{
    // A station of the setup access point only. The server listens on the access point's address;
    // in AP+STA a LAN client could still route to that address through the station interface, so
    // the client must also come from the access point's own subnet (a forged source address
    // cannot complete the TCP handshake: the reply goes out on the access point).
    WiFiClient client = _web.client();
    const uint32_t ap = WiFi.softAPIP();
    const uint32_t mask = WiFi.softAPSubnetMask();
    const uint32_t local = client.localIP();
    const uint32_t remote = client.remoteIP();
    return ap != 0U && mask != 0U && local == ap && remote != ap && (remote & mask) == (ap & mask);
}
void NivaloProvisioning::enterSetupMode() { _log.line(NIVALO_LOG_INFO, "setup: setup mode requested"); _outagePortal = false; _changingWifiOnly = _credentials.valid(); startPortal(); }
bool NivaloProvisioning::factoryReset()
{
    bool ok = _store.clear();
    _log.line(ok ? NIVALO_LOG_INFO : NIVALO_LOG_ERROR, ok ? "setup: credentials erased" : "setup: erasing the credentials failed");
    // After a failed erase the old identity may still be there: no claim setup page then.
    _credentialRead = ok ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
    _credentials = NivaloRuntimeCredentials(); _outagePortal = false; _changingWifiOnly = false; startPortal(); return ok;
}

void NivaloProvisioning::refuseOffSetupNetwork()
{
    _web.send(403, "text/plain", "Setup is available only on the setup access point");
}

void NivaloProvisioning::handlePortalRoot()
{
    if (!fromSetupNetwork()) { refuseOffSetupNetwork(); return; }
    const char page[] = "<!doctype html><meta name=viewport content='width=device-width'><h1>Nivalo setup</h1>"
        "<form method=post action=/configure><label>Wi-Fi SSID<input name=ssid maxlength=32 required></label>"
        "<label>Wi-Fi password<input name=wifi type=password maxlength=63></label>"
        "<label>One-use claim code<input name=claim type=password maxlength=8></label><button>Connect</button></form>";
    _web.send(200, "text/html", page);
}
void NivaloProvisioning::handlePortalSubmit()
{
    // Configuration is accepted only from the setup access point, never from the station side.
    if (!fromSetupNetwork()) { refuseOffSetupNetwork(); return; }
    String ssid = _web.arg("ssid"), password = _web.arg("wifi"), claim = _web.arg("claim"); claim.toUpperCase();
    if (ssid.length() == 0U || ssid.length() > 32U || password.length() > 63U ||
        (_changingWifiOnly ? claim.length() != 0U :
         !NivaloCliProvisioningPolicy::isClaimCode(claim.c_str(), claim.length())))
    {
        _log.line(NIVALO_LOG_WARNING, "setup: the setup page sent invalid values; nothing was changed");
        _web.send(400, "text/plain", "Invalid setup values");
        return;
    }
    _pending = NivaloRuntimeCredentials(); _pending.wifiSsid = ssid; _pending.wifiPassword = password; _pendingClaimCode = claim;
    if (!_changingWifiOnly)
    {
        bool reusePendingAttempt = _claimAttempt.valid() && claim == _claimAttempt.claimCode;
        if (reusePendingAttempt)
        {
            _claimAttempt.wifiSsid = ssid;
            _claimAttempt.wifiPassword = password;
        }
        else if (!createPendingAttempt(claim, ssid, password))
        {
            _web.send(500, "text/plain", "Could not secure pending claim"); return;
        }
        if (!_store.savePending(_claimAttempt))
        {
            _web.send(500, "text/plain", "Could not secure pending claim"); return;
        }
    }
    if (!_changingWifiOnly) { _claimFailures = 0U; _claimRetryAt = 0U; }
    _log.line(NIVALO_LOG_INFO, _changingWifiOnly ? "setup: new Wi-Fi details received; the setup Wi-Fi closes now"
                                                 : "setup: claim details received; the setup Wi-Fi closes now");
    _web.send(202, "text/plain", "Connecting; this setup network will close."); startWifi(ssid, password);
}
void NivaloProvisioning::handleNotFound()
{
    if (!fromSetupNetwork()) { refuseOffSetupNetwork(); return; }
    _web.sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true); _web.send(302, "text/plain", ""); }

String NivaloProvisioning::hardwareId() const
{
    uint64_t mac = ESP.getEfuseMac(); char value[32]; snprintf(value, sizeof(value), "esp32-%04lx%08lx", (unsigned long)(mac >> 32U), (unsigned long)mac); return value;
}

bool NivaloProvisioning::createPendingAttempt(const String &claimCode, const String &ssidValue, const String &wifiPasswordValue)
{
    mbedtls_entropy_context entropy; mbedtls_ctr_drbg_context random; mbedtls_pk_context key;
    mbedtls_entropy_init(&entropy); mbedtls_ctr_drbg_init(&random); mbedtls_pk_init(&key);
    const char personalization[] = "nivalo-device-claim";
    int result = mbedtls_ctr_drbg_seed(&random, mbedtls_entropy_func, &entropy,
        (const unsigned char *)personalization, sizeof(personalization) - 1U);
    if (result == 0) result = mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (result == 0) result = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key), mbedtls_ctr_drbg_random, &random);
    unsigned char publicPem[512], privatePem[512];
    if (result == 0) result = mbedtls_pk_write_pubkey_pem(&key, publicPem, sizeof(publicPem));
    if (result == 0) result = mbedtls_pk_write_key_pem(&key, privatePem, sizeof(privatePem));
    uint8_t nonceBytes[16] = {0}, credentialBytes[32] = {0};
    if (result == 0) result = mbedtls_ctr_drbg_random(&random, nonceBytes, sizeof(nonceBytes));
    if (result == 0) result = mbedtls_ctr_drbg_random(&random, credentialBytes, sizeof(credentialBytes));
    char nonceText[33]; for (size_t i=0;i<16;i++) snprintf(nonceText+i*2,3,"%02x",nonceBytes[i]);
    unsigned char credentialBase64[64]; size_t credentialLength=0;
    if(result==0) result=mbedtls_base64_encode(credentialBase64,sizeof(credentialBase64),&credentialLength,credentialBytes,sizeof(credentialBytes));
    if(result==0) credentialBase64[credentialLength]='\0';
    String credential=(char*)credentialBase64; credential.replace("+","-"); credential.replace("/","_"); credential.replace("=","");
    uint8_t credentialHash[32] = {0}; char credentialHashText[65] = {0};
    if(result==0) result=mbedtls_sha256_ret((const unsigned char*)credential.c_str(),credential.length(),credentialHash,0);
    for(size_t i=0;i<32;i++) snprintf(credentialHashText+i*2,3,"%02x",credentialHash[i]);
    uint32_t a=esp_random(),b=esp_random(),c=esp_random(),d=esp_random(); char attempt[37];
    snprintf(attempt,sizeof(attempt),"%08lx-%04lx-%04lx-%04lx-%04lx%08lx",(unsigned long)a,(unsigned long)(b>>16),
        (unsigned long)((b&0x0fff)|0x4000),(unsigned long)(((c>>16)&0x3fff)|0x8000),(unsigned long)(c&0xffff),(unsigned long)d);
    String manifest = String("NIVALO-DEVICE-CLAIM-V1\n") + attempt + "\n" + claimCode + "\n" + hardwareId() + "\n" + nonceText + "\n" + credentialHashText + "\n";
    uint8_t hash[32], der[80]; size_t derLength=0, base64Length=0; unsigned char base64[128];
    if (result == 0) result = mbedtls_sha256_ret((const unsigned char *)manifest.c_str(), manifest.length(), hash, 0);
    if (result == 0) result = mbedtls_pk_sign(&key, MBEDTLS_MD_SHA256, hash, sizeof(hash), der, &derLength, mbedtls_ctr_drbg_random, &random);
    if (result == 0) result = mbedtls_base64_encode(base64, sizeof(base64), &base64Length, der, derLength);
    if (result == 0) {
        base64[base64Length]='\0'; _claimAttempt.wifiSsid=ssidValue; _claimAttempt.wifiPassword=wifiPasswordValue;
        _claimAttempt.claimCode=claimCode; _claimAttempt.attemptId=attempt; _claimAttempt.nonce=nonceText;
        _claimAttempt.publicKeyPem=(char*)publicPem; _claimAttempt.privateKeyPem=(char*)privatePem;
        _claimAttempt.mqttCredential=credential; _claimAttempt.credentialSha256=credentialHashText; _claimAttempt.signatureBase64=(char*)base64;
    }
    mbedtls_pk_free(&key); mbedtls_ctr_drbg_free(&random); mbedtls_entropy_free(&entropy); return result == 0 && _claimAttempt.valid();
}

namespace
{
// The claim response is read into a fixed buffer, never beyond device-claim-v1's 3072-byte bound.
class BoundedSink : public Stream
{
public:
    BoundedSink(char *buffer, size_t capacity) : _buffer(buffer), _capacity(capacity) {}
    size_t write(uint8_t value) override { return write(&value, 1U); }
    size_t write(const uint8_t *data, size_t length) override
    {
        if (length > _capacity - _length)
        {
            _overflow = true;
            return 0U;
        }
        memcpy(_buffer + _length, data, length);
        _length += length;
        return length;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
    size_t length() const { return _length; }
    bool overflow() const { return _overflow; }

private:
    char *_buffer;
    size_t _capacity;
    size_t _length = 0U;
    bool _overflow = false;
};

} // namespace

bool NivaloProvisioning::exchangeClaim()
{
    if (!clockPermitsTls()) { _lastError="Clock is not synchronized; claim HTTPS was not attempted"; return false; }
    if (_config.claimUrl == NULL || strncmp(_config.claimUrl, "https://", 8) != 0 || !_claimAttempt.valid()) { _lastError="Pending claim is invalid"; return false; }
    DynamicJsonDocument request(3072); request["attemptId"]=_claimAttempt.attemptId; request["claimCode"]=_claimAttempt.claimCode;
    request["mqttCredential"]=_claimAttempt.mqttCredential; request["hardware"]["hardwareId"]=hardwareId();
    request["hardware"]["hardwareType"]=_config.hardwareType; request["proof"]["algorithm"]="ecdsa-p256-sha256";
    request["proof"]["nonce"]=_claimAttempt.nonce; request["proof"]["credentialSha256"]=_claimAttempt.credentialSha256;
    request["proof"]["publicKeyPem"]=_claimAttempt.publicKeyPem; request["proof"]["value"]=_claimAttempt.signatureBase64;
    String body; serializeJson(request, body);
    WiFiClientSecure tls; tls.setCACert(_config.claimCaCertificate == NULL ? NivaloConnection::defaultCaCertificate() : _config.claimCaCertificate);
    tls.setHandshakeTimeout(NivaloTlsHandshakeTimeoutS);
    HTTPClient http; http.setConnectTimeout(5000); http.setTimeout(5000); http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    if (!http.begin(tls, _config.claimUrl)) { _lastError="Claim HTTPS setup failed"; return false; }
    http.addHeader("Content-Type", "application/json"); int status=http.POST((uint8_t*)body.c_str(), body.length()); body="";
    const size_t capacity = NivaloClaimResponse::MaxBytes;
    if (status != 200 && status != 201)
    {
        http.end();
        // The service gives one generic refusal for every claim it does not accept; the body is
        // never read or shown.
        _lastError = status < 0 ? String("Claim service unreachable: ") + HTTPClient::errorToString(status)
                                : String("Claim refused (HTTP ") + status +
                                      "); check that the code is current and from this environment's console";
        return false;
    }
    if (http.getSize() > (int)capacity) { http.end(); _lastError="Claim response too large"; return false; }
    char *response = new (std::nothrow) char[capacity + 1U];
    if (response == NULL) { http.end(); _lastError="Claim response buffer unavailable"; return false; }
    BoundedSink sink(response, capacity);
    const int read = http.writeToStream(&sink);
    http.end();
    const size_t length = sink.length();
    response[length] = '\0';
    // parse() copies every string out of the buffer, which is wiped and freed straight after.
    NivaloClaimResponse claim;
    const bool parsed = read >= 0 && !sink.overflow() && claim.parse(response, length);
    memset(response, 0, capacity + 1U);
    delete[] response;
    if (!parsed) { _lastError="Claim response invalid"; return false; }
    _pending.deviceId=claim.deviceId(); _pending.mqttHost=claim.mqttHost(); _pending.mqttPort=claim.mqttPort();
    _pending.mqttClientId=claim.mqttClientId(); _pending.mqttUsername=claim.mqttUsername();
    _pending.mqttPassword=_claimAttempt.mqttCredential; _pending.mqttCaCertificate=claim.mqttCaCertificate();
    _pending.devicePrivateKeyPem=_claimAttempt.privateKeyPem;
    if (!sha256Text(_claimAttempt.claimCode, _pending.claimCodeSha256))
    {
        _lastError="Claim response receipt could not be secured";
        return false;
    }
    // The same canonical device ID check the runtime applies, before any probe or promotion.
    if (!_pending.valid() || !nivaloIsUuid(_pending.deviceId.c_str())) { _lastError="Claim response identity invalid"; return false; }
    return true;
}

bool NivaloProvisioning::verifyExistingIdentity()
{
    // Used only for a newly claimed identity, which has no runtime session that the probe could
    // displace (a Wi-Fi change is checked by the device's own counted session instead).
    if (!clockPermitsTls()) { _lastError="Clock is not synchronized; MQTT TLS was not attempted"; return false; }
    WiFiClientSecure tls;
    tls.setCACert(_pending.mqttCaCertificate.length() > 0U ? _pending.mqttCaCertificate.c_str() : NivaloConnection::defaultCaCertificate());
    tls.setTimeout(NivaloTcpConnectTimeoutS);
    tls.setHandshakeTimeout(NivaloTlsHandshakeTimeoutS);
    PubSubClient mqtt(tls);
    mqtt.setServer(_pending.mqttHost.c_str(), _pending.mqttPort);
    mqtt.setSocketTimeout(3);
    bool connected = mqtt.connect(_pending.mqttClientId.c_str(), _pending.mqttUsername.c_str(), _pending.mqttPassword.c_str());
    if (connected) mqtt.disconnect();
    else _lastError = String("The MQTT broker did not accept the new identity: ") + NivaloConnection::describeState(mqtt.state());
    return connected;
}
void NivaloProvisioning::setError(const char *message)
{
    _lastError=message; _state=NIVALO_PROVISIONING_ERROR;
    _log.state(NIVALO_LOG_ERROR, "setup stopped: %s", message);
}

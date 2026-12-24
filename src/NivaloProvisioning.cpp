#include "NivaloProvisioning.h"
#include "NivaloBuildConfig.h"
#include "NivaloChip.h"
#include "NivaloClaimKey.h"
#include "NivaloClaimResponse.h"
#include "NivaloCliClaimRecoveryPolicy.h"
#include "NivaloHardwareId.h"
#include "NivaloConnection.h"
#include "NivaloJsonStrict.h"
#include "NivaloManualProvision.h"
#include "NivaloMemory.h"
#include "NivaloOtaPolicy.h"
#include "NivaloProvisioningBoot.h"
#include "NivaloProvisioningTimePolicy.h"
#include "NivaloStation.h"
#include "NivaloSerialPorts.h"
#include "NivaloSleep.h"
#include "NivaloSha256.h"
#include "NivaloSystemClock.h"
#include "NivaloWifiPower.h"
#include "NivaloWipe.h"
#include "NivaloWire.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <PubSubClient.h>
#include <SPIFFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ctype.h>
#include <stddef.h>
#include <esp_attr.h>
#include <esp_flash_encrypt.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <lwip/dns.h>
#include <lwip/tcpip.h>
#include <esp_task_wdt.h>
#include <esp_wifi.h>
#include <mbedtls/base64.h>
#include <new>
#include <nvs.h>
#include <sdkconfig.h>


// The credential records (NivaloCredentials.cpp) and the store's NVS code
// (NivaloProvisioningStoreCore.h) are main's, moved so the host tests run them.
using namespace NivaloCredentialRecords;

static bool sha256Text(const String &value, String &output)
{
    uint8_t digest[32] = {0};
    if (!nivaloSha256(
            reinterpret_cast<const unsigned char *>(value.c_str()),
            value.length(), digest)) return false;
    char encoded[65] = {0};
    for (size_t index = 0U; index < sizeof(digest); ++index)
        snprintf(encoded + (index * 2U), 3U, "%02x", digest[index]);
    output = encoded;
    nivaloWipe(digest, sizeof(digest));
    return true;
}

namespace
{
// Overwrites a String's characters before it lets them go.
void wipeString(String &text)
{
    for (unsigned int index = 0U; index < text.length(); ++index) text.setCharAt(index, '\0');
    text = "";
}

void wipeCredentials(NivaloRuntimeCredentials &credentials)
{
    wipeString(credentials.wifiSsid);
    wipeString(credentials.wifiPassword);
    wipeString(credentials.deviceId);
    wipeString(credentials.mqttHost);
    wipeString(credentials.mqttClientId);
    wipeString(credentials.mqttUsername);
    wipeString(credentials.mqttPassword);
    wipeString(credentials.mqttCaCertificate);
    wipeString(credentials.devicePrivateKeyPem);
    wipeString(credentials.claimCodeSha256);
    credentials = NivaloRuntimeCredentials();
}


// This build's environment, "staging" or "production"; NULL for a developer build (no environment
// flag), which uses any stored session as before (NivaloSessionEnvironment.h).
const char *buildEnvironment() { return NivaloSessionEnvironment::buildEnvironment(); }

// A broker for the console: "<host>:<port>" when host is a bare host name, else a placeholder, so
// a saved value that is a URL (which could carry user information) is never printed.
void describeBroker(const String &host, uint16_t port, char *out, size_t capacity)
{
    char normalized[254];
    if (NivaloSessionEnvironment::normalizedHost(host.c_str(), normalized, sizeof(normalized)))
        snprintf(out, capacity, "%s:%u", normalized, (unsigned)port);
    else
        snprintf(out, capacity, "(a value that is not a host name)");
}

// A saved device ID for the console: only a canonical UUID is printed.
const char *describeDeviceId(const String &deviceId)
{
    return NivaloCredentialRecords::isCanonicalUuid(deviceId) ? deviceId.c_str() : "(not a device ID)";
}

// What a manual provision sets, compared after a copy (Arduino leaves a String it could not
// allocate empty).
bool sameManualCredentials(const NivaloRuntimeCredentials &a, const NivaloRuntimeCredentials &b)
{
    return a.wifiSsid == b.wifiSsid && a.wifiPassword == b.wifiPassword && a.deviceId == b.deviceId &&
           a.mqttHost == b.mqttHost && a.mqttPort == b.mqttPort && a.mqttClientId == b.mqttClientId &&
           a.mqttUsername == b.mqttUsername && a.mqttPassword == b.mqttPassword && a.environment == b.environment;
}

// The last join of the board's own network, kept in RTC memory across a deep sleep (lost at power-up): with its
// channel and access point the next start's join skips the scan of every channel. A record of another network name,
// or one whose check fails (what power-up leaves there), counts as none; a failed join forgets it, so a moved access
// point costs one slow start, not every one.
struct FastJoin
{
    uint32_t magic;
    uint32_t ssidHash;
    uint8_t channel;
    uint8_t bssid[6];
    uint8_t reserved;
    uint32_t check;
};
RTC_DATA_ATTR FastJoin fastJoin;
const uint32_t FastJoinMagic = 0x314A464EUL;

uint32_t fnv1a(const uint8_t *bytes, size_t length)
{
    uint32_t hash = 2166136261UL;
    for (size_t i = 0U; i < length; i++)
    {
        hash ^= bytes[i];
        hash *= 16777619UL;
    }
    return hash;
}

uint32_t fastJoinCheck(const FastJoin &record)
{
    return fnv1a(reinterpret_cast<const uint8_t *>(&record), offsetof(FastJoin, check));
}

uint32_t ssidHash(const char *ssid)
{
    return fnv1a(reinterpret_cast<const uint8_t *>(ssid), strlen(ssid));
}

void fastJoinForget()
{
    fastJoin = FastJoin();
}

void fastJoinRemember(const char *ssid, uint8_t channel, const uint8_t *bssid)
{
    if (ssid == NULL || ssid[0] == '\0' || bssid == NULL || channel == 0U || channel > 14U)
    {
        fastJoinForget();
        return;
    }
    FastJoin record = FastJoin();
    record.magic = FastJoinMagic;
    record.ssidHash = ssidHash(ssid);
    record.channel = channel;
    memcpy(record.bssid, bssid, sizeof(record.bssid));
    record.check = fastJoinCheck(record);
    fastJoin = record;
}

bool fastJoinRecall(const char *ssid, uint8_t *channel, uint8_t bssid[6])
{
    const FastJoin record = fastJoin;
    if (ssid == NULL || record.magic != FastJoinMagic || record.check != fastJoinCheck(record) ||
        record.ssidHash != ssidHash(ssid) || record.channel == 0U || record.channel > 14U)
    {
        return false;
    }
    *channel = record.channel;
    memcpy(bssid, record.bssid, sizeof(record.bssid));
    return true;
}

// The broker's address, looked up while network time is asked for: lwIP keeps the answer, so the MQTT connection's
// own lookup finds it at once. The answer itself is dropped; a failed lookup costs nothing (the connection asks
// again). host is the credentials' own text: lwIP's task copies it within the tick, and the credentials change only
// on this task when a claim or a USB provision commits, never between a join and its time sync.
void prefetchFound(const char *, const ip_addr_t *, void *) {}

void prefetchLookup(void *host)
{
    ip_addr_t address;
    (void)dns_gethostbyname(static_cast<const char *>(host), &address, prefetchFound, NULL);
}

void prefetchAddress(const char *host)
{
    if (host == NULL || host[0] == '\0')
    {
        return;
    }
    (void)tcpip_callback(prefetchLookup, const_cast<char *>(host));
}
} // namespace

static bool constantTimeEqual(const String &left, const String &right)
{
    if (left.length() != right.length()) return false;
    unsigned char difference = 0U;
    for (size_t index = 0U; index < left.length(); ++index)
        difference |= static_cast<unsigned char>(left[index]) ^
                      static_cast<unsigned char>(right[index]);
    return difference == 0U;
}

// The reads are main's but for the selection rule (NivaloProvisioningStoreCore.h); the console
// reports only the flags they set, one line at most.
bool NivaloProvisioningStore::load(NivaloRuntimeCredentials &credentials)
{
    const bool loaded = _core.load(credentials);
    if (_console == NULL) return loaded;
    if (_core._loadedUnparsed)
        _console->line(NIVALO_LOG_ERROR, "storage: the saved credentials (%s) could not be parsed, so this start has none",
                       _core._loadedSlot);
    // Each line fits one console line (126 bytes with its prefix).
    else if (_core._unusedSlots == NivaloProvisioningStoreCore<NivaloPreferences>::SELECTOR_MISSING)
        _console->line(NIVALO_LOG_ERROR,
                       "storage: saved credentials unused: slot selector missing or unreadable; claim again or provision "
                       "over USB");
    else if (_core._unusedSlots == NivaloProvisioningStoreCore<NivaloPreferences>::SELECTOR_INVALID)
        _console->line(NIVALO_LOG_ERROR,
                       "storage: saved credentials unused: slot selector is not A or B; claim again or provision over USB");
    else if (_core._unusedSlots == NivaloProvisioningStoreCore<NivaloPreferences>::SELECTED_SLOT_MISSING)
        _console->line(NIVALO_LOG_ERROR,
                       "storage: no credentials: selected %s is missing or unreadable; claim again or provision over USB",
                       _core._loadedSlot);
    return loaded;
}
bool NivaloProvisioningStore::commit(const NivaloRuntimeCredentials &credentials, bool report)
{
    const bool committed = _core.commit(credentials);
    // One line, with the actual cause (#82).
    if (report && _core._commitFault != NULL && _console != NULL) _console->line(NIVALO_LOG_ERROR, "storage: %s", _core._commitFault);
    return committed;
}
NivaloStoreRead NivaloProvisioningStore::loadCliStaged(NivaloRuntimeCredentials &credentials)
{
    const NivaloStoreRead staged = _core.loadCliStaged(credentials);
    // As before, anything that is not a stage is no stage, and it is left as it is.
    if (_core._cliStageUnparsed && _console != NULL)
        _console->line(NIVALO_LOG_WARNING,
                       "storage: an interrupted USB provisioning record could not be parsed; it is ignored and kept, "
                       "and the saved credentials are used");
    return staged;
}
// The setup access point's address (the SoftAP default, pinned): the portal's HTTP server listens
// only there, never on the station's LAN address.
static IPAddress setupNetworkAddress() { return IPAddress(192, 168, 4, 1); }

// RTC memory: survives esp_restart(), not a power cycle (NivaloGuardRestarts).
RTC_NOINIT_ATTR static NivaloGuardRestarts nivaloGuardRestarts;

// The station's disconnects and associations (NivaloClaimWifi.h): how many of each, and the last
// disconnect's ESP-IDF reason. Written on Arduino's event task, read by the service task; a reason read
// beside a count it doesn't belong to only makes one attempt's classification that of the next disconnect.
// lastDisconnected says which came last, so a poll that finds both counts moved (an association and a
// disconnect between two polls) knows the station's state now. The event task writes and the service task
// copies them under one lock, so a copy is always one consistent snapshot.
// scansDone counts the scans the radio finished: Arduino calls this after its own handler stored the results and
// set its done bit, so a scan whose count moved has its results in place (NivaloProvisioning::serviceWifiScan()).
struct NivaloStaEvents
{
    uint32_t disconnects;
    uint32_t associations;
    bool lastDisconnected;
    uint8_t reason;
    uint32_t scansDone;
};
static portMUX_TYPE nivaloStaLock = portMUX_INITIALIZER_UNLOCKED;
static NivaloStaEvents nivaloStaEvents = {0U, 0U, false, 0U, 0U};
static void nivaloStaEvent(arduino_event_id_t event, arduino_event_info_t info)
{
    portENTER_CRITICAL(&nivaloStaLock);
    if (event == ARDUINO_EVENT_WIFI_SCAN_DONE)
    {
        ++nivaloStaEvents.scansDone;
    }
    else if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
    {
        nivaloStaEvents.reason = info.wifi_sta_disconnected.reason;
        nivaloStaEvents.lastDisconnected = true;
        ++nivaloStaEvents.disconnects;
    }
    else if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED)
    {
        nivaloStaEvents.lastDisconnected = false;
        ++nivaloStaEvents.associations;
    }
    portEXIT_CRITICAL(&nivaloStaLock);
}
static NivaloStaEvents nivaloStaSnapshot()
{
    portENTER_CRITICAL(&nivaloStaLock);
    const NivaloStaEvents copy = nivaloStaEvents;
    portEXIT_CRITICAL(&nivaloStaLock);
    return copy;
}

// Whether the station's configuration is exactly ssid and password: evidence that a begin() applied the
// claim's details, rather than leaving an earlier configuration (and its connection) in place.
static bool nivaloStationConfiguredFor(const String &ssid, const String &password)
{
    wifi_config_t config;
    if (esp_wifi_get_config(WIFI_IF_STA, &config) != ESP_OK) return false;
    const size_t ssidLength = strnlen(reinterpret_cast<const char *>(config.sta.ssid), sizeof(config.sta.ssid));
    const size_t passwordLength =
        strnlen(reinterpret_cast<const char *>(config.sta.password), sizeof(config.sta.password));
    const bool same = ssidLength == ssid.length() && memcmp(config.sta.ssid, ssid.c_str(), ssidLength) == 0 &&
                      passwordLength == password.length() &&
                      memcmp(config.sta.password, password.c_str(), passwordLength) == 0;
    nivaloWipe(&config, sizeof(config));
    return same;
}

// Why the chip reset, as the guard's restart budget counts it. On the ESP32-C3, C6 and S3 a chip-level
// brown-out reads as ESP_RST_POWERON, on the C3 and S3 a super watchdog reset too (NivaloGuardRestarts).
static NivaloGuardReset guardReset()
{
    switch (esp_reset_reason())
    {
    case ESP_RST_POWERON: return NivaloGuardReset::POWER_ON;
    case ESP_RST_BROWNOUT: return NivaloGuardReset::BROWNOUT;
    case ESP_RST_DEEPSLEEP: return NivaloGuardReset::DEEP_SLEEP;
    default: return NivaloGuardReset::OTHER;
    }
}

// Claim exchanges before a claim gives up. A USB claim's are fewer, and none starts once UsbClaimBudgetMs
// have passed since the request arrived, so its answer comes while the client still waits: an exchange
// and its broker probe take at most about 95 s, so the answer comes within about four minutes (Add
// device waits five).
static const uint8_t ClaimAttempts = 5U;
static const uint8_t UsbClaimAttempts = 3U;
static const uint32_t UsbClaimBudgetMs = 150000UL;

NivaloProvisioning::NivaloProvisioning() : _web(setupNetworkAddress(), 80) {}
NivaloProvisioning::~NivaloProvisioning()
{
    for (size_t index = 0U; index < sizeof(_cliLines) / sizeof(_cliLines[0]); ++index) delete[] _cliLines[index];
}

namespace
{
// The SDK's stock streams, as NivaloCliSession::start() asks about them (NivaloSerialPorts.h).
struct StockCliPorts
{
    typedef void (*DeadlineHint)(Stream *stream, uint32_t deadlineMs);
    // Written as the SDK writes its own (queued, bounded in time; on TinyUSB also with DTR low), also
    // when the caller names it; a stream of the sketch's as before.
    bool stock(Stream *stream) const { return nivaloStockStreamFor(stream) != NULL; }
    // A stock port whose receive queue can't hold a whole request answers reads only.
    const char *changesRefused(Stream *stream) const
    {
        return nivaloStockStreamTakesChanges(stream) ? NULL : NivaloCliReasonReadOnlyPort;
    }
    DeadlineHint deadlineHint() const { return nivaloSerialWriteDeadline; }
};

// What isn't as it should be of the stock ports, when this provisioning serves them (owned), on its own
// console: once begin() has told the console where setup is served (UART0 when that is the only port).
// A sketch that serves them otherwise says it itself (nivaloStockSerialProblem()).
void reportStockSerialProblem(NivaloConsole &log, bool owned)
{
    const char *problem = owned ? nivaloStockSerialProblem() : NULL;
    if (problem != NULL) log.line(NIVALO_LOG_WARNING, "serial: %s", problem);
}
} // namespace

// The CLI session's requests, handed to the provisioning that owns it (NivaloCliSession.h).
struct NivaloProvisioningCli
{
    NivaloProvisioning &provisioning;
    // A request started on stream: from now until reboot the console writes nothing more there, so
    // nothing of it can come before or into a reply (NivaloConsoleQueue.h).
    void cliRequestStarted(size_t stream) { nivaloConsoleCliStarted(provisioning._cli.port(stream)); }
    void cliRead(size_t stream, const char *schema, const char *requestId, JsonObject root)
    {
        provisioning.handleCliRead(stream, schema, requestId, root);
    }
    void cliMutate(size_t stream, const char *schema, const char *requestId, JsonObject root)
    {
        provisioning.handleCliMutation(stream, schema, requestId, root);
    }
};

bool NivaloProvisioning::begin(const NivaloProvisioningConfig &config)
{
    // One start per object: a second begin() changes nothing (its streams, timers, held requests and
    // the claim in progress stay the first one's), and says so.
    if (_begun)
    {
        _log.line(NIVALO_LOG_ERROR, "setup: begin() was called again; nothing was changed (restart the board to "
                                    "apply another configuration)");
        return false;
    }
    _begun = true;
    // The probe's budget for this start, settled first, before any allocation or early return (#87).
    nivaloGuardRestartsAtBoot(nivaloGuardRestarts, guardReset());
    _config = config;
    _log.configure(_config.log);
    // The heap's failed-allocation hook, before a claim connects (NivaloMemory.h).
    (void)nivaloFailedAllocations();
    // Scheme and host lower-cased once here, so admission, attempts and the claim exchange agree.
    // A copy that cannot be allocated stops begin() before anything touches NVS: boot recovery on
    // an empty claim URL would take this service's own pending claim for another's and discard it.
    // A restart then resumes the claim.
    if (!NivaloCredentialRecords::normalizeClaimUrl(config.claimUrl, _claimUrl))
    {
        _config.claimUrl = "";
        setError("Out of memory while preparing the claim URL; restart the board");
        return false;
    }
    if (config.claimUrl != NULL) _config.claimUrl = _claimUrl.c_str();
#if defined(NIVALO_IDENTITY_SOURCE)
    // The claim path links only with an identity of this build's environment (NivaloBuildConfig.h,
    // NIVALO_BUILD_IDENTITY_FUNCTION), whichever claim check the image links.
    (void)NIVALO_BUILD_IDENTITY_FUNCTION();
#endif
    _store.setConsole(&_log);
    // Once per boot, whichever provisioning object asks (a sketch may make another): the claim's Wi-Fi attempts read why
    // the station disconnected and when it associated, and the scan counts its completions. A second registration would
    // count every event twice.
    static bool stationEventsRegistered = false;
    if (!stationEventsRegistered)
    {
        WiFi.onEvent(nivaloStaEvent, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
        WiFi.onEvent(nivaloStaEvent, ARDUINO_EVENT_WIFI_STA_CONNECTED);
        WiFi.onEvent(nivaloStaEvent, ARDUINO_EVENT_WIFI_SCAN_DONE);
        stationEventsRegistered = true;
    }
    // The setup protocol's streams: the caller's one, or the stock ones (NivaloSerialPorts.h), each
    // with its own frame buffer. A stock stream is written as the SDK writes its own (queued, bounded
    // in time; on TinyUSB also with DTR low) also when the caller names it; another stream of the
    // sketch's as before (NivaloCliSession.h).
    _cliOwnsStockStreams = false;
    Stream *streams[sizeof(_cliLines) / sizeof(_cliLines[0])] = {NULL, NULL};
    size_t streamCount = 0U;
    if (_config.enableCliSerial && _config.cliSerial != NULL)
    {
        Stream *stock = nivaloStockStreamFor(_config.cliSerial);
        streams[0] = stock != NULL ? stock : _config.cliSerial;
        streamCount = 1U;
    }
    else if (_config.enableCliSerial)
    {
        streamCount = nivaloStockSerialStreams(streams);
        _cliOwnsStockStreams = true;
    }
    // UART0's frame buffer first: when there is none left for the USB port's, setup goes on over
    // UART0 alone (NivaloCliSession::start()).
    const NivaloCliStart cliStart = _cli.start(
        streams, _cliLines, streamCount,
        []() -> char * { return new (std::nothrow) char[NivaloCliProvisioningPolicy::MaximumLineLength + 1U]; },
        StockCliPorts());
    // Said where the ports' problems are (nivaloStockSerialProblem(), info's usb).
    if (_cliOwnsStockStreams && cliStart == NIVALO_CLI_START_USB_LEFT_OUT) nivaloStockSerialUsbLeftOut();
    // The console writes to UART0 (as well) only while the SDK serves setup there.
    nivaloConsoleSetupOnUart0(_cliOwnsStockStreams && _cli.count() > 0U);
    if (cliStart == NIVALO_CLI_START_NO_STREAM)
    {
        reportStockSerialProblem(_log, _cliOwnsStockStreams);
        setError("CLI serial buffer allocation failed; restart the board");
        return false;
    }
    bool storeAvailable = _store.begin(_config.allowPlaintextNvs);
    // The board's transmit power step (NivaloWifiPower.h), before any join.
    nivaloWifiPowerLoad();
    _cliProvisioningAllowed = storeAvailable && _config.localDeveloperFixture == NULL;
    // What _store.begin() decided; queued only.
    NivaloBannerInfo banner;
    banner.firmwareVersion = _config.firmwareVersion;
    banner.hardware = _config.hardwareType;
    banner.apiUrl = _config.claimUrl;
    banner.storage = _config.localDeveloperFixture != NULL ? "compiled in (local developer fixture)"
                     : _store.storageProtected()           ? "in encrypted NVS"
                     : _config.allowPlaintextNvs           ? "in plain NVS (readable with physical access)"
                                                           : "not stored: NVS is not encrypted";
    _log.banner(banner);
    reportStockSerialProblem(_log, _cliOwnsStockStreams);
    if (!NivaloSessionEnvironment::developerFixtureAllowed(buildEnvironment(), _config.localDeveloperFixture != NULL))
    {
        setError("A local developer fixture is a developer-build feature; this staging or production build refuses it");
        return false;
    }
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
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword); return true;
    }
    if (!storeAvailable)
    {
        setError("Encrypted NVS is required (build with NIVALO_ALLOW_PLAINTEXT_NVS to accept plain NVS)"); return false;
    }
    // An off button (pin -1) configures and reads no pin (NivaloSetupButton.h).
    _setupButton.configure(_config.setupButtonPin, _config.setupButtonActiveLow, (uint32_t)_config.setupButtonHoldMs);
    _setupButton.begin(_setupButtonPin, millis());
    // A USB provisioning stage left by a reset is finished first (a restart runs a failed one
    // again). A pending claim that cannot be read is possibly the recovery marker of an
    // interrupted claim commit: never taken as absent, and left as it is. Credentials whose
    // protocol state reads back need nothing from it; anything else waits for a restart that can
    // read it (or the setup button, which starts over with a new claim).
    // A claim URL of another environment is reported once here, and every claim is refused.
    (void)claimServiceAllowed();
    // #82: the readability gate before anything else reads to decide or writes (stage admission and
    // discard included): a claim record that is there but can't be read holds the board.
    if (const char *record = _store.unreadableClaimRecord())
    {
        holdForUnreadableRecord(record, _store.readOutOfMemory());
        return false;
    }
    // An interrupted USB provision for a broker this build must not use is discarded first, so
    // recovery never commits it or supersedes the pending claim; the saved session stays as it is.
    const NivaloCliStageAdmission stageAdmission = nivaloAdmitCliStage(_store, buildEnvironment());
    if (stageAdmission == NIVALO_CLI_STAGE_UNREADABLE)
    {
        // It read at the gate, not now (#87): recovery may not commit what admission couldn't check.
        holdForUnreadableRecord("cliStage", _store.readOutOfMemory());
        return false;
    }
    if (nivaloStageAdmissionHoldsGuard(stageAdmission))
    {
        // The next start's recovery would commit it: hold the board (#82).
        engageClaimGuard(NivaloClaimGuard::STAGE_UNDISCARDED,
                         "An interrupted USB provision for another broker could not be discarded; no claim and no setup "
                         "until the storage reads again");
        return false;
    }
    switch (stageAdmission)
    {
    case NIVALO_CLI_STAGE_DISCARDED:
        _log.line(NIVALO_LOG_WARNING,
                  "USB: an interrupted USB provision for a broker outside this %s build was discarded; the saved "
                  "session is unchanged",
                  buildEnvironment());
        break;
    default:
        break;
    }
    NivaloBootOperations<NivaloProvisioningStore> operations = {_store,         _deviceState, _credentials, _claimAttempt,
                                                                 NivaloRuntimeCredentials(), _config.claimUrl, false};
    const NivaloProvisioningBoot::Start decided = NivaloProvisioningBoot::decide(operations);
    const NivaloProvisioningBoot::Start admitted = NivaloProvisioningBoot::admitPendingClaim(decided, operations);
    if (decided == NivaloProvisioningBoot::RESUME_CLAIM && admitted != NivaloProvisioningBoot::RESUME_CLAIM)
        _log.line(NIVALO_LOG_WARNING,
                  "claim: the unfinished claim was made for another Nivalo environment, or by older firmware; "
                  "it was discarded unsent. Claim the device again");
    // A saved session of another environment is never used: not connected to, and its claim
    // receipt never acknowledged.
    const NivaloProvisioningBoot::Start start = admitStoredSession(admitted);
    if (NivaloProvisioningBoot::holdsClaimGuard(start))
    {
        // #82: a claim record may hold or name a committed claim (it failed to read after the gate
        // passed). Nothing claims, provisions or opens setup until every record reads. The first
        // cause is kept: the re-probe only names the record.
        const bool outOfMemory = _store.readOutOfMemory();
        const char *record = _store.unreadableClaimRecord();
        holdForUnreadableRecord(record, outOfMemory || _store.readOutOfMemory());
        return false;
    }
    switch (start)
    {
    case NivaloProvisioningBoot::PENDING_DISCARD_FAILED:
        setError("Pending claim for another environment could not be discarded; restart the board");
        return false;
    case NivaloProvisioningBoot::USB_RECOVERY_FAILED:
        // Its commit may have switched the selector: hold the board like an unconfirmed claim (#82).
        if (_store.commitFault() != NULL)
        {
            engageClaimGuard(NivaloClaimGuard::COMMIT_UNCONFIRMED,
                             "Interrupted USB provisioning may be committed, but its credentials can't be confirmed in "
                             "storage; the board waits for the storage to read again (no claim, no setup)");
            return false;
        }
        setError("Interrupted CLI provisioning recovery failed; restart the board");
        return false;
    case NivaloProvisioningBoot::USB_RECOVERED:
        _log.line(NIVALO_LOG_INFO, "USB: finished an interrupted USB provisioning");
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
        break;
    case NivaloProvisioningBoot::PENDING_UNREADABLE:
        setError("Pending claim record unreadable; restart the unit, or hold the setup button to claim it again");
        return false;
    case NivaloProvisioningBoot::CLAIM_CLEANUP_FAILED:
        // A restart finishes the committed claim again.
        setError("Committed claim cleanup recovery failed; restart the board");
        return false;
    case NivaloProvisioningBoot::CLAIM_FINISHED:
        _claimAttempt = NivaloPendingClaimAttempt();
        startWifi(_credentials.wifiSsid, _credentials.wifiPassword);
        break;
    case NivaloProvisioningBoot::RESUME_CLAIM:
        _pendingClaimCode=_claimAttempt.claimCode; _pending.wifiSsid=_claimAttempt.wifiSsid; _pending.wifiPassword=_claimAttempt.wifiPassword;
        // A claim resumed from storage is a change in progress: USB changes wait for it (one at a time).
        (void)_cli.hold(CliSession::NoStream, NULL, CLI_HELD_CLAIM);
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
    // Storage decided what this board is: info.state can say it.
    _claimState.storageRead();
    return true;
}
NivaloProvisioningBoot::Start NivaloProvisioning::admitStoredSession(NivaloProvisioningBoot::Start start)
{
    if (!_credentials.valid()) return start;
    const char *build = buildEnvironment();
    _storedSession = NivaloSessionEnvironment::decide(build, _credentials.environment.c_str(), _credentials.mqttHost.c_str(),
                                                      _credentials.mqttPort);
    if (_storedSession == NivaloSessionEnvironment::USE) return start;
    // Said once per start, and nothing is deleted: a claim replaces the session, or the board is
    // erased. Until then the board starts as an unclaimed one and the session stays in NVS, unused.
    // Only the classified environment, a canonical device ID and a bare host name are printed.
    if (_storedSession == NivaloSessionEnvironment::REFUSE_OTHER_ENVIRONMENT)
        _log.line(NIVALO_LOG_ERROR, "claim: device %s is saved for %s; this image is built for %s, so it does not use it",
                  describeDeviceId(_credentials.deviceId),
                  NivaloSessionEnvironment::name(NivaloSessionEnvironment::otherEnvironment(
                      build, _credentials.environment.c_str(), _credentials.mqttHost.c_str(), _credentials.mqttPort)),
                  build);
    else
    {
        char broker[272];
        describeBroker(_credentials.mqttHost, _credentials.mqttPort, broker, sizeof(broker));
        _log.line(NIVALO_LOG_ERROR,
                  "claim: device %s is saved for broker %s, which is not %s's; this image does not use it",
                  describeDeviceId(_credentials.deviceId), broker, build);
    }
    _log.line(NIVALO_LOG_ERROR,
              "claim: nothing is sent to it. Claim the board again (that replaces it), or erase the board first: "
              "pio run -e <environment> -t erase");
    wipeCredentials(_credentials);
    switch (start)
    {
    case NivaloProvisioningBoot::SAVED_CREDENTIALS:
    case NivaloProvisioningBoot::CLAIM_FINISHED:
    case NivaloProvisioningBoot::USB_RECOVERED:
        return NivaloProvisioningBoot::UNCLAIMED;
    default:
        // A pending claim for this image's service continues, and its commit replaces the session.
        return start;
    }
}

bool NivaloProvisioning::stampEnvironment(NivaloRuntimeCredentials &credentials, const char *source)
{
    // A developer build records no environment of its own and keeps what a Wi-Fi change copied.
    const char *build = buildEnvironment();
    if (build != NULL) credentials.environment = build;
    // Before anything probes, stores or connects to it: only this environment's exact endpoint.
    if (NivaloSessionEnvironment::decide(build, credentials.environment.c_str(), credentials.mqttHost.c_str(),
                                         credentials.mqttPort) == NivaloSessionEnvironment::USE)
        return true;
    char broker[272];
    describeBroker(credentials.mqttHost, credentials.mqttPort, broker, sizeof(broker));
    _log.line(NIVALO_LOG_ERROR, "%s: broker %s is not %s's; this image refuses it", source, broker, build);
    return false;
}

void NivaloProvisioning::startWifi(const String &ssid, const String &password)
{
    _outagePortal = false;
    // A claim's join retries by itself (serviceClaimWifi()): Arduino's auto-reconnect stays off until it
    // connected, so the two never restart one association; a claimed unit's join keeps it on.
    stopPortal(); WiFi.mode(WIFI_STA);
    // A Wi-Fi change from the setup page ends the saved network's running try first: the driver may refuse new details
    // while the station is still joining, and that join must never pass for the change's (joinedRequestedWifi()).
    if (_changingWifiOnly) WiFi.disconnect(false, false);
    if (_pendingClaimCode.length() == 0U || _changingWifiOnly)
    {
        WiFi.setAutoReconnect(true);
        _autoReconnectOverridden = false;
    }
    else
    {
        overrideAutoReconnect();
    }
    // The attempt's baseline before begin(): every station event from here on is this join's.
    _wifiAttempts.reset();
    _wifiAssociatedSinceJoin = false;
    _wifiAttemptEnds[0] = '\0';
    // A claim's join starts at full transmit power, any other at the board's own step (NivaloWifiPower.h).
    if (joiningForClaim()) nivaloWifiPower().startClaim();
    else nivaloWifiPower().startStored();
    beginWifiAttempt();
    // The board's own network, on the channel and access point of its last join (fastJoinRecall()), for a sketch that
    // sleeps (a request in this start, or a wake from the SDK's own sleep); a full scan for any other.
    uint8_t channel = 0U;
    uint8_t bssid[6];
    const wl_status_t begun = !joiningForClaim() && nivaloSleepInUse() && fastJoinRecall(ssid.c_str(), &channel, bssid)
                                  ? WiFi.begin(ssid.c_str(), password.c_str(), channel, bssid)
                                  : WiFi.begin(ssid.c_str(), password.c_str());
    // A change whose details the radio refused fails on the next pass (loop(): this may run in the setup page's
    // request). begin() ends with the station's status, which may be an earlier attempt's failure: a refusal is that
    // answer with the station not configured for the new network.
    _wifiChangeRefused = _changingWifiOnly && begun == WL_CONNECT_FAILED && !nivaloStationConfiguredFor(ssid, password);
    nivaloWifiPowerApply();
    _state = NIVALO_PROVISIONING_CONNECTING_WIFI; _stateStartedAt = millis();
    _wifiLostAt = 0U; _timeSyncFailures = 0U; _timeSyncRetryAt = 0U;
    _timeSyncWaitingToRetry = false;
    _joiningSsid = ssid;
    // A claim starts again: the last one's failure is over.
    if (joiningForClaim())
    {
        _claimFailure = NULL;
        _attemptFailure = NULL;
    }
    _log.state(NIVALO_LOG_INFO, "Wi-Fi: connecting to \"%s\"", ssid.c_str());
}

void NivaloProvisioning::overrideAutoReconnect()
{
    WiFi.setAutoReconnect(false);
    _autoReconnectOverridden = true;
}

void NivaloProvisioning::restoreAutoReconnect()
{
    if (!_autoReconnectOverridden) return;
    WiFi.setAutoReconnect(true);
    _autoReconnectOverridden = false;
}

void NivaloProvisioning::beginWifiAttempt()
{
    _wifiAttempt.begin(millis());
    const NivaloStaEvents events = nivaloStaSnapshot();
    _wifiSeenDisconnects = events.disconnects;
    _wifiSeenAssociations = events.associations;
}

// A join that isn't a claim's has its network: an address on the station; for a Wi-Fi change from the setup page, on
// the requested network and password only, associated since its join began (as a claim's join, serviceClaimWifi()).
// The network the change replaces, back meanwhile, never passes for it: continueAfterTimeSync() saves the change.
bool NivaloProvisioning::joinedRequestedWifi() const
{
    // The address first, then the events: an association is posted before the address.
    if (!nivaloStationUp()) return false;
    if (!_changingWifiOnly) return true;
    return nivaloStaSnapshot().associations != _wifiSeenAssociations && WiFi.SSID() == _pending.wifiSsid &&
           nivaloStationConfiguredFor(_pending.wifiSsid, _pending.wifiPassword);
}

// A claim's join (NivaloClaimWifi.h): an attempt that ended is followed by the next, until one connects,
// the reasons agree that it can't, or the window passes. A claimed unit's own join keeps its outage
// portal (loop()).
void NivaloProvisioning::serviceClaimWifi()
{
    const uint32_t now = millis();
    // The status first, then the events: an association is posted before the address that makes the station
    // connected, so a connected station's association is always in the snapshot.
    const bool connected = nivaloStationUp();
    // The station's events since the last pass, in the order that matters: when both counts moved, the one
    // that came last is the station's state now.
    const NivaloStaEvents events = nivaloStaSnapshot();
    const bool lastDisconnected = events.lastDisconnected;
    const uint8_t lastReason = events.reason;
    const bool disconnected = events.disconnects != _wifiSeenDisconnects;
    const bool associated = events.associations != _wifiSeenAssociations;
    _wifiSeenDisconnects = events.disconnects;
    _wifiSeenAssociations = events.associations;
    if (associated) _wifiAssociatedSinceJoin = true;
    if (disconnected && associated && lastDisconnected)
    {
        _wifiAttempt.associate(now);
        _wifiAttempt.disconnect(now, lastReason);
    }
    else
    {
        if (disconnected) _wifiAttempt.disconnect(now, lastReason);
        if (associated) _wifiAttempt.associate(now);
    }
    // Connected: only on the claim's own network and password, joined since this claim's join began
    // (never a connection an earlier configuration left). The status is read once.
    bool rejectedConnection = false;
    if (connected)
    {
        if (_wifiAssociatedSinceJoin && WiFi.SSID() == _pending.wifiSsid &&
            nivaloStationConfiguredFor(_pending.wifiSsid, _pending.wifiPassword))
        {
            // The device's own reconnects from now on.
            restoreAutoReconnect();
            startTimeSync(true);
            return;
        }
        rejectedConnection = true;
    }
    // The window is checked on every pass, so no attempt outlives it.
    const bool windowPassed = (uint32_t)(now - _stateStartedAt) >= NivaloClaimWifi::WindowMs;
    if (!windowPassed && !rejectedConnection && !_wifiAttempt.ended(now)) return;
    if (rejectedConnection)
        _log.line(NIVALO_LOG_WARNING, "Wi-Fi: connected, but not with the claim's network and password; joining again");
    const uint8_t reason = _wifiAttempt.disconnected && !_wifiAttempt.associated ? _wifiAttempt.reason : 0U;
    noteWifiAttemptEnd();
    // A handshake timeout with a lower transmit power left to try isn't yet a wrong password (NivaloClaimWifi.h).
    const bool powerLeft = !rejectedConnection && NivaloWifiPower::lostAfterAssociation(reason) &&
                           nivaloWifiPowerManaged() && nivaloWifiPower().lowerUntried();
    const char *failure = _wifiAttempts.ended(_wifiAttempt.outcome(), windowPassed, powerLeft, _wifiAttempt.associatedOnce);
    if (failure != NULL)
    {
        reportClaimWifiFailure(failure);
        // The station stops trying: Arduino's reconnect doesn't follow the station's own disconnect. Its
        // auto-reconnect is the sketch's default again.
        WiFi.disconnect(false, false);
        restoreAutoReconnect();
        failClaim(failure);
        startOutagePortal();
        return;
    }
    if (reason != 0U)
        _log.line(NIVALO_LOG_INFO, "Wi-Fi: no connection to \"%s\" yet (reason %u); trying again", _joiningSsid.c_str(),
                  (unsigned)reason);
    else
        _log.line(NIVALO_LOG_INFO, "Wi-Fi: no connection to \"%s\" yet; trying again", _joiningSsid.c_str());
    // An attempt the access point heard and then lost: the next one at a lower transmit power; one it never
    // heard: a higher one (NivaloWifiPower.h).
    if (!rejectedConnection) powerAfterJoin(_wifiAttempt.associatedOnce, _wifiAttempt.disconnected ? _wifiAttempt.reason : 0U);
    // The claim's own network and password again (never the station's configuration, which a failed
    // begin() may have left as it was).
    WiFi.disconnect(false, false);
    beginWifiAttempt();
    WiFi.begin(_pending.wifiSsid.c_str(), _pending.wifiPassword.c_str());
    nivaloWifiPowerApply();
}

void NivaloProvisioning::lowerWifiPower(const char *why)
{
    if (!nivaloWifiPowerManaged()) return;
    NivaloWifiPower::Policy &power = nivaloWifiPower();
    const uint8_t from = power.step();
    if (!power.failed(1U)) return;
    nivaloWifiPowerApply();
    _log.line(NIVALO_LOG_WARNING, "%s; transmit power %s dBm next (was %s)", why, NivaloWifiPower::describe(power.step()),
              NivaloWifiPower::describe(from));
}

// A join the access point never heard: a higher transmit power next (NivaloWifiPower.h).
void NivaloProvisioning::raiseWifiPower(const char *why)
{
    if (!nivaloWifiPowerManaged()) return;
    NivaloWifiPower::Policy &power = nivaloWifiPower();
    const uint8_t from = power.step();
    if (!power.unheard()) return;
    nivaloWifiPowerApply();
    _log.line(NIVALO_LOG_INFO, "%s; transmit power %s dBm next (was %s)", why, NivaloWifiPower::describe(power.step()),
              NivaloWifiPower::describe(from));
}

// A join that ended without a connection: one the access point heard and then lost lowers the transmit power;
// one it never heard raises it (NivaloWifiPower.h).
void NivaloProvisioning::powerAfterJoin(bool associated, uint8_t reason)
{
    if (NivaloWifiPower::joinPointsAtPower(associated, reason))
        lowerWifiPower("Wi-Fi: the network heard the board, then lost it");
    else
        raiseWifiPower("Wi-Fi: the network didn't hear the board");
}

// A join that ended without a connection, but a claim's (serviceClaimWifi() has its own attempts), from the
// station's events since it began.
void NivaloProvisioning::wifiJoinFailed()
{
    const NivaloStaEvents events = nivaloStaSnapshot();
    powerAfterJoin(events.associations != _wifiSeenAssociations,
                   events.disconnects != _wifiSeenDisconnects ? events.reason : 0U);
}

// A claim succeeded at the current step: the board's from now on (NivaloWifiPower.h).
void NivaloProvisioning::keepWifiPower()
{
    NivaloWifiPower::Policy &power = nivaloWifiPower();
    if (!nivaloWifiPowerManaged() || !power.keep()) return;
    if (!nivaloWifiPowerSave())
        _log.line(NIVALO_LOG_WARNING, "Wi-Fi: the transmit power that worked (%s dBm) could not be saved",
                  NivaloWifiPower::describe(power.stored()));
    else if (power.stored() != 0U)
        _log.line(NIVALO_LOG_WARNING, "Wi-Fi: claimed at %s dBm transmit power after failures at full power; the board "
                                      "starts there from now on",
                  NivaloWifiPower::describe(power.stored()));
    else
        _log.line(NIVALO_LOG_INFO, "Wi-Fi: claimed at full transmit power; the board starts there from now on");
}

// How the claim's attempt ended, for the line that gives up (reportClaimWifiFailure()): its disconnect
// reason, "no address" after an association, or "timeout".
void NivaloProvisioning::noteWifiAttemptEnd()
{
    char end[12];
    if (_wifiAttempt.associated) snprintf(end, sizeof(end), "no address");
    else if (_wifiAttempt.disconnected) snprintf(end, sizeof(end), "%u", (unsigned)_wifiAttempt.reason);
    else snprintf(end, sizeof(end), "timeout");
    const size_t used = strlen(_wifiAttemptEnds);
    // The first ones, as many as fit.
    if (used + 2U + strlen(end) < sizeof(_wifiAttemptEnds))
        snprintf(_wifiAttemptEnds + used, sizeof(_wifiAttemptEnds) - used, "%s%s", used > 0U ? ", " : "", end);
}

bool NivaloProvisioning::clockPermitsTls() const
{
    // The same validity as the MQTT session (section 9): an SNTP synchronisation in this boot, at
    // most 6 h old, no unrecovered backward step. A plausible retained wall clock is not enough.
    return nivaloSystemClockValid();
}

void NivaloProvisioning::startTimeSync(bool resetAttempts)
{
    if (resetAttempts)
    {
        // Joined: the channel and access point for the next start's join (kept by every sketch, as one may ask to
        // sleep later in this start), and, for a sketch that sleeps, the broker's address looked up while network
        // time is asked for, so the MQTT connection finds it ready.
        const unsigned long now = millis();
        if (_wifiJoinedAtMs == 0U) _wifiJoinedAtMs = now != 0U ? now : 1U;
        fastJoinRemember(WiFi.SSID().c_str(), (uint8_t)WiFi.channel(), WiFi.BSSID());
        if (nivaloSleepInUse()) prefetchAddress(_credentials.mqttHost.c_str());
    }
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
        // The session this start accepted, so a release build records its own environment.
        _pending.environment = _credentials.environment;
        // The new network is connected and the clock is valid. The identity is checked by the
        // device's own counted MQTT session: a separate probe with the same client ID would
        // displace that session.
        if (stampEnvironment(_pending, "Wi-Fi") && _store.commit(_pending))
        {
            _credentials = _pending; _state = NIVALO_PROVISIONING_READY;
            _log.line(NIVALO_LOG_INFO, "Wi-Fi: \"%s\" saved; the device keeps its identity", _credentials.wifiSsid.c_str());
            reportReady();
            // The setup page's Wi-Fi change is done.
            finishCliMutation(true);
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
        // After a rejoin during a retry wait, the next exchange waits for its time.
        const int32_t waitMs = (int32_t)(_claimRetryAt - millis());
        if (waitMs > 0)
            _log.state(NIVALO_LOG_INFO, "claim: network time OK; exchanging the claim code with %s in %lu s", host,
                       ((unsigned long)waitMs + 999UL) / 1000UL);
        else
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

// A USB claim past its deadline: answered with what held it (the storage gate first: a board that may hold a claim
// it can't confirm answers "storage" and stays held, with its pending record), and the station's join, if it was
// still joining, stopped. The pending attempt stays; a resend or the next start takes it up.
void NivaloProvisioning::expireUsbClaim()
{
    if (!admit(NivaloClaimGuard::EXCHANGE_CLAIM) && _claimGuard.engaged())
    {
        _claimFailure = NivaloClaimFailureStorage;
        failCliClaim();
        return;
    }
    const char *reason = _state == NIVALO_PROVISIONING_CONNECTING_WIFI ? NivaloClaimFailureWifiFailed
                         : _state == NIVALO_PROVISIONING_SYNCING_TIME  ? NivaloClaimFailureTime
                         : _attemptFailure != NULL                     ? _attemptFailure
                                                                       : NivaloClaimFailureTooSlow;
    _log.line(NIVALO_LOG_WARNING, "claim: not done within %lu s of the USB request (%s); it ends here",
              (unsigned long)(UsbClaimBudgetMs / 1000UL), reason);
    if (_state == NIVALO_PROVISIONING_CONNECTING_WIFI)
    {
        WiFi.disconnect(false, false);
        restoreAutoReconnect();
    }
    failClaim(reason);
    startPortal();
}

void NivaloProvisioning::reportClaimWifiFailure(const char *failure)
{
    const char *why = failure == NivaloClaimFailureWifiNotFound
                          ? "network not found; check the name, and that it is a 2.4 GHz network in range"
                      : failure == NivaloClaimFailureWifiRefused
                          ? "the network refused the board; check the password"
                          : "no connection; check the network name and password, and that it is in range";
    _log.line(NIVALO_LOG_WARNING, "Wi-Fi: could not join \"%s\" in %u attempt%s: %s", _joiningSsid.c_str(),
              (unsigned)_wifiAttempts.endedCount(), _wifiAttempts.endedCount() == 1U ? "" : "s", why);
    // How each ended (ESP-IDF disconnect reasons), at the level that shows this line.
    if (nivaloWifiPowerManaged())
        _log.line(NIVALO_LOG_WARNING, "Wi-Fi: the attempts ended with: %s; last transmit power %s dBm", _wifiAttemptEnds,
                  NivaloWifiPower::describe(nivaloWifiPower().step()));
    else
        _log.line(NIVALO_LOG_WARNING, "Wi-Fi: the attempts ended with: %s", _wifiAttemptEnds);
}

void NivaloProvisioning::reportOutage(bool someoneOnSetup)
{
    _reportedSomeoneOnSetup = someoneOnSetup;
    _reportedWifiRetryMs = someoneOnSetup ? _outageRetry.waitMs() : 0U;
    const unsigned long everyS = (_config.wifiRetryBaseMs + 999UL) / 1000UL;
    if (someoneOnSetup)
        _log.state(NIVALO_LOG_WARNING, "Wi-Fi: somebody is on the setup Wi-Fi; trying \"%s\" again in %lu s",
                   _credentials.wifiSsid.c_str(), (unsigned long)((_outageRetry.waitMs() + 999UL) / 1000UL));
    else if (_portalRunning)
        _log.state(NIVALO_LOG_WARNING,
                   "Wi-Fi: trying \"%s\" every %lu s; to change the network meanwhile, join \"%s\" and open "
                   "http://192.168.4.1",
                   _credentials.wifiSsid.c_str(), everyS, accessPointName().c_str());
    else
        _log.state(NIVALO_LOG_WARNING, "Wi-Fi: trying \"%s\" every %lu s (%s, so there is no setup Wi-Fi)",
                   _credentials.wifiSsid.c_str(), everyS, _portalProblem);
}

void NivaloProvisioning::loop()
{
    _log.service();
    handleCliSerial();
    checkClaimGuard();
    if (_portalRunning)
    {
        if (_dnsRunning) _dns.processNextRequest();
        _web.handleClient();
    }
    serviceOutagePortal();
    if (_setupButton.poll(_setupButtonPin, millis())) enterSetupMode();
    // A USB claim ends on its own deadline (its client's wait), in whichever phase it is: joining Wi-Fi, network
    // time, or waiting for an exchange (the retry wait, the identity gate).
    if (usbClaimHeld() && (uint32_t)(millis() - _usbClaimAt) >= UsbClaimBudgetMs &&
        (_state == NIVALO_PROVISIONING_CONNECTING_WIFI || _state == NIVALO_PROVISIONING_SYNCING_TIME ||
         _state == NIVALO_PROVISIONING_CLAIMING))
    {
        expireUsbClaim();
        return;
    }
    if (_state == NIVALO_PROVISIONING_CONNECTING_WIFI)
    {
        if (joiningForClaim())
        {
            serviceClaimWifi();
        }
        else if (_wifiChangeRefused)
        {
            // The saved network stays, and is tried again with the setup Wi-Fi open.
            _log.line(NIVALO_LOG_WARNING, "Wi-Fi: the radio refused the details for \"%s\"; keeping \"%s\"",
                      _joiningSsid.c_str(), _credentials.wifiSsid.c_str());
            failClaim(NivaloClaimFailureWifiFailed);
            startOutagePortal();
        }
        else if (joinedRequestedWifi())
        {
            startTimeSync(true);
        }
        else if (millis() - _stateStartedAt >= _config.wifiConnectTimeoutMs)
        {
            reportWifiFailure();
            wifiJoinFailed();
            // A moved access point costs this one slow start: the next join scans.
            fastJoinForget();
            failClaim(NivaloClaimFailureWifiFailed);
            startOutagePortal();
        }
    }
    else if (_state == NIVALO_PROVISIONING_SYNCING_TIME)
    {
        const unsigned long now = millis();
        if (!nivaloStationUp())
        {
            if (_wifiLostAt == 0U) _wifiLostAt = now;
            else if (NivaloProvisioningTimePolicy::elapsed(now, _wifiLostAt, _config.wifiConnectTimeoutMs))
            {
                _log.line(NIVALO_LOG_WARNING, "Wi-Fi: the connection to \"%s\" was lost while waiting for network time",
                          _joiningSsid.c_str());
                failClaim(NivaloClaimFailureWifiLost);
                startOutagePortal();
            }
            return;
        }
        _wifiLostAt = 0U;
        if (clockPermitsTls())
        {
            if (_timeValidAtMs == 0U) _timeValidAtMs = now != 0U ? now : 1U;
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
                failClaim(NivaloClaimFailureTime);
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
    else if (_state == NIVALO_PROVISIONING_CLAIMING && (int32_t)(millis() - _claimRetryAt) >= 0)
    {
        // A claim attempt, once its retry time has come: admitted first (#82), so a refusal changes
        // nothing but the guard: no invocation withdrawn, no failure recorded.
        if (!admit(NivaloClaimGuard::EXCHANGE_CLAIM))
        {
            // The guard holds the board now: a USB request still waiting is answered once, and released. The
            // guard and the pending record stay; the next start finishes from them.
            if (cliClaimPending() && _cli.holder() != CliSession::NoStream && _claimGuard.engaged())
            {
                _claimFailure = NivaloClaimFailureStorage;
                failCliClaim();
            }
            return;
        }
        // The station lost the network since the last exchange (the core reconnects only for some reasons, once):
        // the claim joins its own network again, at full transmit power (NivaloWifiPower.h), before an exchange
        // that couldn't reach anything uses an attempt. It comes back here once connected, with the time synced.
        if (!nivaloStationUp())
        {
            _log.line(NIVALO_LOG_WARNING, "claim: not connected to \"%s\"; joining it again before the next exchange",
                      _pending.wifiSsid.c_str());
            startWifi(_pending.wifiSsid, _pending.wifiPassword);
            return;
        }
        // A running device's invocation is withdrawn or finishes before its identity can change;
        // nothing is offered while the exchange and the commit below run on this task.
        if (!identityChangeAllowed()) return;
        _attemptFailure = NULL;
        _attemptNoAnswer = false;
        bool claimed = exchangeClaim();
        // The claim exchange (at most 40 s) and the broker probe (about 55 s: DNS, connect, TLS,
        // CONNACK) together can outlast a 60 s task watchdog on this task, so it is fed between
        // them. Without a watchdog on this task this does nothing.
        (void)esp_task_wdt_reset();
        claimed = claimed && verifyExistingIdentity();
        // A connection to Nivalo that got no answer while the station was connected (an HTTP status is an answer):
        // the next exchange at a lower transmit power (NivaloWifiPower.h).
        if (!claimed && _attemptNoAnswer && WiFi.status() == WL_CONNECTED)
            lowerWifiPower("claim: no answer from Nivalo over Wi-Fi");
        if (claimed)
        {
            claimed = _store.commit(_pending, false);
            if (!claimed)
            {
                _lastError = "The claimed identity could not be stored";
                _attemptFailure = NivaloClaimFailureStorage;
            }
            if (!claimed && _store.commitFault() != NULL)
            {
                // The selector may name a committed slot (#82): exchanging the claim again can't help
                // while it can't be read, and setup would treat a claimed board as unclaimed. Stop;
                // the pending claim stays, and the next start finishes or resumes it from what it reads.
                char why[160];
                snprintf(why, sizeof(why), "The claim may be committed, but %s; the board waits for the storage to read "
                         "again (no claim, no setup)", _store.commitFault());
                engageClaimGuard(NivaloClaimGuard::COMMIT_UNCONFIRMED, why);
                return;
            }
        }
        if (claimed)
        {
            _credentials = _pending;
            // The claim replaced any session begin() set aside.
            _storedSession = NivaloSessionEnvironment::USE;
            // A newly claimed device ID starts with highWater 0 and a boot counter. The pending
            // claim stays until that state is durable too; begin() finishes an interrupted commit.
            const bool prepared = prepareClaimedState(_credentials.deviceId);
            if (!prepared || !_store.clearPending())
            {
                _lastError = prepared ? "Committed claim cleanup failed"
                                    : "Device state could not be initialized (the earlier owner's update record or "
                                      "crash dump couldn't be erased, or a write failed)";
                failClaim(NivaloClaimFailureStorage);
                _state = NIVALO_PROVISIONING_ERROR;
                _log.state(NIVALO_LOG_ERROR, "claim: claimed as device %s, but: %s; restart the board to finish",
                           _credentials.deviceId.c_str(), _lastError.c_str());
            }
            else
            {
                _pendingClaimCode = "";
                _claimAttempt = NivaloPendingClaimAttempt();
                _claimFailure = NULL;
                _state = NIVALO_PROVISIONING_READY;
                _log.line(NIVALO_LOG_INFO, "claim: claimed as device %s", _credentials.deviceId.c_str());
                keepWifiPower();
                // A verified commit and cleanup: info.state knows the board's state again.
                _claimState.confirmed();
                reportReady();
                finishCliMutation(true);
            }
        }
        else if (++_claimFailures >= (usbClaimHeld() ? UsbClaimAttempts : ClaimAttempts) ||
                 (usbClaimHeld() && (uint32_t)(millis() - _usbClaimAt) +
                                            min(60000UL, 5000UL * (1UL << (_claimFailures - 1U))) >= UsbClaimBudgetMs))
        {
            _log.line(NIVALO_LOG_WARNING, "claim: gave up after %u attempts (%s); claim again from the setup Wi-Fi or over USB",
                      (unsigned)_claimFailures, _lastError.c_str());
            failClaim(_attemptFailure != NULL ? _attemptFailure : NivaloClaimFailureFailed);
            startPortal();
        }
        else
        {
            _claimRetryAt=millis()+min(60000UL,5000UL*(1UL<<(_claimFailures-1U)));
            _log.line(NIVALO_LOG_WARNING, "claim: attempt %u failed (%s); retrying in %lu s", (unsigned)_claimFailures,
                      _lastError.c_str(), min(60000UL, 5000UL * (1UL << (_claimFailures - 1U))) / 1000UL);
            // The station is already down: the claim joins its network again during the wait (_claimRetryAt still
            // holds the next exchange back). A later drop is caught before the exchange, above.
            if (!nivaloStationUp()) startWifi(_pending.wifiSsid, _pending.wifiPassword);
        }
    }
    else if (_state == NIVALO_PROVISIONING_READY)
    {
        if (nivaloStationUp())
        {
            if (_wifiLostAt != 0U)
                _log.state(NIVALO_LOG_INFO, "Wi-Fi: back on \"%s\"; ready as device %s", _credentials.wifiSsid.c_str(),
                           _credentials.deviceId.c_str());
            _wifiLostAt = 0U;
            _outageRetry.back();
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
    // network is tried in the background (AP+STA; NivaloOutageRetry.h).
    _changingWifiOnly = true;
    _outagePortal = true;
    _outageSeen = true;
    _outageRetry.open(millis(), _config.wifiRetryBaseMs, _config.wifiRetryMaximumMs, _config.wifiConnectTimeoutMs);
    startPortal(true);
    reportOutage(outageAccessPointJoined());
}

void NivaloProvisioning::serviceOutagePortal()
{
    if (!_outagePortal)
    {
        return;
    }
    const unsigned long now = millis();
    // Back: an address on the saved network (never on a change's network that failed and joined later).
    const bool connected =
        nivaloStationUp() && nivaloStationConfiguredFor(_credentials.wifiSsid, _credentials.wifiPassword);
    const bool someoneOnSetup = outageAccessPointJoined();
    // Associated and still without an address: the station's last event was an association (NivaloOutageRetry.h).
    const NivaloStaEvents events = nivaloStaSnapshot();
    const bool associated = events.associations != 0U && !events.lastDisconnected;
    if (connected && (_outageRetry.trying() || _outageRetry.due(now, someoneOnSetup)))
    {
        // Back on the saved network: close the portal and continue as at startup.
        _outagePortal = false;
        _changingWifiOnly = false;
        stopPortal();
        WiFi.mode(WIFI_STA);
        WiFi.setAutoReconnect(true);
        _autoReconnectOverridden = false;
        // The station's step again, if the access point's full power was on when it connected (NivaloWifiPower.h).
        nivaloWifiPowerApply();
        startTimeSync(true);
        return;
    }
    // Every 30 s while nobody is on the setup Wi-Fi; while somebody is, longer each time (NivaloOutageRetry.h).
    switch (_outageRetry.next(now, someoneOnSetup, associated))
    {
    case NivaloOutageRetry::TRY_FAILED:
        // The attempt window passed without a connection. The next attempt's step is decided now; a running setup
        // access point waits at full power.
        wifiJoinFailed();
        fastJoinForget();
        if (_portalRunning) nivaloWifiPowerFull();
        break;
    case NivaloOutageRetry::TRY:
        // The attempt's baseline (wifiJoinFailed()), then the station at the policy's step.
        beginWifiAttempt();
        WiFi.begin(_credentials.wifiSsid.c_str(), _credentials.wifiPassword.c_str());
        nivaloWifiPowerApply();
        break;
    case NivaloOutageRetry::WAIT:
        break;
    }
    // A line when somebody comes to the setup Wi-Fi or leaves it, and while they are on it each time the wait grows;
    // once it stops growing, the attempts go on without more lines.
    if (someoneOnSetup != _reportedSomeoneOnSetup || (someoneOnSetup && _outageRetry.waitMs() != _reportedWifiRetryMs))
        reportOutage(someoneOnSetup);
}

void NivaloProvisioning::handleCliSerial()
{
    if (_cliRestartAt != 0U && (long)(millis() - _cliRestartAt) >= 0)
    {
        settleCliStreams();
        ESP.restart();
        return;
    }
    nivaloServiceStockSerial();
    serviceHeldCliProvision();
    NivaloProvisioningCli handler = {*this};
    _cli.poll(handler);
    // The session's own refusals too (busy, read-only port, oversized) leave before this pass goes on.
    settleCliReplies();
    serviceWifiScan();
    const uint32_t cut = _cli.takeCutReplies();
    if (cut > 0U)
        _log.line(NIVALO_LOG_WARNING, "USB: %lu repl%s to the CLI cut short (the host is not reading)", (unsigned long)cut,
                  cut == 1U ? "y" : "ies");
    const uint32_t oversized = _cli.takeOversizedRequests();
    if (oversized > 0U)
        _log.line(NIVALO_LOG_WARNING, "USB: a request longer than %u bytes was refused (the longest this firmware takes); "
                                      "nothing was changed",
                  (unsigned)NivaloCliProvisioningPolicy::MaximumLineLength);
}

// A provision request the identity gate holds: every stream is still read meanwhile, and any other
// change refused. Once it has gone through it is answered on its stream, and the kept copy wiped.
// Admitted first, each time (#82): one the guard refuses is answered so, before the identity gate is
// asked anything.
void NivaloProvisioning::serviceHeldCliProvision()
{
    if (!cliProvisionHeld()) return;
    bool ok = false;
    if (admit(NivaloClaimGuard::USB_PROVISION))
    {
        if (!identityChangeAllowed()) return;
        ok = commitCliProvision(_cliHeldCredentials);
    }
    answerCliProvision(_cli.holder(), _cli.heldRequestId(), ok);
    releaseHeldCliProvision();
}

void NivaloProvisioning::handleCliRead(size_t stream, const char *schema, const char *requestId, JsonObject root)
{
    if (strcmp(schema, NivaloCliIdentifySchema) == 0)
    {
        if (root.size() != 2U)
        {
            sendCliResponse(stream, NivaloCliIdentifySchema, requestId, false);
            return;
        }
        sendCliResponse(stream, NivaloCliIdentifySchema, requestId, true, true);
    }
    else if (strcmp(schema, NivaloCliInfoSchema) == 0)
        sendCliInfo(stream, requestId, root);
    else if (strcmp(schema, NivaloCliWifiScanSchema) == 0)
        sendCliWifiScan(stream, requestId, root);
}

// Not while another scan runs, a change holds the board or Wi-Fi is joining for a claim or a
// commissioned unit: a scan moves the station across every channel. The setup access point may run (the
// scan shares its radio).
bool NivaloProvisioning::wifiScanAllowed() const
{
    return _config.offerWifiScan && !_scanRunning && !_cli.busy() && !_outagePortal && _state != NIVALO_PROVISIONING_CONNECTING_WIFI &&
           _state != NIVALO_PROVISIONING_SYNCING_TIME && _state != NIVALO_PROVISIONING_CLAIMING &&
           _state != NIVALO_PROVISIONING_STARTING;
}

// Arduino-ESP32 4.0.0's scanNetworks() records when a scan it started began (_scanStarted, protected) and whether it
// is asynchronous (_scanAsync): read through a subclass. Its WIFI_SCANNING_BIT stays set until its own event handler
// took that scan's completion (_scanDone()), which it ignores for a scan it didn't start.
struct NivaloScanCore : public WiFiScanClass
{
    static uint32_t started() { return _scanStarted; }
    static bool async() { return _scanAsync; }
};

// The board's own scans dwell this long on each channel.
static const uint32_t NivaloScanChannelMs = 301U;

// nivalo.cli.wifi-scan.v1 (NivaloCliReply.h): {"schema","requestId"} starts a scan, answered with the
// count once it is done (serviceWifiScan(); the service goes on meanwhile, both ports included);
// {"schema","requestId","index"} answers one network of the last scan.
void NivaloProvisioning::sendCliWifiScan(size_t stream, const char *requestId, JsonObject root)
{
    StaticJsonDocument<256> response;
    JsonObject reply = response.to<JsonObject>();
    if (root.size() == 3U)
    {
        JsonVariant index = root["index"];
        const NivaloWifiScan::Network *network =
            index.is<unsigned int>() ? _wifiScan.at(index.as<unsigned int>()) : NULL;
        nivaloCliReplyHead(reply, NivaloCliWifiScanSchema, requestId, network != NULL);
        if (network != NULL)
            nivaloCliWifiScanNetworkMembers(reply, index.as<unsigned int>(), network->ssid, network->rssi, network->secure);
        writeCliReply(stream, response);
        return;
    }
    if (root.size() != 2U)
    {
        nivaloCliReplyHead(reply, NivaloCliWifiScanSchema, requestId, false);
        writeCliReply(stream, response);
        return;
    }
    // A scan starts only while the core has taken the completion of every scan before it (ours, a sketch's, one
    // stopped): Arduino keeps WIFI_SCANNING_BIT set until its own handler took that scan's completion, and the radio
    // runs one scan at a time. So no earlier scan's completion can arrive during this one and answer it with another
    // scan's networks. A completion Arduino lost on the way (its event allocation failed: the heap ran out) leaves the
    // scanner refused until the board restarts (the SDK never asks scanComplete() about a scan that isn't done); Add
    // device then takes a typed name. No request is answered with an earlier scan's list.
    const bool coreIdle = (WiFiGenericClass::getStatusBits() & WIFI_SCANNING_BIT) == 0;
    if (!coreIdle || !wifiScanAllowed())
    {
        nivaloCliReplyHead(reply, NivaloCliWifiScanSchema, requestId, false);
        reply["reason"] = NivaloCliReasonBusy;
        writeCliReply(stream, response);
        return;
    }
    // The station is needed for the scan; the radio is put back as it was found once it is done.
    _scanModeBefore = (int)WiFi.getMode();
    _scanAddedStation = (_scanModeBefore & WIFI_MODE_STA) == 0;
    _wifiScan.clear();
    // Its completion is the next one counted from here.
    _scansDoneAtStart = nivaloStaSnapshot().scansDone;
    const uint32_t callAt = millis();
    const bool running = (!_scanAddedStation || WiFi.mode((wifi_mode_t)(_scanModeBefore | WIFI_MODE_STA))) &&
                         WiFi.scanNetworks(true, false, false, NivaloScanChannelMs) == WIFI_SCAN_RUNNING;
    // Started by this call: asynchronous, and the core's start mark is from it. A sketch's scan that began between the
    // idle check and the call makes scanNetworks() answer "running" without starting one, and keeps the sketch's mark
    // and mode. This core keeps no other mark of who started a scan, so a sketch's asynchronous scan that began in that
    // moment can't be told apart: its networks, this board's radio's, then answer this request.
    const bool ours = running && NivaloScanCore::async() && (uint32_t)(NivaloScanCore::started() - callAt) < 1000U;
    if (running && !ours)
    {
        // A sketch's scan began between the idle check and the call: it is the sketch's, and so is the radio.
        nivaloCliReplyHead(reply, NivaloCliWifiScanSchema, requestId, false);
        reply["reason"] = NivaloCliReasonBusy;
        writeCliReply(stream, response);
        return;
    }
    if (!running)
    {
        if (_scanAddedStation) (void)WiFi.mode((wifi_mode_t)_scanModeBefore);
        nivaloCliReplyHead(reply, NivaloCliWifiScanSchema, requestId, false);
        reply["reason"] = NivaloClaimFailureFailed;
        writeCliReply(stream, response);
        return;
    }
    _scanRunning = true;
    _scanStartedAt = millis();
    _scanCoreStartedAt = NivaloScanCore::started();
    _scanStream = stream;
    memcpy(_scanRequestId, requestId, strlen(requestId) + 1U);
}

// A scan still running when the radio changes (a claim's join, the setup access point) ends unanswered by
// its result: the stream that asked gets "busy", and the radio is the transition's from now on, never put
// back by the scan. ESP-IDF posts a completion for the stopped scan; until the core took it, no other scan starts.
void NivaloProvisioning::abandonWifiScan()
{
    if (!_scanRunning) return;
    _scanRunning = false;
    (void)esp_wifi_scan_stop();
    _log.line(NIVALO_LOG_INFO, "Wi-Fi: scan stopped (the radio is needed)");
    StaticJsonDocument<192> response;
    JsonObject reply = response.to<JsonObject>();
    nivaloCliReplyHead(reply, NivaloCliWifiScanSchema, _scanRequestId, false);
    reply["reason"] = NivaloCliReasonBusy;
    if (_scanStream < _cli.count()) writeCliReply(_scanStream, response);
    _scanRequestId[0] = '\0';
}

// The scan's answer once it is done (or after ScanLimitMs): the networks a claim could join, kept, and the
// count to the stream and request that asked.
void NivaloProvisioning::serviceWifiScan()
{
    static const uint32_t ScanLimitMs = 15000UL;
    if (!_scanRunning) return;
    // Done once its completion event came: Arduino calls the SDK's handler after its own stored the results.
    // WiFi.scanComplete() isn't asked before: it gives up a scan still running after its timeout. Once done it answers
    // the count.
    // A completion counted since this scan started may be an earlier scan's (its callback can run late, after the core
    // already let this one start): only the core's own flags, this scan no longer running and done, make it this one's.
    const int bits = WiFiGenericClass::getStatusBits();
    const uint32_t counted = nivaloStaSnapshot().scansDone - _scansDoneAtStart;
    const bool finished = counted != 0U && (bits & WIFI_SCANNING_BIT) == 0 && (bits & WIFI_SCAN_DONE_BIT) != 0;
    // Another scan took the scanner over after this one (a sketch's, started from its own completion callback): it
    // counted a second completion, or its marks replaced the board's. Its results aren't the board's, and the scanner
    // is the sketch's: the request is answered busy, nothing freed, the radio left as it is.
    if ((finished || counted > 1U) &&
        (counted != 1U || !NivaloScanCore::async() || NivaloScanCore::started() != _scanCoreStartedAt))
    {
        _scanRunning = false;
        _log.line(NIVALO_LOG_INFO, "Wi-Fi: scan taken over by another scan (the sketch's?); answered busy");
        StaticJsonDocument<192> busy;
        JsonObject refusal = busy.to<JsonObject>();
        nivaloCliReplyHead(refusal, NivaloCliWifiScanSchema, _scanRequestId, false);
        refusal["reason"] = NivaloCliReasonBusy;
        if (_scanStream < _cli.count()) writeCliReply(_scanStream, busy);
        _scanRequestId[0] = '\0';
        return;
    }
    const bool done = finished;
    if (!done && (uint32_t)(millis() - _scanStartedAt) < ScanLimitMs) return;
    _scanRunning = false;
    if (!done)
    {
        // Stopped, and resolved before the next scan starts (sendCliWifiScan()). Its results aren't touched: the
        // event task may be storing them right now.
        (void)esp_wifi_scan_stop();
    }
    const int16_t found = done ? WiFi.scanComplete() : (int16_t)WIFI_SCAN_FAILED;
    for (int16_t index = 0; index < found; ++index)
    {
        const String ssid = WiFi.SSID(index);
        // What the stock core joins: open, or a passphrase with at least WPA2-PSK (its minimum security).
        NivaloWifiScan::Security security = NivaloWifiScan::UNSUPPORTED;
        switch (WiFi.encryptionType(index))
        {
        case WIFI_AUTH_OPEN:
            security = NivaloWifiScan::OPEN;
            break;
        case WIFI_AUTH_WPA2_PSK:
        case WIFI_AUTH_WPA_WPA2_PSK:
        case WIFI_AUTH_WPA3_PSK:
        case WIFI_AUTH_WPA2_WPA3_PSK:
            security = NivaloWifiScan::PASSPHRASE;
            break;
        default:
            break;
        }
        _wifiScan.add(ssid.c_str(), ssid.length(), WiFi.RSSI(index), security);
    }
    // Only a finished scan's results, which are this scan's, are freed.
    if (done) WiFi.scanDelete();
    if (_scanAddedStation) (void)WiFi.mode((wifi_mode_t)_scanModeBefore);
    _log.line(NIVALO_LOG_INFO, "Wi-Fi: scan found %d network%s (%u listed)", found < 0 ? 0 : (int)found,
              found == 1 ? "" : "s", (unsigned)_wifiScan.count());
    StaticJsonDocument<256> response;
    JsonObject reply = response.to<JsonObject>();
    nivaloCliReplyHead(reply, NivaloCliWifiScanSchema, _scanRequestId, found >= 0);
    if (found >= 0)
        nivaloCliWifiScanCountMembers(reply, _wifiScan.count());
    else
        reply["reason"] = NivaloClaimFailureFailed;
    if (_scanStream < _cli.count()) writeCliReply(_scanStream, response);
    _scanRequestId[0] = '\0';
}

// The session has checked that no other mutation is held (NivaloCliSession.h).
void NivaloProvisioning::handleCliMutation(size_t stream, const char *schema, const char *requestId, JsonObject root)
{
    if (strcmp(schema, NivaloCliProvisionSchema) == 0)
    {
        // Admitted first (#82): refused, with nothing changed, while the board may hold a claim it
        // can't confirm.
        if (!admit(NivaloClaimGuard::USB_PROVISION))
        {
            answerCliProvision(stream, requestId, false);
            return;
        }
        NivaloRuntimeCredentials replacement;
        bool ok = parseCliProvision(root, replacement);
        if (ok && !identityChangeAllowed())
        {
            // A running device's invocation is withdrawn or finishes first. The validated request is
            // kept, with its stream and ID, and answered once it has gone through
            // (serviceHeldCliProvision()); one that cannot be kept (out of memory) is refused now.
            ok = holdCliProvision(stream, replacement, requestId);
            wipeCredentials(replacement);
            if (ok) return;
            answerCliProvision(stream, requestId, false);
            return;
        }
        if (ok) ok = commitCliProvision(replacement);
        wipeCredentials(replacement);
        answerCliProvision(stream, requestId, ok);
    }
    else if (strcmp(schema, NivaloCliClaimSchema) == 0)
    {
        const char *refusal = NivaloClaimFailureInvalid;
        if (!handleCliClaim(stream, root, requestId, refusal)) sendCliClaimResponse(stream, requestId, false, refusal);
    }
    else if (strcmp(schema, NivaloCliSetupCodeSchema) == 0)
    {
        // The code is never echoed or logged; the response only says whether it is stored.
        sendCliResponse(stream, NivaloCliSetupCodeSchema, requestId, handleCliSetupCode(root));
    }
}
bool NivaloProvisioning::handleCliClaim(size_t stream, JsonObject root, const char *requestId, const char *&refusal)
{
    // Admitted first: the board may hold a committed claim it can't confirm, so no other claim (#82).
    refusal = NivaloClaimFailureStorage;
    if (!admit(NivaloClaimGuard::USB_CLAIM)) return false;
    refusal = NivaloClaimFailureInvalid;
    if (!claimServiceAllowed()) return false;
    // USB claims need storage they may use (encrypted NVS, or plain NVS the build allows).
    refusal = NivaloClaimFailureStorage;
    if (!_cliProvisioningAllowed) return false;
    refusal = NivaloCliReasonBusy;
    if (cliClaimPending() || _scanRunning) return false;
    refusal = NivaloClaimFailureInvalid;
    if (root.size() != 5U ||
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
    refusal = NivaloClaimFailureFailed;
    if (!sha256Text(claimCode, claimReceipt)) return false;
    if (_credentials.valid())
    {
        // A claimed board takes only the claim it committed again (its receipt), never another code.
        refusal = NivaloClaimRefusedClaimed;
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
                nivaloStationUp(),
                clockPermitsTls());
        const bool mustClearCommittedPending =
            recoveryAction != NIVALO_CLI_CLAIM_PRESERVE_STATE;
        if (!matches || recoveryAction == NIVALO_CLI_CLAIM_REJECT_REPLAY) return false;
        // A committed claim whose protocol state was not finished completes that first; the
        // pending record is its recovery marker. No recovery ACK and no marker cleanup happen
        // before this identity's protocol state reads back (a marker that could not be read at
        // boot leaves nothing to finish it with, so such a unit is refused here).
        refusal = NivaloClaimFailureStorage;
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
        sendCliClaimResponse(stream, requestId, true);
        return true;
    }
    claimReceipt = "";

    _pending = NivaloRuntimeCredentials();
    _pending.wifiSsid = wifiSsid;
    _pending.wifiPassword = wifiPassword;
    _pendingClaimCode = claimCode;
    const bool reuseCliPendingAttempt = _claimAttempt.valid() && claimCode == _claimAttempt.claimCode &&
                                        NivaloCredentialRecords::pendingMadeFor(_claimAttempt, _config.claimUrl);
    if (reuseCliPendingAttempt)
    {
        _claimAttempt.wifiSsid = wifiSsid;
        _claimAttempt.wifiPassword = wifiPassword;
    }
    else if (!createPendingAttempt(claimCode, wifiSsid, wifiPassword))
    {
        refusal = NivaloClaimFailureFailed;
        forgetUnsavedClaim(false);
        return false;
    }
    if (!_store.savePending(_claimAttempt))
    {
        refusal = NivaloClaimFailureStorage;
        forgetUnsavedClaim(true);
        return false;
    }

    _changingWifiOnly = false;
    // Its reply goes to this stream and request ID once the claim is done (finishCliMutation()).
    refusal = NivaloCliReasonBusy;
    if (!_cli.hold(stream, requestId, CLI_HELD_CLAIM)) return false;
    _usbClaimAt = millis();
    _claimFailures = 0U;
    // Due now at any uptime: a 0 would read as the future once millis() passed 2^31 (day 25).
    _claimRetryAt = millis();
    _log.line(NIVALO_LOG_INFO, "claim: claim request received over USB");
    startWifi(wifiSsid, wifiPassword);
    return true;
}

bool NivaloProvisioning::parseCliProvision(JsonObject root, NivaloRuntimeCredentials &replacement)
{
    // The fields are read and checked at their decoded length (NivaloCredentials.cpp), then admitted.
    return _cliProvisioningAllowed && !cliClaimPending() &&
           NivaloCredentialRecords::parseManualProvision(root, replacement) &&
           stampEnvironment(replacement, "USB provision") && admitCliProvision(replacement);
}
bool NivaloProvisioning::admitCliProvision(const NivaloRuntimeCredentials &replacement)
{
    // Manual credentials never create protocol state: they only update a device ID whose journal
    // and boot counter read back on this unit. Anything else (an empty unit, lost or unreadable
    // records, another device ID's history) is refused before anything changes; fresh protocol
    // state comes only from a claim.
    const NivaloIdentityAdmission admission = _deviceState.admitManualCredentials(replacement.deviceId.c_str());
    _deviceState.end();
    return admission == NIVALO_IDENTITY_KEEP;
}

bool NivaloProvisioning::commitCliProvision(const NivaloRuntimeCredentials &replacement)
{
    // The board may hold committed credentials it can't confirm: nothing replaces them meanwhile (#82).
    if (!admit(NivaloClaimGuard::USB_PROVISION)) return false;
    // Admitted again: the request may have waited for the identity gate.
    if (!admitCliProvision(replacement) || !finishCliProvisioning(replacement, true)) return false;
    _pending = NivaloRuntimeCredentials();
    _claimAttempt = NivaloPendingClaimAttempt();
    _pendingClaimCode = "";
    return true;
}

bool NivaloProvisioning::holdCliProvision(size_t stream, const NivaloRuntimeCredentials &replacement,
                                          const char *requestId)
{
    _cliHeldCredentials = replacement;
    if (!sameManualCredentials(_cliHeldCredentials, replacement) ||
        !_cli.hold(stream, requestId, CLI_HELD_PROVISION))
    {
        wipeCredentials(_cliHeldCredentials);
        return false;
    }
    return true;
}

void NivaloProvisioning::releaseHeldCliProvision()
{
    wipeCredentials(_cliHeldCredentials);
    if (cliProvisionHeld()) _cli.release();
}

void NivaloProvisioning::answerCliProvision(size_t stream, const char *requestId, bool ok)
{
    sendCliResponse(stream, NivaloCliProvisionSchema, requestId, ok);
    if (ok)
    {
        // No other mutation until the restart; a scan still running is answered before it.
        _cli.closeMutations();
        abandonWifiScan();
        _cliRestartAt = millis() + 500UL;
        _log.line(NIVALO_LOG_INFO, "USB: new credentials stored; restarting");
    }
}
bool NivaloProvisioning::finishCliProvisioning(const NivaloRuntimeCredentials &replacement, bool stageFirst)
{
    // main's code (NivaloProvisioningStoreCore.h).
    bool activeWritten = false;
    const bool finished =
        nivaloFinishCliProvisioning(_store, _deviceState, replacement, stageFirst, _credentials, &activeWritten);
    if (activeWritten) _storedCredentialsChanged = true;
    return finished;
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

bool NivaloProvisioning::loadSetupCode(char code[17], const char **problem)
{
    // main's read (NivaloProvisioningStoreCore.h). Absent, unreadable and invalid look the same
    // to it (all mean no setup code), so the console says so.
    *problem = "no valid setup code could be read (none is stored yet, or it is unreadable or invalid)";
    return nivaloLoadSetupCode<NivaloPreferences>(code);
}

bool NivaloProvisioning::handleCliSetupCode(JsonObject root)
{
    // Admitted first: refused, with nothing written, while the board may hold a claim it can't confirm (#82).
    if (!admit(NivaloClaimGuard::USB_SETUP_CODE)) return false;
    if (!_cliProvisioningAllowed || root.size() != 4U || !root["expectedHardwareId"].is<const char *>() ||
        !root["setupCode"].is<const char *>()) return false;
    const String expectedHardwareId = root["expectedHardwareId"].as<String>();
    const char *code = root["setupCode"].as<const char *>();
    if (expectedHardwareId != hardwareId() || !NivaloCliProvisioningPolicy::isSetupCode(code, strlen(code))) return false;
    NivaloPreferences factory;
    if (!factory.begin("nivalo-fact", false)) return false;
    char stored[17] = {0};
    const bool written = factory.putString("setupCode", code) == 16U &&
                         factory.getString("setupCode", stored, sizeof(stored)) == sizeof(stored) &&
                         strcmp(stored, code) == 0;
    factory.end();
    nivaloWipe(stored, sizeof(stored));
    if (!written)
    {
        return false;
    }
    _log.line(NIVALO_LOG_INFO, "setup: setup code stored");
    if (_portalRunning || _outagePortal ||
        (_state == NIVALO_PROVISIONING_ERROR && !_credentials.valid() && !_claimGuard.engaged()))
    {
        // The old passphrase stops now: the access point and its stations go, and it reopens only
        // with the code just read back. The response follows once that configuration is active
        // (or the access point is off).
        stopPortal();
        startPortal(_outagePortal);
        if (_outagePortal) reportOutage(outageAccessPointJoined());
    }
    return true;
}

void NivaloProvisioning::sendCliResponse(size_t stream, const char *schema, const char *requestId, bool ok,
                                         bool includeIdentity)
{
    if (stream >= _cli.count()) return;
    StaticJsonDocument<384> response;
    nivaloCliReplyHead(response.to<JsonObject>(), schema, requestId, ok);
    // Referenced by the reply until it is written (NivaloCliReply.h).
    NivaloHardwareIdentity chip;
    char guard[NivaloClaimGuard::DescribeCapacity];
    char journalId[sizeof(NivaloJournal::deviceId)];
    if (ok && includeIdentity)
    {
        if (!nivaloReadHardwareIdentity(chip))
        {
            response["ok"] = false;
        }
        else
        {
            const char *build = buildEnvironment();
            NivaloCliIdentity identity;
            identity.macAddress = chip.macAddress;
            identity.hardwareId = chip.hardwareId;
            identity.environment = build == NULL ? "developer" : build;
            identity.session = _credentials.valid() ? "ok"
                               : _storedSession == NivaloSessionEnvironment::REFUSE_OTHER_ENVIRONMENT
                                   ? "other-environment"
                               : _storedSession == NivaloSessionEnvironment::REFUSE_UNKNOWN_ENVIRONMENT
                                   ? "unknown-environment"
                                   : "none";
            identity.guard = _claimGuard.describe(guard, sizeof(guard));
            // The ID a USB provision would be admitted for: the journal's, which admitCliProvision()
            // compares a request's against, whatever the session (one set aside keeps the journal).
            // None while USB provisioning is off (a developer fixture's build) or a claim is running.
            // Only while a provision would be admitted now: never while another change holds the gate
            // (a claim, the setup page's Wi-Fi change, a held provision), which would refuse it after
            // the CLI had already replaced the device's credential on the platform.
            const bool provisionable = _cliProvisioningAllowed && _deviceState.provisionableDeviceId(journalId);
            _deviceState.end();
            // Not on a port that takes no changes: a provision there is refused.
            identity.deviceId =
                provisionable && _cli.changesRefused(stream) == NULL ? _cli.provisionableDeviceId(journalId) : NULL;
            nivaloCliIdentityMembers(response.as<JsonObject>(), identity);
        }
    }
    writeCliReply(stream, response);
}

// nivalo.cli.info.v1: one part of what the running image is, never a secret (NivaloCliReply.h).
// {"schema","requestId","part"} and nothing else; anything else is answered "ok":false.
void NivaloProvisioning::sendCliInfo(size_t stream, const char *requestId, JsonObject root)
{
    const char *part = root.size() == 3U ? nivaloCliInfoPart(root["part"].as<const char *>()) : NULL;
    StaticJsonDocument<384> response;
    nivaloCliReplyHead(response.to<JsonObject>(), NivaloCliInfoSchema, requestId, part != NULL);
    // Referenced by the reply until it is written (NivaloCliReply.h).
    const String hardware = hardwareId();
    String origin;
    if (part != NULL)
    {
        NivaloCliInfo info;
        info.hardwareId = hardware.c_str();
        const NivaloImageIdentity &image = nivaloRunningImageIdentity();
        if (image.productId[0] != '\0')
        {
            info.productId = image.productId;
            info.securityVersion = image.securityVersion;
        }
        // The chip target the image was built for, and the flash layout measured at boot (none on
        // another table), as the birth reports them (NivaloChip.h).
        info.chipTarget = nivaloRunningChipTarget();
        const NivaloLayout *layout = info.chipTarget != NULL ? nivaloRunningLayout() : NULL;
        if (layout != NULL) info.layoutId = layout->id;
        const char *build = buildEnvironment();
        info.environment = build == NULL ? "developer" : build;
        // Where this image sends a claim code: its claim URL's origin, as a claim attempt records it.
        if (NivaloCredentialRecords::claimOrigin(_config.claimUrl, origin)) info.apiOrigin = origin.c_str();
        if (strcmp(part, NivaloCliInfoState) == 0)
        {
            char code[17] = {0};
            const char *problem = NULL;
            info.setupCode = loadSetupCode(code, &problem);
            nivaloWipe(code, sizeof(code));
        }
        // What storage and the running provisioning confirm: unknown while a storage fault holds the board,
        // before storage was read, or after a pending claim may have been written in part (NivaloClaimState.h).
        const bool claiming = cliClaimPending() || _state == NIVALO_PROVISIONING_CLAIMING ||
                              (_pendingClaimCode.length() > 0U && (_state == NIVALO_PROVISIONING_CONNECTING_WIFI ||
                                                                   _state == NIVALO_PROVISIONING_SYNCING_TIME));
        info.claim = _claimState.claim(_claimGuard.engaged(), _credentials.valid(), claiming);
        // claim: why the last claim since boot failed, while none is held or running.
        info.claimFailure = _claimState.failure(_claimGuard.engaged(), _credentials.valid(), claiming, _claimFailure);
        if (_cli.changesRefused(stream) != NULL) info.port = NivaloCliPortReadOnly;
        info.usb = nivaloUsbSetupStatus();
        nivaloCliInfoMembers(response.as<JsonObject>(), part, info);
    }
    writeCliReply(stream, response);
}

void NivaloProvisioning::sendCliClaimResponse(size_t stream, const char *requestId, bool ok, const char *reason)
{
    if (stream >= _cli.count()) return;
    StaticJsonDocument<256> response;
    // Referenced by the reply until it is written (NivaloCliReply.h).
    const String currentHardwareId = ok ? hardwareId() : String();
    if (ok && (!_credentials.valid() || !isCanonicalUuid(_credentials.deviceId) ||
               !NivaloCliProvisioningPolicy::isHardwareId(currentHardwareId.c_str(), currentHardwareId.length())))
        ok = false;
    nivaloCliReplyHead(response.to<JsonObject>(), NivaloCliClaimSchema, requestId, ok);
    if (ok) nivaloCliClaimMembers(response.as<JsonObject>(), currentHardwareId.c_str(), _credentials.deviceId.c_str());
    else response["reason"] = reason != NULL ? reason : NivaloClaimFailureFailed;
    // No flush() after it: HWCDC's drops everything still queued, this acknowledgement included,
    // once it finds the host gone, and it holds up the loop while the host is stalled.
    writeCliReply(stream, response);
}

// The claim or Wi-Fi change in progress is over: a USB claim's reply goes to the stream and request ID
// that started it, and the next change may start. A held provision ends only through
// serviceHeldCliProvision().
void NivaloProvisioning::finishCliMutation(bool ok)
{
    if (!_cli.held() || cliProvisionHeld()) return;
    if (cliClaimPending() && _cli.holder() != CliSession::NoStream)
        sendCliClaimResponse(_cli.holder(), _cli.heldRequestId(), ok,
                             ok ? NULL : _claimFailure != NULL ? _claimFailure : NivaloClaimFailureFailed);
    _cli.release();
}

void NivaloProvisioning::writeCliReply(size_t stream, JsonVariantConst response)
{
    // Every reply answers a request, so the console already writes nothing to this stream
    // (NivaloConsoleQueue.h); said once more here, so that holds whatever calls this.
    nivaloConsoleCliStarted(_cli.port(stream));
    if (!_cli.reply(stream, response))
        _log.line(NIVALO_LOG_WARNING, "USB: a reply to the CLI was cut short (the host is not reading)");
    settleCliReplies();
}

void NivaloProvisioning::settleCliReplies()
{
    // Only the streams that replied since the last pass, each pass pumping every one of them, the session's
    // frames and its port's own queue (the S2's TinyUSB), so a port that stalls (a UART held by CTS) never
    // costs another its reply. A host waiting for an answer reads it within milliseconds; one that doesn't
    // read costs at most the reply's own deadline, after which the reply is gone anyway.
    bool replied[CliSession::Capacity] = {false, false};
    bool any = false;
    for (size_t stream = 0U; stream < _cli.count() && stream < CliSession::Capacity; ++stream)
    {
        replied[stream] = _cli.takeReplied(stream);
        any = any || replied[stream];
    }
    if (!any) return;
    const uint32_t until = millis() + CliSession::WriteDeadlineMs;
    for (;;)
    {
        _cli.pump();
        bool left = false;
        for (size_t stream = 0U; stream < _cli.count() && stream < CliSession::Capacity; ++stream)
        {
            if (!replied[stream]) continue;
            if (!nivaloPumpStockStream(_cli.port(stream))) left = true;
            if (!_cli.streamIdle(stream)) left = true;
        }
        if (!left || (int32_t)(until - millis()) <= 0) return;
        delay(1);
    }
}

void NivaloProvisioning::failCliClaim() { finishCliMutation(false); }

void NivaloProvisioning::failClaim(const char *reason)
{
    // Only a claim's failure: a claimed unit's Wi-Fi change or start fails without one.
    if (joiningForClaim() || cliClaimPending()) _claimFailure = reason;
    failCliClaim();
}

// A claim refused before it started: nothing of it stays in RAM to be sent later. When its pending
// record may have been written in part, info.state reports the claim state as unknown until the board
// restarts and reads storage again.
void NivaloProvisioning::forgetUnsavedClaim(bool storeMayDiffer)
{
    _pendingClaimCode = "";
    _pending = NivaloRuntimeCredentials();
    _claimAttempt = NivaloPendingClaimAttempt();
    if (storeMayDiffer) _claimState.saveFailed();
}

// Before a restart: queued replies leave within their deadline, then what the stock streams hold gets
// a moment, when this provisioning owns them. Nothing waits on a stream without a deadline.
void NivaloProvisioning::settleCliStreams()
{
    _cli.drain(millis() + CliSession::WriteDeadlineMs);
    if (_cliOwnsStockStreams) nivaloSettleStockSerial(30U);
}

void NivaloProvisioning::startPortal(bool keepStation)
{
    // Every way into setup comes here: never while the board may hold a committed claim (#82).
    // Admitted first, so a refusal changes nothing but the guard.
    if (!admit(NivaloClaimGuard::OPEN_SETUP))
    {
        _log.line(NIVALO_LOG_WARNING, "setup: not opened: the board may hold a claim its storage can't confirm yet");
        return;
    }
    // Entering local setup terminates any in-flight serial claim. This also
    // covers explicit setup-button and factory-reset interruptions.
    // A held Wi-Fi change of the setup page's ends here too.
    if (cliClaimPending()) _claimFailure = NivaloClaimFailureInterrupted;
    failCliClaim();
    // The radio is the portal's from here: a scan still running ends.
    abandonWifiScan();
    // A claim's join that ended here leaves auto-reconnect as the sketch expects it (the outage portal
    // turns it off again below, on purpose).
    restoreAutoReconnect();
    // The setup access point is WPA2-protected by the unit's setup code; there is no open
    // fallback. The portal itself is plain HTTP on that isolated network (see README).
    char setupCode[17] = {0};
    const char *codeProblem = "";
    if (!loadSetupCode(setupCode, &codeProblem))
    {
        stopPortal();
        _lastError = "Setup code is not provisioned; provision it over USB (nivalo.cli.setup-code.v1)";
        // An outage keeps retrying the saved WLAN without the access point.
        _state = keepStation ? NIVALO_PROVISIONING_SETUP_PORTAL : NIVALO_PROVISIONING_ERROR;
        _stateStartedAt = millis();
        _portalProblem = codeProblem;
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
        overrideAutoReconnect();
        WiFi.mode(WIFI_AP_STA);
    }
    else
    {
        WiFi.disconnect(false, false);
        WiFi.mode(WIFI_AP);
    }
    // The setup access point at the radio's full power; an outage's station attempts set their own step
    // (NivaloWifiPower.h).
    nivaloWifiPowerFull();
    const String ap = accessPointName();
    bool apStarted = WiFi.softAP(ap.c_str(), setupCode, 1, 0, 1);
    nivaloWipe(setupCode, sizeof(setupCode));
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
    // Every radio transition passes here (startWifi(), the portal, a held board): a scan still running ends.
    abandonWifiScan();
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
bool NivaloProvisioning::personSetupOpen() const
{
    return (_portalRunning && !_outagePortal) || _state == NIVALO_PROVISIONING_CLAIMING ||
           _pendingClaimCode.length() > 0U || _cli.busy() || _setupButton.holding();
}

bool NivaloProvisioning::outageAccessPointJoined() const
{
    return _outagePortal && _portalRunning && WiFi.softAPgetStationNum() > 0;
}

void NivaloProvisioning::enterSetupMode()
{
    // The setup button: refused while the board may hold a claim its storage can't confirm (#82).
    if (!admit(NivaloClaimGuard::OPEN_SETUP))
    {
        _log.line(NIVALO_LOG_WARNING, "setup: refused: the board may hold a claim its storage can't confirm yet; it "
                                      "restarts once the storage reads again");
        return;
    }
    _log.line(NIVALO_LOG_INFO, "setup: setup mode requested"); _outagePortal = false; _changingWifiOnly = _credentials.valid(); startPortal();
}
bool NivaloProvisioning::factoryReset()
{
    // Verified: every record reads as absent afterwards. Only that lifts the claim guard (#82).
    const bool ok = _store.clear() && _store.erased();
    if (!ok)
    {
        // The identity may have survived: the guard holds the board, whatever held before (erased()
        // engages it). The RAM state stays, no portal opens, and the failure is the board's error.
        _claimGuard.erased(false);
        engageClaimGuard(NivaloClaimGuard::ERASE_UNVERIFIED,
                         "Erasing the credentials failed or couldn't be verified, so the board may still be claimed; "
                         "no claim and no setup until the storage reads again");
        return false;
    }
    _log.line(NIVALO_LOG_INFO, "setup: credentials erased");
    // A verified erase: info.state knows the board's state again.
    _claimState.confirmed();
    // A session begin() set aside is gone with them, so USB identification no longer reports it.
    _storedSession = NivaloSessionEnvironment::USE;
    _claimGuard.erased(true);
    _credentials = NivaloRuntimeCredentials(); _outagePortal = false; _changingWifiOnly = false; startPortal(); return true;
}


// Every guarded entry's first statement. A refusal changes nothing but the guard: no invocation is
// withdrawn, no claim failed, no state or error set. When the gate engages the guard here, its probe
// starts and one line says why.
bool NivaloProvisioning::admit(NivaloClaimGuard::Request request)
{
    const bool held = _claimGuard.engaged();
    if (_claimGuard.admit(request, _store)) return true;
    if (!held && _claimGuard.unreadableRecord() != NULL)
    {
        _claimGuardCheckAt = millis() + NivaloClaimGuardCheckMs;
        char why[200];
        describeUnreadableRecord(_claimGuard.unreadableRecord(), _store.readOutOfMemory(), why, sizeof(why));
        _log.line(NIVALO_LOG_ERROR, "storage: %s", why);
    }
    return false;
}

void NivaloProvisioning::describeUnreadableRecord(const char *record, bool outOfMemory, char *why, size_t capacity)
{
    if (outOfMemory)
        snprintf(why, capacity, "There wasn't memory to read the claim record %s, so the board may be claimed; no "
                 "claim and no setup until it reads (power-cycle the board if this persists)", record);
    else
        snprintf(why, capacity, "The claim record %s can't be read, so the board may be claimed; it waits for the "
                 "storage to read again (no claim, no setup)", record);
}

// record NULL: the boot found one unreadable, but the re-probe that would name it read every record
// (#89). The log says so; identify reports a plain "unreadable", never a diagnostic cut short.
void NivaloProvisioning::holdForUnreadableRecord(const char *record, bool outOfMemory)
{
    char why[200];
    describeUnreadableRecord(record == NULL ? "(it read once more since)" : record, outOfMemory, why, sizeof(why));
    engageClaimGuard(NivaloClaimGuard::RECORD_UNREADABLE, why, record);
}

void NivaloProvisioning::engageClaimGuard(NivaloClaimGuard::Cause cause, const char *why, const char *record)
{
    _claimGuard.engage(cause, record);
    holdBoard(why);
}

void NivaloProvisioning::holdBoard(const char *why)
{
    if (cliClaimPending()) _claimFailure = NivaloClaimFailureStorage;
    failCliClaim();
    if (_portalRunning || _outagePortal) stopPortal();
    // A claim's join (or the outage portal) turned auto-reconnect off; a held board's sketch gets it back. One
    // provisioning never turned off stays as the sketch set it.
    restoreAutoReconnect();
    _outagePortal = false;
    _claimGuardCheckAt = millis() + NivaloClaimGuardCheckMs;
    // One line per fault: its cause and what the board does now. Each caller is one event (a held
    // board makes no further claim, so none repeats).
    setError(why);
}

// While the guard holds, the store is read again now and then; once every claim record reads (the
// gate a start passes first), the board restarts and that start finishes from it (the committed
// identity, or the same pending claim). It never restarts while a record still fails, and at most
// once per power-on (nivaloGuardMayRestart()), so neither a broken store nor a start that fails for
// another reason can loop; after that the board stays held until a power cycle or a verified erase.
void NivaloProvisioning::checkClaimGuard()
{
    if (!_claimGuard.engaged() || _claimGuardRestartSpent || (long)(millis() - _claimGuardCheckAt) < 0) return;
    _claimGuardCheckAt = millis() + NivaloClaimGuardCheckMs;
    const bool readable = _store.unreadableClaimRecord() == NULL;
    if (!nivaloGuardMayRestart(readable, nivaloGuardRestarts))
    {
        if (!readable) return;
        _claimGuardRestartSpent = true;
        _log.line(NIVALO_LOG_ERROR, "storage: the claim records read again, but the board restarts for them only once "
                                    "per power-on (it did, or a brown-out reset lost the count); power-cycle it, or "
                                    "erase it");
        return;
    }
    _log.line(NIVALO_LOG_INFO, "storage: the credential store reads again; restarting to finish the claim");
    _log.service();
    // What is queued goes out first, the restart would drop it: the console's lines, and on the CLI's
    // streams a reply just written, such as a refused claim's.
    settleCliStreams();
    ESP.restart();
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
    // Configuration is accepted only from the setup access point, never from the station side: that
    // refusal changes nothing, so it comes first (#87), and a station-side request never runs the gate.
    if (!fromSetupNetwork()) { refuseOffSetupNetwork(); return; }
    // One change at a time, across USB and this page (NivaloCliSession.h): refused before anything
    // reads storage.
    if (_cli.busy())
    {
        _web.send(503, "text/plain", "Another setup change is in progress; nothing was changed");
        return;
    }
    // Then admitted (#82): refused while the board may hold a claim it can't confirm.
    if (!admit(NivaloClaimGuard::SUBMIT_SETUP))
    {
        _web.send(503, "text/plain", "The board may hold a claim its storage can't confirm yet; nothing was changed");
        return;
    }
    String ssid = _web.arg("ssid"), password = _web.arg("wifi"), claim = _web.arg("claim"); claim.toUpperCase();
    if (ssid.length() == 0U || ssid.length() > 32U || password.length() > 63U ||
        (_changingWifiOnly ? claim.length() != 0U :
         !NivaloCliProvisioningPolicy::isClaimCode(claim.c_str(), claim.length())))
    {
        _log.line(NIVALO_LOG_WARNING, "setup: the setup page sent invalid values; nothing was changed");
        _web.send(400, "text/plain", "Invalid setup values");
        return;
    }
    if (!_changingWifiOnly && !claimServiceAllowed())
    {
        _web.send(500, "text/plain", "This device's firmware is set up for another Nivalo environment and cannot be claimed");
        return;
    }
    _pending = NivaloRuntimeCredentials(); _pending.wifiSsid = ssid; _pending.wifiPassword = password; _pendingClaimCode = claim;
    if (!_changingWifiOnly)
    {
        bool reusePendingAttempt = _claimAttempt.valid() && claim == _claimAttempt.claimCode &&
                                   NivaloCredentialRecords::pendingMadeFor(_claimAttempt, _config.claimUrl);
        if (reusePendingAttempt)
        {
            _claimAttempt.wifiSsid = ssid;
            _claimAttempt.wifiPassword = password;
        }
        else if (!createPendingAttempt(claim, ssid, password))
        {
            forgetUnsavedClaim(false);
            _web.send(500, "text/plain", "Could not secure pending claim"); return;
        }
        if (!_store.savePending(_claimAttempt))
        {
            forgetUnsavedClaim(true);
            _web.send(500, "text/plain", "Could not secure pending claim"); return;
        }
    }
    if (!_changingWifiOnly) { _claimFailures = 0U; _claimRetryAt = millis(); }
    // This page's claim or Wi-Fi change holds the shared gate until it succeeds or fails
    // (finishCliMutation()): USB changes are refused meanwhile.
    (void)_cli.hold(CliSession::NoStream, NULL, _changingWifiOnly ? CLI_HELD_WIFI : CLI_HELD_CLAIM);
    _log.line(NIVALO_LOG_INFO, _changingWifiOnly ? "setup: new Wi-Fi details received; the setup Wi-Fi closes now"
                                                 : "setup: claim details received; the setup Wi-Fi closes now");
    _web.send(202, "text/plain", "Connecting; this setup network will close."); startWifi(ssid, password);
}
void NivaloProvisioning::handleNotFound()
{
    if (!fromSetupNetwork()) { refuseOffSetupNetwork(); return; }
    _web.sendHeader("Location", String("http://") + WiFi.softAPIP().toString(), true); _web.send(302, "text/plain", ""); }

// Empty when the eFuse can't be read: no claim, setup code or provisioning matches it then (isHardwareId()).
String NivaloProvisioning::hardwareId() const
{
    NivaloHardwareIdentity chip;
    return nivaloReadHardwareIdentity(chip) ? String(chip.hardwareId) : String();
}

bool NivaloProvisioning::claimServiceAllowed()
{
    if (NivaloBuild::claimUrlAllowed(_config.claimUrl)) return true;
    // Hosts only: a configured URL can carry a credential.
    char host[NivaloUrlOriginCapacity], expected[NivaloUrlOriginCapacity];
    nivaloUrlHost(_config.claimUrl, host, sizeof(host));
    nivaloUrlHost(NIVALO_BUILD_API_ORIGIN, expected, sizeof(expected));
    _log.line(NIVALO_LOG_ERROR, "claim: refused: this %s build claims only through %s, not %s", NIVALO_BUILD_ENVIRONMENT,
              expected, host[0] != '\0' ? host : "(no claim URL)");
    return false;
}

// The claim's key, nonce and MQTT credential come from esp_fill_random(), which ESP-IDF makes a true random source
// only while the radio runs. A USB claim can come before any radio started (no setup Wi-Fi on a fresh board): the
// station starts first, joining a network comes later, and without a running radio nothing is made. A station that
// isn't connected turns its radio off while idle (CONFIG_ESP_WIFI_STA_DISCONNECTED_PM_ENABLE), so the attempt also
// keeps it awake until the last secret is made.
bool NivaloProvisioning::radioRunsForSecrets()
{
    if (WiFi.getMode() == WIFI_MODE_NULL) (void)WiFi.mode(WIFI_STA);
    // getMode() answers WIFI_MODE_NULL until esp_wifi_start() has succeeded.
    if (WiFi.getMode() != WIFI_MODE_NULL) return true;
    _log.line(NIVALO_LOG_ERROR, "claim: the radio couldn't start, and without it the board has no true random source "
                                "for the claim's keys; nothing was made or stored");
    return false;
}

bool NivaloProvisioning::createPendingAttempt(const String &claimCode, const String &ssidValue, const String &wifiPasswordValue)
{
    // The attempt belongs to this image's claim service for good (NivaloProvisioningBoot::admitPendingClaim()).
    String claimOrigin;
    if (!NivaloBuild::claimUrlAllowed(_config.claimUrl) ||
        !NivaloCredentialRecords::claimOrigin(_config.claimUrl, claimOrigin)) return false;
    if (!radioRunsForSecrets()) return false;
    if (esp_wifi_force_wakeup_acquire() != ESP_OK)
    {
        _log.line(NIVALO_LOG_ERROR, "claim: the radio couldn't be kept awake, and without it the board has no true "
                                    "random source for the claim's keys; nothing was made or stored");
        return false;
    }
    // Held until this function returns, on every way out, after the signature.
    struct RadioAwake
    {
        ~RadioAwake() { (void)esp_wifi_force_wakeup_release(); }
    } radioAwake;
    (void)radioAwake;
    // The key and the texts (about 1.3 KB) live in one heap block: this runs on the sketch's task. The texts
    // are zero from the start (value-initialized) and wiped before the block goes; the key goes with it.
    struct Texts
    {
        unsigned char publicPem[512], privatePem[512], credentialBase64[64], base64[128];
        uint8_t nonceBytes[16], credentialBytes[32], credentialHash[32];
    };
    struct Scratch
    {
        NivaloClaimKey key;
        Texts texts;
    };
    Scratch *scratch = new (std::nothrow) Scratch();
    if (scratch == NULL)
    {
        _log.line(NIVALO_LOG_ERROR, "claim: no memory for the claim's keys; nothing was made or stored");
        return false;
    }
    NivaloClaimKey &key = scratch->key;
    Texts &texts = scratch->texts;
    unsigned char *publicPem = texts.publicPem, *privatePem = texts.privatePem;
    int result = key.generate() && key.publicPem(publicPem, sizeof(texts.publicPem)) &&
                 key.privatePem(privatePem, sizeof(texts.privatePem)) ? 0 : -1;
    uint8_t *nonceBytes = texts.nonceBytes, *credentialBytes = texts.credentialBytes;
    if (result == 0) result = psa_generate_random(nonceBytes, sizeof(texts.nonceBytes)) == PSA_SUCCESS ? 0 : -1;
    if (result == 0) result = psa_generate_random(credentialBytes, sizeof(texts.credentialBytes)) == PSA_SUCCESS ? 0 : -1;
    char nonceText[33]; for (size_t i=0;i<16;i++) snprintf(nonceText+i*2,3,"%02x",nonceBytes[i]);
    unsigned char *credentialBase64 = texts.credentialBase64; size_t credentialLength=0;
    if(result==0) result=mbedtls_base64_encode(credentialBase64,sizeof(texts.credentialBase64),&credentialLength,credentialBytes,sizeof(texts.credentialBytes));
    if(result==0) credentialBase64[credentialLength]='\0';
    String credential=(char*)credentialBase64; credential.replace("+","-"); credential.replace("/","_"); credential.replace("=","");
    uint8_t *credentialHash = texts.credentialHash; char credentialHashText[65] = {0};
    if(result==0) result = nivaloSha256((const unsigned char*)credential.c_str(),credential.length(),credentialHash) ? 0 : -1;
    for(size_t i=0;i<32;i++) snprintf(credentialHashText+i*2,3,"%02x",credentialHash[i]);
    uint32_t a=esp_random(),b=esp_random(),c=esp_random(),d=esp_random(); char attempt[37];
    snprintf(attempt,sizeof(attempt),"%08lx-%04lx-%04lx-%04lx-%04lx%08lx",(unsigned long)a,(unsigned long)(b>>16),
        (unsigned long)((b&0x0fff)|0x4000),(unsigned long)(((c>>16)&0x3fff)|0x8000),(unsigned long)(c&0xffff),(unsigned long)d);
    String manifest = String("NIVALO-DEVICE-CLAIM-V1\n") + attempt + "\n" + claimCode + "\n" + hardwareId() + "\n" + nonceText + "\n" + credentialHashText + "\n";
    unsigned char *base64 = texts.base64;
    if (result == 0) result = key.signBase64(manifest.c_str(), manifest.length(), base64, sizeof(texts.base64)) ? 0 : -1;
    if (result == 0) {
        _claimAttempt.wifiSsid=ssidValue; _claimAttempt.wifiPassword=wifiPasswordValue;
        _claimAttempt.claimCode=claimCode; _claimAttempt.attemptId=attempt; _claimAttempt.nonce=nonceText;
        _claimAttempt.publicKeyPem=(char*)publicPem; _claimAttempt.privateKeyPem=(char*)privatePem;
        _claimAttempt.mqttCredential=credential; _claimAttempt.credentialSha256=credentialHashText; _claimAttempt.signatureBase64=(char*)base64;
        _claimAttempt.claimOrigin=claimOrigin;
    }
    nivaloWipe(&texts, sizeof(texts));
    delete scratch;
    return result == 0 && _claimAttempt.valid();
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

// The claim exchange, from the start of connecting to the last byte of the answer. Connecting and
// the TLS handshake have their own timeouts as well. DNS has none of its own; a Nivalo service's
// task watchdog (120 s) covers a lookup that never ends.
const unsigned long ClaimExchangeLimitMs = 40000UL;

// A TLS client whose connection counts as closed once its time limit has passed. Between all its
// reads (status line, headers, body, chunks) HTTPClient asks whether the connection is open or
// how much has arrived, and it waits for more without a limit of its own. So the limit ends the
// whole exchange however slowly a server answers, and each read keeps its own timeout.
class LimitedTlsClient : public WiFiClientSecure
{
public:
    explicit LimitedTlsClient(unsigned long limitMs) : _startedAt(millis()), _limitMs(limitMs) {}
    uint8_t connected() override { return overrun() ? 0U : WiFiClientSecure::connected(); }
    int available() override { return overrun() ? 0 : WiFiClientSecure::available(); }
    bool expired() const { return _expired; }

private:
    bool overrun()
    {
        if (!_expired && millis() - _startedAt >= _limitMs)
        {
            _expired = true;
            stop();
        }
        return _expired;
    }

    unsigned long _startedAt;
    unsigned long _limitMs;
    bool _expired = false;
};

} // namespace

bool NivaloProvisioning::exchangeClaim()
{
    _attemptFailure = NivaloClaimFailureTime;
    if (!clockPermitsTls()) { _lastError="Clock is not synchronized; claim HTTPS was not attempted"; return false; }
    _attemptFailure = NivaloClaimFailureInvalid;
    if (_config.claimUrl == NULL || strncmp(_config.claimUrl, "https://", 8) != 0 || !_claimAttempt.valid()) { _lastError="Pending claim is invalid"; return false; }
    // The claim code and proposed credential go only to the service the attempt was made for.
    if (!NivaloBuild::claimUrlAllowed(_config.claimUrl) || !NivaloCredentialRecords::pendingMadeFor(_claimAttempt, _config.claimUrl)) { _lastError="Pending claim belongs to another environment"; return false; }
    DynamicJsonDocument request(3072); request["attemptId"]=_claimAttempt.attemptId; request["claimCode"]=_claimAttempt.claimCode;
    request["mqttCredential"]=_claimAttempt.mqttCredential; request["hardware"]["hardwareId"]=hardwareId();
    request["hardware"]["hardwareType"]=_config.hardwareType; request["proof"]["algorithm"]="ecdsa-p256-sha256";
    request["proof"]["nonce"]=_claimAttempt.nonce; request["proof"]["credentialSha256"]=_claimAttempt.credentialSha256;
    request["proof"]["publicKeyPem"]=_claimAttempt.publicKeyPem; request["proof"]["value"]=_claimAttempt.signatureBase64;
    String body; serializeJson(request, body);
    // Too slow is a network failure like any other: the claim is retried with the same attempt.
    static const char TooSlow[] = "Claim service too slow: no complete answer within 40 s";
    LimitedTlsClient tls(ClaimExchangeLimitMs);
    tls.setCACert(_config.claimCaCertificate == NULL ? NivaloConnection::defaultCaCertificate() : _config.claimCaCertificate);
    tls.setConnectionTimeout(NivaloTcpConnectTimeoutMs);
    tls.setHandshakeTimeout(NivaloTlsHandshakeTimeoutS);
    HTTPClient http; http.setConnectTimeout(5000); http.setTimeout(5000); http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    _attemptFailure = NivaloClaimFailureFailed;
    if (!http.begin(tls, _config.claimUrl)) { _lastError="Claim HTTPS setup failed"; return false; }
    // What is free before the connection, and whether memory runs out while it is made.
    NivaloMemoryWatch memoryWatch;
    memoryWatch.start();
    http.addHeader("Content-Type", "application/json"); int status=http.POST((uint8_t*)body.c_str(), body.length()); body="";
    const size_t capacity = NivaloClaimResponse::MaxBytes;
    if (status != 200 && status != 201)
    {
        http.end();
        // A connection that failed in TLS (an mbedTLS error; DNS, TCP and a handshake timeout give -1),
        // a 4xx refusal (but 408 and 429, which say "later"), or the service or the way to it.
        char tlsText[2];
        const int tlsError = status < 0 ? tls.lastError(tlsText, sizeof(tlsText)) : 0;
        _attemptFailure = tls.expired()                               ? NivaloClaimFailureTooSlow
                          : status < 0 && WiFi.status() != WL_CONNECTED ? NivaloClaimFailureWifiLost
                          : status < 0 && tlsError < -1                 ? NivaloClaimFailureTls
                          : status >= 400 && status < 500 && status != 408 && status != 429
                              ? NivaloClaimFailureRefused
                              : NivaloClaimFailureUnreachable;
        // No answer at all (DNS, TCP or the handshake, or one cut short by the time limit), not an HTTP status.
        _attemptNoAnswer = status < 0 && (tls.expired() || _attemptFailure == NivaloClaimFailureUnreachable);
        // The service gives one generic refusal for every claim it does not accept; the body is
        // never read or shown.
        _lastError = tls.expired() ? String(TooSlow)
                     : status < 0  ? String("Claim service unreachable: ") + HTTPClient::errorToString(status)
                                   : String("Claim refused (HTTP ") + status +
                                        "); check that the code is current and from this environment's console";
        // No answer for want of memory (TLS said so, or a handshake waited for it until its time-out): the text
        // says so, the failure stays what it was.
        if (status < 0 && !tls.expired() && _attemptFailure != NivaloClaimFailureWifiLost &&
            nivaloTlsShortOfMemory(tlsError, memoryWatch.ranOut()))
        {
            char shortage[160];
            nivaloDescribeMemoryShortage(shortage, sizeof(shortage), "claim", memoryWatch.freeBytes());
            _lastError = shortage;
        }
        return false;
    }
    if (http.getSize() > (int)capacity) { http.end(); _lastError="Claim response too large"; return false; }
    char *response = new (std::nothrow) char[capacity + 1U];
    if (response == NULL) { http.end(); _lastError="Claim response buffer unavailable"; return false; }
    BoundedSink sink(response, capacity);
    const int read = http.writeToStream(&sink);
    // The body's length once read: the declared one, or a chunked body's decoded one (known only at its last chunk);
    // -1 for a body the close ended, which no byte count proves complete. Read before end() clears it.
    const int declared = http.getSize();
    http.end();
    const size_t length = sink.length();
    response[length] = '\0';
    // parse() copies every string out of the buffer, which is wiped and freed straight after.
    NivaloClaimResponse claim;
    // An answer cut short by the time limit is never taken, even when what arrived parses.
    const bool parsed = read >= 0 && !tls.expired() && !sink.overflow() && claim.parse(response, length);
    nivaloWipe(response, capacity + 1U);
    delete[] response;
    if (!parsed)
    {
        _lastError = tls.expired() ? TooSlow : "Claim response invalid";
        // An answer cut short with the station down is the network's; one whose declared length arrived whole
        // and doesn't parse is not. Without a declared length (chunked, or ended by the close) it can't be told.
        const bool incomplete = read < 0 || tls.expired() || sink.overflow() || declared < 0 || read != declared;
        _attemptFailure = incomplete && WiFi.status() != WL_CONNECTED ? NivaloClaimFailureWifiLost
                          : tls.expired()                             ? NivaloClaimFailureTooSlow
                                                                      : NivaloClaimFailureFailed;
        // A status arrived: the service answered, however the body ended.
        _attemptNoAnswer = false;
        return false;
    }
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
    // The new session records this build's environment; one whose broker is the other
    // environment's is never probed or stored.
    _pending.environment = "";
    if (!stampEnvironment(_pending, "claim")) { _lastError="Claim response names another environment's broker"; return false; }
    return true;
}

bool NivaloProvisioning::verifyExistingIdentity()
{
    // Used only for a newly claimed identity, which has no runtime session that the probe could
    // displace (a Wi-Fi change is checked by the device's own counted session instead).
    if (!clockPermitsTls())
    {
        _lastError = "Clock is not synchronized; MQTT TLS was not attempted";
        _attemptFailure = NivaloClaimFailureTime;
        return false;
    }
    // The exchange may have outlasted the station's address: the probe would only wait for its name lookup.
    if (!nivaloStationUp())
    {
        _lastError = "Wi-Fi was lost before the MQTT broker could be asked";
        _attemptFailure = NivaloClaimFailureWifiLost;
        return false;
    }
    WiFiClientSecure tls;
    tls.setCACert(_pending.mqttCaCertificate.length() > 0U ? _pending.mqttCaCertificate.c_str() : NivaloConnection::defaultCaCertificate());
    tls.setConnectionTimeout(NivaloTcpConnectTimeoutMs);
    tls.setHandshakeTimeout(NivaloTlsHandshakeTimeoutS);
    PubSubClient mqtt(tls);
    mqtt.setServer(_pending.mqttHost.c_str(), _pending.mqttPort);
    mqtt.setSocketTimeout(3);
    NivaloMemoryWatch memoryWatch;
    memoryWatch.start();
    bool connected = mqtt.connect(_pending.mqttClientId.c_str(), _pending.mqttUsername.c_str(), _pending.mqttPassword.c_str());
    if (connected) mqtt.disconnect();
    else
    {
        _lastError = String("The MQTT broker did not accept the new identity: ") + NivaloConnection::describeState(mqtt.state());
        // A CONNACK refusal is the broker's answer; anything else is the way to it.
        char tlsText[2];
        const int tlsError = tls.lastError(tlsText, sizeof(tlsText));
        _attemptFailure = mqtt.state() > 0             ? NivaloClaimFailureBroker
                          : WiFi.status() != WL_CONNECTED ? NivaloClaimFailureWifiLost
                          : tlsError < -1                 ? NivaloClaimFailureTls
                                                          : NivaloClaimFailureUnreachable;
        if (mqtt.state() <= 0 && _attemptFailure != NivaloClaimFailureWifiLost &&
            nivaloTlsShortOfMemory(tlsError, memoryWatch.ranOut()))
        {
            char shortage[160];
            nivaloDescribeMemoryShortage(shortage, sizeof(shortage), "claim", memoryWatch.freeBytes());
            _lastError = shortage;
        }
        // No CONNACK and no TLS error: nothing answered.
        _attemptNoAnswer = _attemptFailure == NivaloClaimFailureUnreachable;
    }
    return connected;
}
void NivaloProvisioning::setError(const char *message)
{
    _lastError=message; _state=NIVALO_PROVISIONING_ERROR;
    _log.state(NIVALO_LOG_ERROR, "setup stopped: %s", message);
}

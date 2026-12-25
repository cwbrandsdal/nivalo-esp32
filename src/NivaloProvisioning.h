#ifndef NIVALO_PROVISIONING_H
#define NIVALO_PROVISIONING_H

#include <Arduino.h>
#include <ArduinoJson.h>
#if defined(NIVALO_VIRTUAL_BOARD)
// The virtual board refuses a sketch that includes these; the setup access point (never opened on a virtual
// device) still needs their declarations (README, "Virtual board").
#define NIVALO_VIRTUAL_SDK_INTERNAL_SERVERS 1
#include <DNSServer.h>
#include <WebServer.h>
#undef NIVALO_VIRTUAL_SDK_INTERNAL_SERVERS
#else
#include <DNSServer.h>
#endif
#include <Preferences.h>

#include "NivaloQuietPreferences.h"
#if !defined(NIVALO_VIRTUAL_BOARD)
#include <WebServer.h>
#endif

#include "NivaloCliProvisioningPolicy.h"
#include "NivaloCliReply.h"
#include "NivaloCliSession.h"
#include "NivaloClaimGuard.h"
#include "NivaloClaimState.h"
#include "NivaloCliTransaction.h"
#include "NivaloClaimWifi.h"
#include "NivaloConsole.h"
#include "NivaloCredentials.h"
#include "NivaloDeviceStore.h"
#include "NivaloOutageRetry.h"
#include "NivaloProvisioningBoot.h"
#include "NivaloProvisioningStoreCore.h"
#include "NivaloSessionEnvironment.h"
#include "NivaloSetupButton.h"
#include "NivaloWifiScan.h"

enum NivaloProvisioningState
{
    NIVALO_PROVISIONING_STARTING,
    NIVALO_PROVISIONING_CONNECTING_WIFI,
    NIVALO_PROVISIONING_SYNCING_TIME,
    NIVALO_PROVISIONING_SETUP_PORTAL,
    NIVALO_PROVISIONING_CLAIMING,
    NIVALO_PROVISIONING_READY,
    NIVALO_PROVISIONING_ERROR
};

struct NivaloProvisioningConfig
{
    const char *claimUrl = "https://iot-api.nivalo.io/v1/device-claims/exchange";
    const char *hardwareType = "esp32";
    const char *claimCaCertificate = NULL;
    const char *softApPrefix = "Nivalo-Setup";
    // The setup button (NivaloSetupButton.h): -1, the default, uses no pin at all.
    int setupButtonPin = -1;
    bool setupButtonActiveLow = true;
    unsigned long setupButtonHoldMs = 3000UL;
    unsigned long wifiConnectTimeoutMs = 20000UL;
    const char *primaryNtpServer = "pool.ntp.org";
    const char *secondaryNtpServer = "time.cloudflare.com";
    unsigned long timeSyncTimeoutMs = 15000UL;
    unsigned long timeSyncRetryBaseMs = 2000UL;
    unsigned long timeSyncRetryMaximumMs = 30000UL;
    uint8_t timeSyncMaximumAttempts = 3U;
    // A commissioned unit that lost its saved WLAN opens the setup access point and keeps retrying
    // the WLAN in the background, every wifiRetryBaseMs; while somebody is on the setup access point,
    // after a wait that starts at wifiRetryBaseMs and doubles up to the maximum (NivaloOutageRetry.h).
    unsigned long wifiRetryBaseMs = 30000UL;
    unsigned long wifiRetryMaximumMs = 300000UL;
    // Accept plain (unencrypted) NVS for the Wi-Fi password, MQTT credentials and claim proof key.
    // Anyone with physical access can then read them; see the README. Without it, provisioning
    // runs only where NVS encryption is actually active.
    bool allowPlaintextNvs = false;
    const NivaloRuntimeCredentials *localDeveloperFixture = NULL;
    // The setup protocol (README, "Setup over USB"). By default on Serial and, in a build with USB
    // CDC on boot, on Serial0 (UART0) too; on an S2 with NIVALO_SDK_USB_CDC on its USB and Serial
    // (UART0) (NivaloSerialPorts.h); the sketch starts them. cliSerial
    // replaces them with that one stream; enableCliSerial = false turns the protocol off. The
    // starter API starts the stock streams; a sketch that uses this class directly starts them itself.
    bool enableCliSerial = true;
    Stream *cliSerial = NULL;
    // nivalo.cli.wifi-scan.v1 scans with Arduino's scanner as if it were the SDK's own. A sketch that runs Wi-Fi scans
    // itself (WiFi.scanNetworks(), also from a Wi-Fi event callback) sets this to false: the board then answers every
    // scan request "busy" before touching the radio, and Add device takes a typed network name.
    bool offerWifiScan = true;
    // Shown in the boot banner only (the device reports its own in every birth).
    const char *firmwareVersion = NULL;
    // The serial console: banner, setup phases and what to do next (README, "What the serial
    // console shows"). On by default, on Serial.
    NivaloLogConfig log;
};

class NivaloProvisioningStore
{
public:
    // Pending claims live under the versioned key; one older firmware left is read, then discarded
    // or finished at boot (NivaloProvisioningBoot::admitPendingClaim()).
    bool begin(bool allowPlaintextNvs)
    {
        _core.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
        return _core.begin(allowPlaintextNvs);
    }
    // Where damaged records are reported; NULL reports nothing. Reporting changes no result.
    void setConsole(NivaloConsole *console) { _console = console; }
    // The NVS reads and writes are NivaloProvisioningStoreCore (main's code, unchanged).
    bool load(NivaloRuntimeCredentials &credentials);
    // report: the console gets one line when the commit fails where the board may hold committed
    // credentials; a caller that reports it itself passes false.
    bool commit(const NivaloRuntimeCredentials &credentials, bool report = true);
    // Why the last commit() failed where the board may hold committed credentials after all (the
    // selector is there but unreadable, or it was written but couldn't be read back, #82), or NULL.
    const char *commitFault() const { return _core._commitFault; }
    // The last unreadable record (the gate's or the pending claim's) failed for want of memory (#82).
    bool readOutOfMemory() const { return _core.readOutOfMemory(); }
    // The last load() couldn't read the selector or the slot it names, though it is there (#82).
    bool loadReadFailed() const { return _core.loadReadFailed(); }
    // After clear(): every record reads as absent (#82).
    bool erased() const { return _core.erased(); }
    // The readability gate (#82): the first claim record there but unreadable, or NULL.
    const char *unreadableClaimRecord() const { return _core.unreadableClaimRecord(); }
    // The pending claim attempt, which is also the recovery marker of a claim commit: OK, MISSING
    // (never written, or superseded), CORRUPT or UNREADABLE (a failed read is never absence).
    NivaloStoreRead loadPending(NivaloPendingClaimAttempt &attempt) { return _core.loadPending(attempt); }
    bool savePending(const NivaloPendingClaimAttempt &attempt) { return _core.savePending(attempt); }
    bool clearPending() { return _core.clearPending(); }
    // A staged CLI transaction (manual credentials for an identity whose protocol state exists).
    NivaloStoreRead loadCliStaged(NivaloRuntimeCredentials &credentials);
    bool stageCli(const NivaloRuntimeCredentials &credentials) { return _core.stageCli(credentials); }
    bool clearCliStaged() { return _core.clearCliStaged(); }
    bool clear() { return _core.clear(); }
    // True only when the credential namespace is actually encrypted (NVS encryption with its key
    // partition, under flash encryption), never because of the flash-encryption eFuse alone.
    bool storageProtected() const { return _core.storageProtected(); }
private:
    NivaloProvisioningStoreCore<NivaloPreferences> _core;
    NivaloConsole *_console = NULL;
};

// The CLI session's clock: the service task's, which wait() lets other tasks run on for a tick.
struct NivaloCliDeviceClock
{
    uint32_t nowMs() const { return millis(); }
    void wait() const { delay(1); }
};

// The setup button's pin, through Arduino.
struct NivaloSetupButtonPin
{
    void configure(int pin, bool activeLow) { pinMode(pin, activeLow ? INPUT_PULLUP : INPUT_PULLDOWN); }
    bool pressed(int pin, bool activeLow) { return digitalRead(pin) == (activeLow ? LOW : HIGH); }
};

class NivaloProvisioning
{
public:
    NivaloProvisioning();
    ~NivaloProvisioning();
    NivaloProvisioning(const NivaloProvisioning &) = delete;
    NivaloProvisioning &operator=(const NivaloProvisioning &) = delete;
    bool begin(const NivaloProvisioningConfig &config);
    void loop();
    void enterSetupMode();
    bool factoryReset();
    bool ready() const { return _state == NIVALO_PROVISIONING_READY; }
    NivaloProvisioningState state() const { return _state; }
    const NivaloRuntimeCredentials &credentials() const { return _credentials; }
    const char *lastError() const { return _lastError.c_str(); }
    // Whether credentials are stored in encrypted NVS (false on plain NVS).
    bool storageProtected() const { return _store.storageProtected(); }
    // Whether begin() found a stored session this release build does not use, because it belongs to
    // the other environment or to none it can tell (NivaloSessionEnvironment.h). The session is
    // kept, unused, until a claim replaces it or the board is erased.
    NivaloSessionEnvironment::Decision storedSession() const { return _storedSession; }
    // Whose board this is, by its stored credentials: their device ID only when they are valid, the ID is canonical
    // and the session is this build's (storedSession()); NULL otherwise, as on an unclaimed board, or one whose
    // record was refused after its ID was read. What the board kept for an identity (readings, settings) is read
    // for this one only.
    const char *storedIdentity() const
    {
        return _credentials.valid() && NivaloCredentialRecords::isCanonicalUuid(_credentials.deviceId) &&
                       _storedSession == NivaloSessionEnvironment::USE
                   ? _credentials.deviceId.c_str()
                   : NULL;
    }
    // USB provisioning wrote, or tried to write, the stored credentials since begin(), finished or
    // not. The stored ones may then differ from credentials() until a restart, which finishes or
    // retries an unfinished one (its stage is the recovery marker).
    bool storedCredentialsChanged() const { return _storedCredentialsChanged; }
    // Sleep (NivaloSleepContext): a claimed board, one whose stored identity this build uses (storedIdentity());
    // setup a person opened (the setup portal, a claim, a USB session, the setup button held); a station joined to the access point a
    // claimed board opens by itself while its saved network stays away.
    bool claimed() const { return storedIdentity() != NULL; }
    bool personSetupOpen() const;
    bool outageAccessPointJoined() const;
    // When this start first joined Wi-Fi and first got network time (millis()), 0 before.
    unsigned long wifiJoinedAtMs() const { return _wifiJoinedAtMs; }
    unsigned long timeValidAtMs() const { return _timeValidAtMs; }
    // This start has been without its saved Wi-Fi long enough to open the outage's setup Wi-Fi (or try without it).
    bool outageSeen() const { return _outageSeen; }
    // Before the caller restarts the board: replies queued for the CLI leave within their deadline,
    // and the stock streams get a moment when this provisioning serves them. Never waits longer.
    void settleBeforeRestart() { settleCliStreams(); }
    // Before USB provisioning replaces the device's identity (a manual provision, or a claim's
    // exchange), gate(context) must return true; until it does, the change waits and is tried again
    // each loop(). A provision request is kept, validated and with its ID, and answered once it has
    // gone through (or at once if it cannot be kept), and nothing more is read from its port
    // meanwhile. The starter API's service gates on its handoff, so a running
    // device's invocation is withdrawn or finishes first. NULL (the default): no gate.
    void setIdentityGate(bool (*gate)(void *context), void *context)
    {
        _identityGate = gate;
        _identityGateContext = context;
    }

private:
    friend struct NivaloProvisioningCli;
    // What a held CLI mutation is (NivaloCliSession::hold()).
    enum CliHeld
    {
        // A claim: over USB (answered there), from the setup page, or resumed from storage at boot.
        CLI_HELD_CLAIM = 1,
        // A USB provision waiting for the identity gate.
        CLI_HELD_PROVISION = 2,
        // A Wi-Fi change from the setup page.
        CLI_HELD_WIFI = 3
    };
    typedef NivaloCliSession<Stream, NivaloCliDeviceClock> CliSession;
    bool identityChangeAllowed() { return _identityGate == NULL || _identityGate(_identityGateContext); }
    void handleCliSerial();
    // The session's requests (NivaloCliSession::poll()), each with the stream it came on.
    void handleCliRead(size_t stream, const char *schema, const char *requestId, JsonObject root);
    void handleCliMutation(size_t stream, const char *schema, const char *requestId, JsonObject root);
    bool cliClaimPending() const { return _cli.held() && _cli.heldKind() == CLI_HELD_CLAIM; }
    bool cliProvisionHeld() const { return _cli.held() && _cli.heldKind() == CLI_HELD_PROVISION; }
    // A manual provision: validated into replacement (and admitted) once; committed, or held while
    // the identity gate is closed (holdCliProvision(), a verified copy with its request ID), and
    // answered exactly once. Every copy of the credentials is wiped after use.
    bool parseCliProvision(JsonObject root, NivaloRuntimeCredentials &replacement);
    bool admitCliProvision(const NivaloRuntimeCredentials &replacement);
    bool commitCliProvision(const NivaloRuntimeCredentials &replacement);
    bool holdCliProvision(size_t stream, const NivaloRuntimeCredentials &replacement, const char *requestId);
    void releaseHeldCliProvision();
    void answerCliProvision(size_t stream, const char *requestId, bool ok);
    void serviceHeldCliProvision();
    // A USB claim: true once it is held (answered when it is done); false, with refusal set to why
    // (a NivaloClaimFailure reason), when it is refused now.
    bool handleCliClaim(size_t stream, JsonObject root, const char *requestId, const char *&refusal);
    bool handleCliSetupCode(JsonObject root);
    void sendCliInfo(size_t stream, const char *requestId, JsonObject root);
    // nivalo.cli.wifi-scan.v1: a scan (refused while a change holds the board or Wi-Fi is joining), or
    // one network of the last scan.
    void sendCliWifiScan(size_t stream, const char *requestId, JsonObject root);
    bool wifiScanAllowed() const;
    // The per-unit setup code from the factory namespace, which no reset clears. When there is
    // none, *problem says why (for the serial console only).
    bool loadSetupCode(char code[17], const char **problem);
    // Protocol state (command journal, boot counter) after a claim of deviceId: initialized when
    // it belongs to another identity, kept when it is deviceId's (an interrupted commit).
    bool prepareClaimedState(const String &deviceId);
    bool finishCliProvisioning(const NivaloRuntimeCredentials &replacement, bool stageFirst);
    // The protocol state of deviceId (journal and boot counter) reads back: the condition for any
    // claim recovery ACK or pending-marker cleanup.
    bool protocolStateReady(const String &deviceId);
    void sendCliResponse(size_t stream, const char *schema, const char *requestId, bool ok,
                         bool includeIdentity = false);
    // The claim reply for requestId on stream; a refusal carries reason when there is one.
    void sendCliClaimResponse(size_t stream, const char *requestId, bool ok, const char *reason = NULL);
    // The held claim or Wi-Fi change is over (a USB claim is answered on its stream); failCliClaim()
    // is finishCliMutation(false).
    void finishCliMutation(bool ok);
    void failCliClaim();
    // The claim in progress failed for reason (a NivaloClaimFailure reason): kept for info's state part
    // until the next claim starts, and a USB claim is answered with it.
    void failClaim(const char *reason);
    // A claim is joining Wi-Fi (not a Wi-Fi change of a claimed unit): its attempts follow
    // NivaloClaimWifi.h.
    bool joiningForClaim() const { return _pendingClaimCode.length() > 0U && !_changingWifiOnly; }
    // A claim a USB request holds (answered on its stream), not the setup page's or one resumed at boot.
    bool usbClaimHeld() const { return cliClaimPending() && _cli.holder() != CliSession::NoStream; }
    void beginWifiAttempt();
    bool joinedRequestedWifi() const;
    void serviceClaimWifi();
    // A USB claim past its deadline ends, in any phase before its answer (expireUsbClaim()).
    void expireUsbClaim();
    // Arduino's auto-reconnect, turned off by provisioning (a claim's join, the outage portal) and only then
    // turned back on: a sketch's own setting stays as it is.
    void overrideAutoReconnect();
    void restoreAutoReconnect();
    bool _autoReconnectOverridden = false;
    // A Wi-Fi scan's answer once it is done (nivalo.cli.wifi-scan.v1), or "busy" when the radio changes first.
    void serviceWifiScan();
    void abandonWifiScan();
    void forgetUnsavedClaim(bool storeMayDiffer);
    // One reply on a stream, on a line of its own whatever the stream lost before (NivaloCliReply.h).
    // It leaves before the caller goes on (settleCliReplies()).
    void writeCliReply(size_t stream, JsonVariantConst response);
    // Pumps what the CLI queued until it has left, or its 250 ms deadline passes (#115): this task
    // alone moves the S2's TinyUSB queue into the FIFO, so a reply still queued when the task blocks
    // (a broker connect, a claim exchange) would expire there.
    void settleCliReplies();
    // Before a restart: queued replies, then the stock streams when they are this provisioning's,
    // each with a deadline.
    void settleCliStreams();
    void startWifi(const String &ssid, const String &password);
    void startTimeSync(bool resetAttempts);
    void continueAfterTimeSync();
    bool clockPermitsTls() const;
    // keepStation: a commissioned unit that lost its saved WLAN keeps retrying it (AP+STA).
    void startPortal(bool keepStation = false);
    void stopPortal();
    // Portal for a commissioned unit whose saved WLAN (or clock) is unavailable: Wi-Fi changes
    // only, with bounded background retries of the saved WLAN.
    void startOutagePortal();
    void serviceOutagePortal();
    void handlePortalRoot();
    void handlePortalSubmit();
    void handleNotFound();
    // The current HTTP client is a station of the setup access point (not the station-side LAN).
    bool fromSetupNetwork();
    void refuseOffSetupNetwork();
    bool exchangeClaim();
    bool verifyExistingIdentity();
    bool radioRunsForSecrets();
    bool createPendingAttempt(const String &claimCode, const String &ssid, const String &wifiPassword);
    // claimUrl is a claim service this build may use (NivaloBuild::claimUrlAllowed()); says why not.
    bool claimServiceAllowed();
    // At begin(): a stored session of another environment (or of none) is set aside, unused and
    // not deleted, and said once; the start then continues as for an unclaimed board.
    NivaloProvisioningBoot::Start admitStoredSession(NivaloProvisioningBoot::Start start);
    // Credentials about to be stored: stamped with this build's environment, and refused when
    // their broker is another environment's (a release build only).
    bool stampEnvironment(NivaloRuntimeCredentials &credentials, const char *source);
    String hardwareId() const;
    String accessPointName() const;
    void setError(const char *message);
    // Serial console lines for the phase just entered.
    void reportReady();
    // someoneOnSetup: outageAccessPointJoined().
    void reportOutage(bool someoneOnSetup);
    void reportWifiFailure();
    void reportClaimWifiFailure(const char *failure);
    // The station's transmit power (NivaloWifiPower.h): a step lower after a failure that points at it, the
    // board's own step after a join the access point never heard, and a claim's step kept once it succeeded.
    void lowerWifiPower(const char *why);
    void raiseWifiPower(const char *why);
    void powerAfterJoin(bool associated, uint8_t reason);
    void wifiJoinFailed();
    void keepWifiPower();
    void noteWifiAttemptEnd();

    NivaloProvisioningConfig _config;
    // _config.claimUrl's storage: the configured URL, scheme and host lower-cased.
    String _claimUrl;
    NivaloConsole _log;
    // The network of the current join attempt, and why the setup access point is not running.
    String _joiningSsid;
    const char *_portalProblem = "";
    // What the last outage line said: the wait while somebody was on the setup Wi-Fi, or nobody (0).
    unsigned long _reportedWifiRetryMs = 0U;
    bool _reportedSomeoneOnSetup = false;
    bool _outageSeen = false;
    // The radio refused a Wi-Fi change's details in its begin() (startWifi()).
    bool _wifiChangeRefused = false;
    unsigned long _wifiJoinedAtMs = 0U;
    unsigned long _timeValidAtMs = 0U;
    NivaloProvisioningStore _store;
    NivaloDeviceStore _deviceState;
    NivaloRuntimeCredentials _credentials, _pending;
    NivaloPendingClaimAttempt _claimAttempt;
    NivaloProvisioningState _state = NIVALO_PROVISIONING_STARTING;
    DNSServer _dns;
    WebServer _web;
    bool _portalRunning = false;
    bool _dnsRunning = false;
    bool _changingWifiOnly = false;
    // The board may hold committed credentials it can't confirm (#82): no claim, no setup, no USB claim
    // or provision until the store reads cleanly (then it restarts) or a verified erase.
    NivaloClaimGuard _claimGuard;
    unsigned long _claimGuardCheckAt = 0U;
    bool _claimGuardRestartSpent = false;
    // Every guarded entry first (#82): the guard admits by the readability gate.
    bool admit(NivaloClaimGuard::Request request);
    void engageClaimGuard(NivaloClaimGuard::Cause cause, const char *why, const char *record = NULL);
    void holdForUnreadableRecord(const char *record, bool outOfMemory);
    static void describeUnreadableRecord(const char *record, bool outOfMemory, char *why, size_t capacity);
    void holdBoard(const char *why);
    void checkClaimGuard();
    bool _outagePortal = false;
    bool _webRoutes = false;
    // The saved network's tries while the outage portal is open.
    NivaloOutageRetry _outageRetry;
    unsigned long _stateStartedAt = 0U;
    NivaloSetupButton<NivaloSetupButtonPin> _setupButton;
    NivaloSetupButtonPin _setupButtonPin;
    unsigned long _wifiLostAt = 0U;
    uint8_t _timeSyncFailures = 0U;
    unsigned long _timeSyncRetryAt = 0U;
    bool _timeSyncWaitingToRetry = false;
    String _pendingClaimCode;
    uint8_t _claimFailures = 0U;
    unsigned long _claimRetryAt = 0U;
    String _lastError;
    // Why the last claim since boot failed (a NivaloClaimFailure reason), until the next one starts.
    const char *_claimFailure = NULL;
    // Why the last claim exchange or broker probe failed (exchangeClaim(), verifyExistingIdentity()).
    const char *_attemptFailure = NULL;
    // That failure had no answer at all (no HTTP status, no CONNACK, no TLS error): NivaloWifiPower.h.
    bool _attemptNoAnswer = false;
    // The claim's Wi-Fi attempts (NivaloClaimWifi.h): the current one, and the station's disconnects and
    // associations already seen.
    NivaloClaimWifi::Attempts _wifiAttempts;
    NivaloClaimWifi::Attempt _wifiAttempt;
    uint32_t _wifiSeenDisconnects = 0U;
    uint32_t _wifiSeenAssociations = 0U;
    // The station associated since this join began (startWifi()): a connection without that is an earlier one.
    bool _wifiAssociatedSinceJoin = false;
    // How the claim's attempts ended, for the line that gives up: "15, no address, 39".
    char _wifiAttemptEnds[64] = {0};
    // When the USB claim held now arrived (its exchanges' budget).
    uint32_t _usbClaimAt = 0U;
    // The last Wi-Fi scan's networks, and the scan running now: when it started, the stream and request
    // that asked, and the radio mode to put back (nivalo.cli.wifi-scan.v1).
    NivaloWifiScan _wifiScan;
    bool _scanRunning = false;
    uint32_t _scanStartedAt = 0U;
    size_t _scanStream = 0U;
    char _scanRequestId[33] = {0};
    int _scanModeBefore = 0;
    bool _scanAddedStation = false;
    // The scans finished when ours started (its completion is counted after it).
    uint32_t _scansDoneAtStart = 0U;
    // The core's start mark of this scan (WiFiScanClass::_scanStarted): another scan sets its own.
    uint32_t _scanCoreStartedAt = 0U;
    // The setup protocol's streams, their frame buffers, and the change in progress.
    CliSession _cli;
    char *_cliLines[CliSession::Capacity] = {NULL, NULL};
    unsigned long _cliRestartAt = 0U;
    // The CLI serves the stock streams (no cliSerial): this provisioning owns them.
    bool _cliOwnsStockStreams = false;

    // begin() ran: a second one is refused.
    bool _begun = false;
    // What info says of the claim: only what storage and this provisioning confirm.
    NivaloClaimState _claimState;
    bool _cliProvisioningAllowed = false;
    bool _storedCredentialsChanged = false;
    NivaloSessionEnvironment::Decision _storedSession = NivaloSessionEnvironment::USE;
    bool (*_identityGate)(void *context) = NULL;
    void *_identityGateContext = NULL;
    // A provision request the identity gate holds back, validated (holdCliProvision()); its stream
    // and request ID are the session's.
    NivaloRuntimeCredentials _cliHeldCredentials;
};

#endif

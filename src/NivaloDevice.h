#ifndef NIVALO_DEVICE_H
#define NIVALO_DEVICE_H

#if (ARDUINO >= 100)
#include "Arduino.h"
#else
#include "WProgram.h"
#endif

#include <ArduinoJson.h>
#include <esp_partition.h>

#include "NivaloArguments.h"
#include "NivaloCatalog.h"
#include "NivaloClock.h"
#include "NivaloConnection.h"
#include "NivaloConsole.h"
#include "NivaloDeviceStore.h"
#include "NivaloDownlink.h"
#include "NivaloExecutor.h"
#include "NivaloHandoff.h"
#include "NivaloInvocation.h"
#include "NivaloLinkManager.h"
#include "NivaloLayout.h"
#include "NivaloLinkSpiTransport.h"
#include "NivaloClosing.h"
#include "NivaloOta.h"
#include "NivaloOtaDownload.h"
#include "NivaloOtaPolicy.h"
#include "NivaloSdkRegistry.h"
#include "NivaloSession.h"
#include "NivaloSleep.h"
#include "NivaloSettings.h"
#include "NivaloSpool.h"
#include "NivaloStatusPixel.h"
#include "NivaloAckQueue.h"
#include "NivaloReporter.h"
#include "NivaloSystemClock.h"
#include "NivaloTrialGuard.h"
#include "NivaloUplink.h"
#include "NivaloWire.h"

#ifndef NIVALO_HAS_SECONDARY_MCU
#define NIVALO_HAS_SECONDARY_MCU 0
#endif

typedef enum
{
	NIVALO_STATUS_INVALID = -1,
	NIVALO_STATUS_SUCCESS = 0,
	NIVALO_STATUS_OUT_OF_MEMORY,
	NIVALO_STATUS_TIMEOUT,
	NIVALO_STATUS_UNEXPECTED_PARAM,
	NIVALO_STATUS_UNEXPECTED_RESPONSE,
	NIVALO_STATUS_NO_RESPONSE,
	NIVALO_STATUS_DEREGISTERED
} nivalo_status_t;

typedef enum
{
	NIVALO_STATUS_GREEN,
	NIVALO_STATUS_PULSE_BLUE,
	NIVALO_STATUS_RED,
	NIVALO_STATUS_YELLOW
} NivaloStatusColor;

typedef enum
{
    NIVALO_MQTT_TRANSPORT_TLS = 0,
    NIVALO_MQTT_TRANSPORT_PLAINTEXT_LOCAL = 1
} NivaloMqttTransport;

struct NivaloMqttConfig
{
    const char *deviceId = NULL;
    const char *clientId = NULL;
    const char *username = NULL;
    const char *password = NULL;
    const char *host = NULL;
    uint16_t port = 8883;
    // Firmware identity reported in every birth: text of 1-64 bytes each.
    const char *firmwareVersion = NULL;
    const char *hardwareName = NULL;
    NivaloMqttTransport transport = NIVALO_MQTT_TRANSPORT_TLS;
    // NULL selects the library's built-in public CA bundle. A custom CA string
    // must remain valid for the lifetime of the MQTT connection.
    const char *caCertificate = NULL;
    // Firmware signing keys are public material, selected by keyId. Supply the active key and,
    // during a rotation window, the immediately previous key. An empty trust set rejects every
    // OTA job.
    const NivaloFirmwareSigningKey *firmwareSigningKeys = NULL;
    size_t firmwareSigningKeyCount = 0;
    // Origin of the Nivalo API, for example "https://iot-api.nivalo.io". OTA images are
    // downloaded only from this origin; NULL rejects every OTA job.
    const char *apiOrigin = NULL;
    // CA for the API download; NULL selects the built-in public CA bundle.
    const char *apiCaCertificate = NULL;
    const char *primaryNtpServer = "pool.ntp.org";
    const char *secondaryNtpServer = "time.cloudflare.com";
    // Disable when the application already owns SNTP/timezone setup. Nivalo still observes
    // every SNTP synchronisation to judge clock validity.
    bool configureClock = true;
    // Telemetry messages kept in RAM while offline (0-8). Oldest dropped first.
    uint8_t telemetryBufferCapacity = 0;
};

struct NivaloPinMap
{
    NivaloLinkPinMap link;
    NivaloOtaPinMap ota;
};

struct NivaloDeviceConfig
{
    NivaloMqttConfig mqtt;
    NivaloPinMap pins;
    HardwareSerial *secondarySerial = NULL;
    unsigned long secondaryBaud = 115200;
    bool watchdogEnabled = true;
    // At least NIVALO_MIN_WATCHDOG_SECONDS: one MQTT connect or OTA request blocks the loop for
    // an estimated 35 s besides its TLS handshake (DNS 15 s, TCP 5 s, MQTT/HTTP response 5-8 s,
    // request write 5 s), and the loop cannot feed the watchdog inside it. The handshake gets what
    // this leaves, up to 30 s: 25 s at the default, 15 s at the minimum (nivaloTlsHandshakeTimeoutS()).
    uint16_t watchdogTimeoutSeconds = 60;
    // The serial console: connection phases, OTA progress and start failures (README, "What the
    // serial console shows"). On by default, on Serial.
    NivaloLogConfig log;
    // false: the SDK never constructs or drives its status pixel, whatever NIVALO_STATUS_NEOPIXEL_*
    // say. The build profile (nivaloApplyBuildProfile()) turns it off unless the build names it.
    bool statusPixel = true;
};

#define NIVALO_MIN_WATCHDOG_SECONDS 50

// How the last begin() ended.
typedef enum
{
    NIVALO_START_OK = 0,
    // Out of memory or a storage error: a later begin() may succeed.
    NIVALO_START_RETRY,
    // The configuration is invalid, or the device must be claimed again: begin() fails the same
    // way until the firmware or the stored state changes, so retrying does not help.
    NIVALO_START_PERMANENT
} NivaloStartResult;

class NivaloDevice
{
public:
    NivaloDevice();
    // Stops SNTP samples reaching this device before anything is freed.
    ~NivaloDevice();

    boolean begin(unsigned long baud = 115200);
    boolean begin(HardwareSerial &hardSerial, unsigned long baud = 115200);
    boolean begin(const NivaloDeviceConfig &config);
    boolean beginMqtt(const NivaloMqttConfig &config);
    // Why the last begin()/beginMqtt() failed; the reason itself is on the serial console.
    NivaloStartResult startResult() const { return _startResult; }
    void setColor(NivaloStatusColor color);

    // --- Telemetry (batched; section 5) ---------------------------------------------------------
    // One reading published at once. value is a decimal number or, otherwise, raw text.
    size_t publishTelemetry(const char *name, const char *value, const char *unit = NULL);
    // Adds a reading to the current sample of the pending batch (opened at the time of its first
    // reading). nextTelemetrySample() closes the sample; flushTelemetry() publishes the batch.
    // A full batch is published automatically.
    bool addTelemetry(const char *name, double value, const char *unit = NULL);
    bool addTelemetryRaw(const char *name, const char *raw, const char *unit = NULL);
    void nextTelemetrySample();
    size_t flushTelemetry();
    // Every registered variable as one sample.
    size_t publishVariables();
    // uptime_ms, wifi_rssi and heap figures as one sample. Device health is also reported, free
    // of charge, in every availability heartbeat.
    size_t publishRuntimeTelemetry();

    // --- Events and state (section 6) -----------------------------------------------------------
    size_t publish(const char *eventName, const char *eventData);
    // data that is strict JSON becomes the event's data, anything else its raw text.
    size_t publishEvent(const char *name, const char *data, const char *severity = "info");
    // valueJson is strict JSON (for example "true", "21.5", "\"auto\"" or "null").
    size_t publishState(const char *name, const char *valueJson);

    // --- Capabilities (section 12) --------------------------------------------------------------
    // Register before the first connection; the catalog is sealed once it has been reported.
    bool function(const char *name, NivaloFunctionHandler handler);
    bool function(const char *name, NivaloFunctionHandler handler, const NivaloFunctionMetadata &metadata);
    // The starter API's (Nivalo.h): a handler of its own, called by adapter, on the task that runs
    // handOffInvocations()'s handoff.
    bool function(const char *name, NivaloSketchAdapter adapter, NivaloSketchHandler handler,
                  const NivaloFunctionMetadata &metadata);
    // The starter API's, before begin(): every generic invocation is handed off through handoff
    // (NivaloHandoff.h) instead of run inside loop(). Its final clock reading and handler call then
    // run on the task that calls handoff.runOffered(), never inside loop().
    void handOffInvocations(NivaloHandoff &handoff);
    bool variable(const char *name, int *reference, const char *unit = NULL);
    bool variable(const char *name, unsigned int *reference, const char *unit = NULL);
    bool variable(const char *name, long *reference, const char *unit = NULL);
    bool variable(const char *name, unsigned long *reference, const char *unit = NULL);
    bool variable(const char *name, float *reference, const char *unit = NULL);
    bool variable(const char *name, double *reference, const char *unit = NULL);
    bool variable(const char *name, bool *reference, const char *unit = NULL);
    bool variable(const char *name, String *reference, const char *unit = NULL);
    // The starter API's: a variable for the catalog only. Its values come from the sketch's task
    // (NivaloReporter.h, publishUplink()), never from here.
    bool variableDefinition(const char *name, NivaloVariableType type, const char *unit);
    // The starter API's, before begin(): the sketch's settings (protocol v1.2 section 20, NivaloSettings.h), with
    // at least one declaration. The device offers them in its birth, reports them in every poll and takes the
    // server's sets for them; the sketch's task copies the values into its variables. The virtual board speaks
    // v1.1, which has none: there they keep their defaults.
    void useSettings(NivaloDeviceSettings *settings);
    // The starter API's service, at its start on the device's task, before any network: the stored values of
    // deviceId (NULL or empty: none known yet) for the sketch (section 20.4 step 4). Only reads; begin() reads them
    // again and writes what it must.
    void readSettings(const char *deviceId);
    // The starter API's: a payload built on the sketch's task with the uplink builders, published on
    // its route now, in its envelope. True only once MQTT took it; the caller keeps it otherwise.
    bool publishUplink(NivaloUplinkKind kind, const char *payload, size_t length);
    // A handler that will return NIVALO_FUNCTION_PENDING reads its invocation token while it runs
    // (0 outside a handler call) and later reports the outcome with it, from any task:
    // completeFunction() only queues it; device.loop() journals it on the executor. Returns false
    // for a stale or unknown token or when a completion for it is already queued.
    uint32_t functionToken() const;
    bool completeFunction(uint32_t token, NivaloFunctionOutcome outcome);

    // --- Session --------------------------------------------------------------------------------
    // Publishes the retained graceful end and disconnects. backByMs: before a sleep, when the device will be back
    // (UTC ms, section 8.5); 0 for none.
    void shutdown(int64_t backByMs = 0);
    bool clockValid() const;
    // No downlink is accepted until the device is re-claimed (journal missing, corrupt or
    // unwritable), or the boot counter is missing so no session can start.
    bool needsReclaim() const;

    // --- Safe actuators (README, "Safe actuators") ----------------------------------------------
    // The generic command whose handler is running, or whose PENDING completion is not recorded
    // yet; false otherwise. Call it on the task that runs loop(). issuedAtMs, expiresAtMs and
    // sentAtMs are the platform's clock; utcNowMs() and the session's establishedAtUtcMs are this
    // device's (section 9), and the two are not compared for safety. To decide whether a command
    // may switch an output on, use nivaloCommandIsFresh() (NivaloInvocation.h).
    bool functionContext(NivaloFunctionContext *context) const;
    // Text for the caller (1-95 bytes, spec 10.5 message), sent with this invocation's terminal
    // ACK, for example why a call failed and when it can work. Call it from the handler, or before
    // completeFunction() on the task that runs loop(). False outside an invocation, once its result
    // is final (returned, or a completion queued) or for invalid text. Kept in RAM: an ACK
    // repeated after a restart carries no message.
    bool setFunctionMessage(const char *message);
    // The MQTT session as the broker confirmed it (NivaloSession.h). A disconnect the transport
    // already knows of ends it here, before the next loop() pass.
    NivaloSession session();
    // v1.2 (section 18): the welcomes the server has sent this device and it counted, one per poll it
    // answered, over every connection since begin(). After each one the device publishes the present
    // value of every variable (section 12.6): the starter API's from the sketch's task (NivaloReporter).
    uint32_t welcomes() const { return _welcomes; }
    // v1.2 (section 19): the readings kept while offline (NivaloSpool.h), for Nivalo.h's service, which calls
    // keepReadings() every pass: a sketch that drives this class itself doesn't use it. Its offer() is the sketch's
    // task's; the rest is this task's.
    NivaloSpool &spool() { return _spool; }
    // Live messages wait (the starter API's outbox): stored batches go only when none does (19.2 step 5).
    void setLiveWaiting(bool waiting) { _liveWaiting = waiting; }
    // Before begin(): this start was without its Wi-Fi first (NivaloConnection::afterOutage()).
    void afterOutage() { _connection.afterOutage(); }
    // Every pass of the service, whether the device runs or not: readings offered while offline go to flash, and
    // the clock dates them (section 19.2). Begins the spool for identity when it hasn't begun (NULL: as it is).
    void keepReadings(const char *identity);
    // Sends an MQTT PINGREQ whenever the broker has been silent for intervalSeconds (5-55), so a
    // silent broker ends session().confirmed within intervalSeconds + 10 s instead of about 70 s.
    // 0 (the default) turns it off. False for any other value.
    bool probeBroker(uint16_t intervalSeconds);
    // The trusted UTC clock (section 9) in Unix ms; false while it is not valid.
    bool utcNowMs(int64_t *utcMs) const;
    // Called before an OTA download starts, when the update ends without a restart, and before the
    // restart that activates a new image (NivaloOtaPhase). It runs synchronously inside loop(), on
    // the executor, with the job claimed and its deadline running: it must only latch outputs
    // (GPIO writes) and return within milliseconds, never block, publish, wait on the network or
    // call loop(). Time it takes delays the download, uses up the job's lifetime and counts
    // against the task watchdog (watchdogTimeoutSeconds) of the loop pass. It cannot change any
    // OTA decision. NULL removes it.
    void onOta(NivaloOtaHook hook, void *context);

    // --- Updates on trial (v1.2, specs/cloud-mqtt-v1.1.md section 11.5; README "Updates on trial") -----------
    // After an update the new version runs on trial: it is kept once, within 5 minutes of its start and in one
    // connection, it has been welcomed by Nivalo and the sketch's check said yes (without a check: loop() ran
    // over 10 s of that connection); otherwise the board goes back to the previous version by itself, also when
    // the sketch hangs. Before begin(): check is called from loop() while a question is open, once per connection
    // until it answers NIVALO_TRIAL_GOOD or NIVALO_TRIAL_GO_BACK (NIVALO_TRIAL_NOT_YET: asked again on the next
    // loop()). It must return within milliseconds. NULL removes it.
    void onTrial(NivaloTrialAnswer (*check)(void *context), void *context);
    // This version is on trial now.
    bool onTrial() const { return _trialGuard.active(); }
    // The starter API (Nivalo.cpp) runs the check and sees the sketch's loop on the sketch's task, and loop()
    // here on its own: these carry them over. Before begin().
    void trialFromSketchTask(bool hasCheck);
    uint32_t trialQuestion() const { return _trialGuard.active() ? _trialGuard.question() : 0U; }
    void trialAnswer(uint32_t question, NivaloTrialAnswer answer) { _trialGuard.answer(question, answer); }
    void trialLoopSeen(int64_t atMs) { _trialGuard.loopSeen(atMs); }
    // The trial's turn, which loop() takes too: also before begin() has started the device, or when its start
    // failed, so that the five minutes end the same way without a network (the starter API calls it while the
    // device isn't running).
    void serviceTrial();

    // --- Sleep (v1.2, specs/cloud-mqtt-v1.1.md section 8.5; README "Sleep") --------------------------------------
    // sleepFor(seconds) returns at once: the board goes into deep sleep with a timer once Nivalo has nothing for it,
    // and wakes seconds after this call (5 s to 7 days). After the wake the program starts over. The latest call
    // counts, the same value again keeps the time; 0 takes it back. On the task that runs loop(). The virtual board
    // doesn't sleep.
    void sleepFor(uint32_t seconds);
    // The starter API's service (Nivalo.cpp), each pass before loop(): what only it knows. With it, loop() leaves the
    // sleep itself to the caller (sleepDue(), sleepNow()), which delivers the sketch's messages first.
    void sleepContext(const NivaloSleepContext &context);
    // The starter API's service: how its reports close, and what its outbox holds goes to the store, before a planned
    // restart (after an update, going back; NivaloClosing.h).
    void closeBeforeRestart(const NivaloClosing &closing) { _closing = closing; }
    // The starter API's service, once at its start: the sleep starts with it, and the service carries it out.
    void sleepStart();
    // A request, or a sleep poll still out (NivaloSleep::engaged()).
    bool sleepEngaged() const { return _sleep.engaged(); }
    // The sleep's turn, which loop() takes too: also while the device isn't started (no network, no network time),
    // so that a board that can't reach Nivalo still sleeps.
    void serviceSleep();
    // A sleep is decided; sleepNow() ends the connection as decided and sleeps (on a board it doesn't return).
    bool sleepDue() const { return _sleepGo != NivaloSleep::STAY; }
    void sleepNow();
    // The present connection's first welcome, as a count of welcomes(); 0 before it.
    uint32_t firstWelcomeOfConnection() const { return _connectionFirstWelcome; }
#if defined(NIVALO_VIRTUAL_BOARD)
    // Host tests only (tests/host/virtual_sleep_offline.cpp): set, the virtual board runs the sleep as a board does
    // and calls this where a board goes into deep sleep. Unset, as in every virtual run, it doesn't sleep.
    static void (*sleepTestHook)(int64_t timerMs, bool withEnd);
#endif

    void loop();

private:
    class Platform : public NivaloExecutorPlatform
    {
    public:
        explicit Platform(NivaloDevice &device) : _device(device) {}
        bool writeJournal(const NivaloJournal &journal) override;
        bool writePending(const NivaloPendingRecord &pending) override;
        bool clearPending() override;
        bool writeFloor(uint32_t floor) override;
        NivaloStoreRead readPending(NivaloPendingRecord *pending) override;
        NivaloStoreRead readFloor(uint32_t *floor) override;
        NivaloClockReading readClock() override;
        void publishAck(const NivaloAck &ack) override;
        bool roomForResults() override;
        bool roomForOtaPhases() override;
        bool hasFunction(const char *name) override;
        bool prepareFunction(const NivaloOperation &operation) override;
        bool armPrepared(uint32_t token) override;
        NivaloFunctionOutcome invokePrepared() override;
        void disarmPrepared() override;
        void releasePrepared() override;
        NivaloRefreshOutcome refreshCatalog() override;
        NivaloDownloadOutcome downloadImage(const NivaloOperation &operation, uint32_t token) override;
        NivaloActivationOutcome activateImage() override;
        bool discardImage() override;
        bool hashRunningSlot(uint32_t sizeBytes, char sha256Hex[65]) override;
        void restart() override;
        NivaloImageState runningImageState() override;
        bool markRunningValid() override;
        void goBack() override;
        bool trialStillOpen() override;
        bool checkStorage() override;
        NivaloStoreRead readJournal(NivaloJournal *journal) override;
        bool bootRecordNamesRunning() override;
        bool otherSlotRejected(const NivaloPendingRecord &pending) override;
        NivaloStoreRead readTrialReason(uint32_t *commandSeq, uint8_t *reason) override;
        bool writeTrialReason(uint32_t commandSeq, uint8_t reason) override;
        bool clearTrialReason() override;
        uint8_t lastResetReason() override;
        bool otaPhase(NivaloOtaPhase phase) override;
        void lockClock() override;
        void unlockClock() override;
        void recordInvocation(NivaloFunctionOutcome outcome) override;

    private:
        // The SHA-256 of slot's first sizeBytes bytes, feeding the task watchdog on the way.
        bool hashSlot(const esp_partition_t *slot, uint32_t sizeBytes, char sha256Hex[65]);
        NivaloDevice &_device;
    };
    friend class Platform;

    static const char *buildWill(void *context);
    static void onClockSample(void *context, int64_t utcUs, int64_t monotonicUs);
    void feedWatchdog();
    void serviceCompletion();
    void serviceReconciliation();
    void serviceCatalogRetry();
    void mqttCallback(char *topic, byte *message, unsigned int length);
    void serviceConnection();
    // A due try waits while the console has lines to write (ConsoleHoldMs at most): true while it does.
    bool consoleHoldsTry(uint32_t nowMs, bool stationUp);
    // A connect's outcome for the station's transmit power (NivaloWifiPower.h).
    void notePowerOutcome();
    void onConnected();
    // After the first connection of a start: a warning when an update would have too little memory.
    void warnUpdateMemory();
    void serviceHeartbeat();
    void serviceWhileBusy();
    // An update's download, alone (NivaloOtaDownload.h): after its acceptance has reached the broker the connection
    // ends (endForDownload()), the tries run, and the result goes to the executor; the connection comes back.
    void serviceDownload();
    void endForDownload();
    // The message of the update's result, while its ACK can still go out (republished after a birth).
    const char *otaMessageFor(const NivaloAck &ack) const;
    void processInbox();
    // v1.2: the birth's x, the poll and the welcome (section 18.2), the kept crash (section 8.2).
    void prepareBirth();
    bool publishBirth();
    bool publishPoll();
    void servicePoll();
    void processWelcome();
    void takeCrash(uint32_t lastBoot);
    void publishVariablesAfterWelcome();
    // v1.2: settings (section 20.4). A set of the MQTT callback is checked there; serviceSettings() writes what it
    // took on the next pass, and polls once the sketch has it.
    bool takesSettings(const NivaloEpoch &session);
    void receiveSettings(const NivaloSettingsSet &set);
    void serviceSettings();
    // v1.2 (section 19): the features the birth offers, the stored batches and their receipts.
    uint8_t offeredFeatures() const;
    void serviceStored();
    void processSaved();
    bool publishStored(size_t length);
    static void saySpool(void *context, const char *line);

    int64_t monotonicUs() const;
    bool nextMessageId(char output[37]);
    bool publishEnvelope(const char *topic, const char *payload, size_t length, const char *correlationId,
                         const NivaloFirmwareInfo *firmware, bool retained);
    // The envelope stamped with messageId and sentAtMs, so a repeat sends the same bytes (section 3).
    bool publishFixedEnvelope(const char *topic, const char *messageId, int64_t sentAtMs, const char *payload,
                              size_t length, const NivaloFirmwareInfo *firmware, const NivaloEnvelopeExtras &extras,
                              size_t maxBytes, bool retained);
    // Builds (when bytes is empty) and publishes an ACK with message (NULL: none); the envelope
    // stays in bytes for a retry.
    bool publishAck(const NivaloAck &ack, const char *message, char *bytes, size_t capacity, uint16_t *length);
    void queueAck(const NivaloAck &ack, const char *message, const char *bytes, uint16_t length);

    void drainAcks();
    bool publishBatch();
    void bufferTelemetry(const char *envelope, size_t length);
    // Another identity: the open batch and the telemetry kept for the previous one go, never sent as the new one.
    void forgetTelemetry();
    void flushTelemetryBuffer();
    bool openSample();
    // Makes the batch at the first reading. False (said once) when there isn't the memory for it.
    bool makeBatch();
    bool sealCatalog();
    NivaloRefreshOutcome publishCatalog();
    // One try: the image at url into the update slot, checked against manifest; why and the HTTP status when not
    // verified.
    NivaloDownloadOutcome downloadFirmware(const NivaloOtaManifest &manifest, const char *url, NivaloDownloadFailure *why,
                                           int *httpStatus);
    bool advanceConnection();
    // Serial console reports.
    boolean startFailed(NivaloStartResult result, const char *format, ...) __attribute__((format(printf, 3, 4)));
    void reportConnection();
    void reportOtaAck(const NivaloAck &ack);
    void reportOtaOutcome();

    // UART bridge input (secondary MCU over UART).
    void serviceUart();
    void drainNivaloLink();
    void handleNivaloLinkFrame(const NivaloLinkReceivedFrame &frame);
    void publishNivaloLinkHeartbeat(const char *payload);

    String _deviceId;
    String _clientId;
    String _username;
    String _password;
    String _mqttHost;
    String _firmwareVersion;
    String _hardwareName;
    String _apiOrigin;
    const char *_apiCaCertificate = NULL;
    uint16_t _mqttPort;
    NivaloMqttTransport _mqttTransport;
    NivaloFirmwareInfo _firmware;

    NivaloTopics _topics;
    NivaloDeviceStore _store;
    Platform _platform;
    NivaloExecutor _executor;
    NivaloOtaDevice _ota;
    // A release profile's trusted keys: the SDK's own entries (NivaloFirmwareTrust.cpp).
    NivaloFirmwareSigningKey _releaseKeys[NivaloFirmwareTrustMaxKeys] = {};
    NivaloSdkRegistry _sdkRegistry;
    NivaloCatalogState _catalog;
    // How the stored catalog read: MISSING is a first enrollment; CORRUPT (unreadable) is never
    // written over and blocks the refresh until a later read succeeds.
    NivaloStoreRead _catalogRead = NIVALO_STORE_CORRUPT;
    bool _catalogReady = false;
    // A refresh that did not complete is retried while connected; a catalog this firmware cannot
    // report (refused transition, too many entries) is not.
    bool _catalogRefreshPending = false;
    bool _catalogUnreportable = false;
    int64_t _catalogRetryAtUs = 0;

    // The generic command being executed: its handler and the arguments it receives, prepared
    // before the claim.
    NivaloPreparedArguments _prepared;
    const NivaloRegisteredFunction *_preparedFunction = NULL;
    // Resolved by armPrepared(), so the handler call needs nothing else: a handler, or a
    // starter-API handler and its adapter.
    NivaloFunctionHandler _armedHandler = NULL;
    NivaloSketchAdapter _armedAdapter = NULL;
    NivaloSketchHandler _armedSketchHandler = NULL;
    JsonObjectConst _armedArguments;
    // handOffInvocations(): the handler runs on the handoff's task, which keeps its reply message
    // here; the executor's task records it in the invocation (recordInvocation()).
    bool _handsOff = false;
    // The handoff of handOffInvocations(): OTA phases go to the sketch through it too.
    NivaloHandoff *_handoff = NULL;
    char _handedOffMessage[NivaloV11::MaxAckMessageBytes + 1U] = {0};
    // Next retry of a boot reconciliation that could not read its evidence.
    int64_t _reconcileRetryAtUs = 0;
    // The asynchronous completion mailbox (written by any task, drained by loop()).
    volatile uint32_t _completionToken = 0U;
    volatile bool _completionQueued = false;
    volatile NivaloFunctionOutcome _completionOutcome = NIVALO_FUNCTION_UNKNOWN;
    NivaloConnection _connection;
    // Made by begin() when a board has the STM32 (NIVALO_HAS_SECONDARY_MCU); NULL without one, so a board
    // without it doesn't carry its 2 KB (#190).
    NivaloLinkManager *_link = NULL;
    NivaloOtaManager _otaPins;
    NivaloStatusPixel _statusPixel;
    NivaloPinMap _pins;

    // v1.2 (section 18): the birth's x, the poll and the welcome. The virtual board speaks v1.1 for now, unless a
    // local run against a platform that answers polls builds it with NIVALO_VIRTUAL_V12=1.
#if defined(NIVALO_VIRTUAL_BOARD) && !(defined(NIVALO_VIRTUAL_V12) && NIVALO_VIRTUAL_V12)
    static constexpr bool SpeaksV12 = false;
#else
    static constexpr bool SpeaksV12 = true;
#endif
    // This connection's birth as it went out, so each
    // repeat before the first welcome is the same bytes; the poll, its open q and the welcome counted for
    // it; the crash the device keeps (8.2), of this identity, until a welcome names its id.
    NivaloPoller _poller;
    // The features the birth offers: trial on a boot loader that goes back (NivaloTrial.h), settings when the sketch
    // declares some.
    uint8_t _offeredFeatures = 0U;
    bool _offersTrial = false;
    // v1.2 (section 11.5): the trial of an image the boot loader holds unconfirmed.
    NivaloTrialGuard _trialGuard;
    bool _trialStarted = false;
    bool _trialExternal = false;
    bool _trialExternalCheck = false;
    NivaloTrialAnswer (*_trialCheck)(void *context) = NULL;
    void *_trialCheckContext = NULL;
    void startTrial();
    void goBackUnstarted();
    // v1.2 (section 8.5): the sketch's sleep, and what the starter API tells of it.
    NivaloSleep _sleep;
    // The station has had an address in this start (NivaloSleepFacts::wifiJoined).
    bool _stationSeen = false;
    NivaloSleep::Action _sleepGo = NivaloSleep::STAY;
    bool _sleepExternal = false;
    NivaloSleepContext _sleepContext;
    NivaloClosing _closing;
    bool _sleepSaidVirtual = false;
    uint32_t _connectionFirstWelcome = 0U;
    // For the console's line before a sleep (ms since this start, -1: not yet): online, the first welcome, the
    // sleep poll and its grant.
    int64_t _sleepOnlineMs = -1;
    int64_t _sleepWelcomedMs = -1;
    int64_t _sleepPolledMs = -1;
    int64_t _sleepGrantedMs = -1;
    // This connection's first welcome (ms since this start), -1 before it: stored batches hold a sleep for at most
    // NivaloSleep::StoredDrainMs after it. This pass took that welcome: no sleep poll in it.
    int64_t _connectionWelcomedAtMs = -1;
    bool _firstWelcomePass = false;
    NivaloSleepFacts sleepFacts();
    void connectionEnded();
    void settleReadings();
    // The first trusted network time of a start that had a kept clock: how far off it was, on the console (#171).
    void noteNetworkTime(const NivaloClockReading &now);
    // Before a planned restart: the sketch's reports close and what it was told is kept goes to flash (NivaloClosing).
    void closeForRestart();
    NivaloBirthExtension _birthX;
    NivaloCrashRecord _birthCrash;
    char _birthMessageId[37] = {0};
    int64_t _birthSentAtMs = 0;
    char _pollMessageId[37] = {0};
    int64_t _pollSentAtMs = 0;
    NivaloPoll _poll;
    // A welcome copied out of PubSubClient's buffer, handled on the next loop pass.
    NivaloWelcome _welcomeInbox;
    bool _welcomeInboxFull = false;
    // The readings kept while offline; a receipt (saved) copied out like a welcome; the batch on the way's envelope
    // in this connection (a repeat is the same bytes).
    NivaloSpool _spool;
    NivaloWelcome _savedInbox;
    bool _savedInboxFull = false;
    bool _liveWaiting = false;
    char _storedMessageId[37] = {0};
    int64_t _storedSentAtMs = 0;
    // A welcome asked for the catalog: the next poll goes once the refresh is out.
    bool _pollAfterCatalog = false;
    uint32_t _welcomes = 0U;
    // The sketch's settings (useSettings()), and the settings' names of the catalog record, kept beside it
    // (NivaloCatalog.h): made only when there are any, now or from an earlier sketch.
    NivaloDeviceSettings *_settings = NULL;
    NivaloCatalogSettings *_catalogSettings = NULL;
    // A poll of this connection went without settings (none reportable yet): the first one that can report them
    // follows (serviceSettings()).
    bool _pollWithoutSettings = false;
    NivaloCrashRecord _crash;
    bool _hasCrash = false;
    // What this boot reports in every birth's x: why it started, the running program's ELF SHA-256 and
    // the flash family.
    const char *_resetReason = NULL;
    char _imageSha256[65] = {0};
    const char *_flashFamily = NULL;

    // Session epoch (section 8.1).
    bool _sessionReady = false;
    // shutdown() ended the session; cleared by a start.
    bool _shutDown = false;
    NivaloEpoch _epoch;
    uint32_t _heartbeatSeq = 0U;
    int64_t _nextHeartbeatUs = 0;

    // Safe actuators: the confirmed session, the running invocation and the OTA hook.
    void serviceSession();
    NivaloSessionMonitor _sessionMonitor;
    NivaloInvocation _invocation;
    NivaloOtaHook _otaHook = NULL;
    void *_otaHookContext = NULL;
    // The session epoch the downlink in the inbox arrived in and when (monotonic ms), and the same
    // for the one the executor works on.
    NivaloEpoch _inboxEpoch;
    NivaloEpoch _workingEpoch;
    int64_t _inboxReceivedMs = 0;
    int64_t _workingReceivedMs = 0;

    // One downlink copied out of PubSubClient's buffer, handled on the next loop pass, and the
    // copy the executor works on while the inbox refills.
    NivaloOperation _inbox;
    NivaloOperation _working;
    bool _inboxFull = false;
    bool _executorBusyLoop = false;

    // ACKs waiting for a connection and a valid clock (NivaloAckQueue.h). An ACK whose publish was
    // attempted keeps its envelope, so a retry sends identical bytes (section 3); a deferred one is
    // built when the clock is valid.
    // Room for an optional message (spec 10.5, up to 95 bytes before JSON escaping).
    static constexpr size_t AckEnvelopeCapacity = NivaloAckEnvelopeCapacity;
    NivaloAckQueue _acks;

    // The batch of addTelemetry() and publishTelemetry(), made at the first reading: a sketch with
    // Nivalo.h never uses it and doesn't carry its 4.5 KB (#190).
    NivaloTelemetryBatch *_batch = NULL;
    bool _batchRefusedLogged = false;
    bool _newSample = true;
    uint32_t _droppedBatches = 0U;
    uint8_t _telemetryBufferCapacity = 0U;
    String _telemetryBuffer[8];
    uint8_t _telemetryBufferHead = 0U;
    uint8_t _telemetryBufferCount = 0U;
    char _envelope[NivaloV11::MaxUplinkBytes + 1U];
    // Event and state payloads, built before the envelope around them.
    char _payload[NivaloV11::MaxUplinkBytes];

    // OTA: the inactive slot written by the current job, for the single activation call.
    const esp_partition_t *_otaTarget = NULL;
    // The slot holding the current job's verified image until it is selected or discarded
    // (Platform::discardImage()).
    const esp_partition_t *_otaStaged = NULL;
    // The flash layout measured at boot (NivaloChip.h), or NULL: an update is written and selected only
    // within it.
    const NivaloLayout *_layout = NULL;
    // The downloaded image is a chip-target recipe's (it needs _layout): checked again at activation.
    bool _otaTargetPortable = false;

    // Serial console: what was last reported, so each change prints once.
    NivaloConsole _log;
    NivaloStartResult _startResult = NIVALO_START_OK;
    bool _mqttOnline = false;
    uint32_t _mqttFailuresSeen = 0U;
    // The connect failures notePowerOutcome() has seen.
    uint32_t _powerFailuresSeen = 0U;
    // consoleHoldsTry(): a hold running since _consoleHoldSinceMs, the lines written when it started, and a port
    // that took none through a whole hold (not waited for again until it takes one).
    static const uint32_t ConsoleHoldMs = 1000U;
    bool _consoleHolding = false;
    bool _consoleUnread = false;
    uint32_t _consoleHoldSinceMs = 0U;
    uint32_t _consoleWrittenMark = 0U;
    // warnUpdateMemory() has looked, at this start's first connection.
    bool _updateMemoryChecked = false;
    int _mqttReportedFailure = 0;
    bool _mqttReportedAtMaximum = false;
    uint32_t _otaAcceptedSeq = 0U;
    uint32_t _otaReportedSeq = 0U;
    // The download in progress, what it downloads, and its result's message (for the update with that sequence).
    NivaloOtaDownload _download;
    NivaloOtaManifest _downloadManifest;
    char _downloadUrl[sizeof(NivaloOperation::url)] = {0};
    uint32_t _downloadSeq = 0U;
    uint32_t _otaMessageSeq = 0U;
    char _otaMessage[NivaloOtaDownload::MessageBytes + 1U] = {0};

    bool _watchdogEnabled = false;
    // The TLS handshake bound the watchdog leaves room for (nivaloTlsHandshakeTimeoutS()): the
    // broker's connection and every OTA download.
    uint32_t _tlsHandshakeTimeoutS = NivaloTlsHandshakeTimeoutS;
    HardwareSerial *_hardSerial;
    unsigned long _baud;

    nivalo_status_t init(unsigned long baud = 115200);

    // UART Functions
    size_t hwPrint(const char *s);
    size_t hwWrite(const char c);
    int readAvailable(char *inString);
    char readChar(void);
    byte readByte(void);
    int hwAvailable(void);
    void beginSerial(unsigned long baud);
    void setTimeout(unsigned long timeout);
    bool find(char *target);
};

#endif

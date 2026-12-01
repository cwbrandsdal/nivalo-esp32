// The provisioning store against the code it replaces. nivalo-esp32 main at 15a7fbd
// (main_15a7fbd_provisioning.h: its store, credential records, begin() from the store on, USB
// provisioning commit and setup-code read, copied unchanged) and the device's code
// (NivaloCredentials.cpp, NivaloProvisioningStoreCore.h, NivaloProvisioningBoot.h) both run on the
// same NVS stand-in, with the real ArduinoJson, the real NivaloDeviceStore for the protocol state
// and a model of Arduino-ESP32 2.0.17 Preferences, over every boot state a board can reach and the
// damaged and unreadable ones: begin() (with the USB stage finished end to end when there is one),
// then a USB provisioning and a commit. Both must make exactly the same NVS calls in the same order
// with the same results (so no read is repeated and no failure swallowed), log the same errors,
// start the same way and leave the same bytes. Also: console URLs and MQTT hosts, and the one
// step begin() adds to main's decision: a pending claim made for another claim service (another
// environment's image was flashed over USB) or by older firmware is discarded, never sent.
//
// Deliberate differences (issue #44): when the selector is not A or B (missing, which is how NVS
// reads an entry it erased after a failed CRC check, unreadable, or another value), main used slot
// A; the device uses neither slot. On those boards the device must start exactly as main does on
// the same board without its slots, log no more NVS errors, report why, and write at boot exactly
// what main writes there, the saved slots and selector left as they were. Later steps may differ
// (main may have prepared the protocol state for slot A's identity), and a commit that succeeds
// leaves a selector. And commit() writes no slot when the selector is there but can't be read
// (commitWithAnUnreadableSelector()). Issue #82: a read commit() makes that fails is made again, and
// a selector written but not read back leaves the commit unconfirmed (commitReadBack()); a commit
// whose reads succeed makes main's calls, as every state here shows. And a start first passes a
// readability gate over every claim record (the selector, both slots, the pending claim, the USB
// stage): one that is there but can't be read stops it (STORAGE_FAULT) instead of being taken for a
// missing one, so no stage recovers, no pending claim resumes, setup doesn't open, and the boot
// writes nothing (claimRecordGate()). The gate's own reads are the device's only extra NVS calls.

#include <nvs.h>

#include "NivaloClaimGuard.h"
#include "NivaloManualProvision.h"
#include "NivaloProvisioningBoot.h"
#include "NivaloProvisioningStoreCore.h"
#include "NivaloQuietPreferences.h"
#include "NivaloUrlHost.h"
#include "main_15a7fbd_provisioning.h"
#include "preferences_model.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace
{
const char Space[] = "nivalo-prov";
const char Factory[] = "nivalo-fact";
const char Tombstone[] = "superseded";
const char OldId[] = "11111111-1111-4111-8111-111111111111";
const char Id[] = "22222222-2222-4222-8222-222222222222";
const char NewId[] = "33333333-3333-4333-8333-333333333333";
// This image's claim service, and another environment's.
const char ClaimUrl[] = "https://iot-api.nivalo.io/v1/device-claims/exchange";
const char OtherClaimUrl[] = "https://iot-api-staging.nivalo.io/v1/device-claims/exchange";

// The device's store reads through NivaloQuietPreferences (#45), over the model main's copy reads through.
struct ModelTraits
{
    static String copy(const char *text) { return PreferencesModel::copy(text); }
    static void readFailed(const char *, const char *key, esp_err_t error) { PreferencesModel::logged(key, error); }
};

// Main's logged lines, in order, less a read's line for a key that isn't there: what the quiet reads
// log (#45). begin()'s lines ("nvs_open <namespace>") are the core's own on both sides, and stay.
PreferencesModel::Log withoutNotFound(const PreferencesModel::Log &log)
{
    PreferencesModel::Log kept;
    for (size_t index = 0U; index < log.size(); ++index)
        if (log[index].second != ESP_ERR_NVS_NOT_FOUND || log[index].first.compare(0U, 9U, "nvs_open ") == 0)
            kept.push_back(log[index]);
    return kept;
}
typedef NivaloQuietPreferences<PreferencesModel, ModelTraits> QuietPreferences;
typedef NivaloProvisioningStoreCore<QuietPreferences> Store;

FakeNvs &nvs() { return FakeNvs::instance(); }

void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

// --- Fixtures: real records, for either side's types ------------------------------------------

std::string pem(const char *label, char fill)
{
    return std::string("-----BEGIN ") + label + "-----\n" + std::string(100U, fill) + "\n-----END " + label + "-----\n";
}

// secret: the MQTT password and private key, which a claim attempt of the same secret carries.
template <typename Credentials>
Credentials credentials(const char *deviceId, const char *ssid, char secret, bool claimHash = false,
                        uint16_t port = 8883U)
{
    Credentials c;
    c.wifiSsid = ssid;
    c.wifiPassword = "wifi-password";
    c.deviceId = deviceId;
    c.mqttHost = "mqtt.nivalo.io";
    c.mqttPort = port;
    c.mqttClientId = deviceId;
    c.mqttUsername = deviceId;
    c.mqttPassword = std::string(43U, secret).c_str();
    c.mqttCaCertificate = pem("CERTIFICATE", 'C').c_str();
    c.devicePrivateKeyPem = pem("PRIVATE KEY", secret).c_str();
    if (claimHash) c.claimCodeSha256 = std::string(64U, 'a').c_str();
    return c;
}

std::string text(const NivaloRuntimeCredentials &c) { return NivaloCredentialRecords::serializeCredentials(c).c_str(); }

// claimUrl NULL: an attempt recorded without its claim service, as main and older firmware wrote it.
std::string pendingText(char secret, const char *claimCode = "ABCD2345", const char *claimUrl = NULL)
{
    NivaloPendingClaimAttempt a;
    if (claimUrl != NULL) require(NivaloCredentialRecords::claimOrigin(claimUrl, a.claimOrigin), "test claim URL");
    a.wifiSsid = "claim-wifi";
    a.wifiPassword = "claim-wifi-password";
    a.claimCode = claimCode;
    a.attemptId = "44444444-4444-4444-8444-444444444444";
    a.nonce = std::string(32U, 'c').c_str();
    a.publicKeyPem = pem("PUBLIC KEY", 'P').c_str();
    a.privateKeyPem = pem("PRIVATE KEY", secret).c_str();
    a.mqttCredential = std::string(43U, secret).c_str();
    a.credentialSha256 = std::string(64U, 'f').c_str();
    a.signatureBase64 = std::string(40U, 'S').c_str();
    return NivaloCredentialRecords::serializePending(a).c_str();
}

// --- One run on either side -------------------------------------------------------------------

enum Protocol
{
    NO_STATE,
    STATE_OF_ID,
    STATE_OF_OLD_ID,
    // Initialized for Id, then its journal fails to read.
    STATE_UNREADABLE,
    // Initialized for Id, then its namespace fails to open.
    STATE_UNAVAILABLE
};

struct State
{
    const char *name;
    // NULL: absent.
    const char *active;
    const char *slotA;
    const char *slotB;
    const char *pending;
    const char *stage;
    Protocol protocol;
    // "namespace/key": its lookup fails, its data read fails, its string write fails.
    const char *lookupFails;
    const char *readFails;
    const char *writeFails;
};

struct Outcome
{
    int start = -1;
    bool started = false;
    std::string error;
    std::string wifiSsid;
    bool portal = false;
    std::string credentials;
    std::string attempt;
    std::string claimCode;
    std::string pendingWifi;
    bool provisioned = false;
    std::string provisionedCredentials;
    bool committed = false;
    std::map<std::string, std::string> storage;
    std::vector<std::string> calls;
    int errors = 0;
    int notFound = 0;
    // Every logged line, in order: its key and the error it names.
    PreferencesModel::Log log;
    // The device's reason for using no saved slot (Store::UnusedSlots), after begin().
    int unused = -1;
    // NVS as begin() left it, before the USB provisioning.
    std::map<std::string, std::string> afterBoot;
};

void prepare(const State &state)
{
    nvs().reset();
    if (state.protocol != NO_STATE)
    {
        NivaloDeviceStore deviceState;
        require(deviceState.initializeIdentity(state.protocol == STATE_OF_OLD_ID ? OldId : Id),
                "test setup could not initialize the protocol state");
        deviceState.end();
    }
    nvs_handle_t handle = 0;
    require(nvs_open(Space, NVS_READWRITE, &handle) == ESP_OK, "test setup could not open the namespace");
    const char *keys[] = {"active", "slotA", "slotB", "pending", "cliStage"};
    const char *values[] = {state.active, state.slotA, state.slotB, state.pending, state.stage};
    for (size_t index = 0U; index < 5U; ++index)
        if (values[index] != NULL) require(nvs_set_str(handle, keys[index], values[index]) == ESP_OK, "test setup write");
    nvs_close(handle);
    if (state.protocol == STATE_UNREADABLE) nvs().unreadable.insert("nivalo-dev/journal");
    if (state.protocol == STATE_UNAVAILABLE) nvs().openErrors["nivalo-dev"] = ESP_FAIL;
    if (state.lookupFails != NULL) nvs().lookupErrors[state.lookupFails] = ESP_FAIL;
    if (state.readFails != NULL) nvs().unreadable.insert(state.readFails);
    if (state.writeFails != NULL) nvs().writeErrors[state.writeFails] = ESP_FAIL;
    nvs().writes.clear();
    nvs().calls.clear();
    PreferencesModel::reset();
}

std::map<std::string, std::string> snapshot()
{
    std::map<std::string, std::string> storage;
    for (std::map<std::string, FakeNvs::Entry>::const_iterator entry = nvs().entries.begin(); entry != nvs().entries.end();
         ++entry)
    {
        std::string value = entry->second.isBlob ? "blob:" : entry->second.isText ? "text:" : "u32:";
        value += std::to_string(entry->second.number) + ":";
        value.append(entry->second.bytes.begin(), entry->second.bytes.end());
        storage[entry->first] = value;
    }
    return storage;
}

void finish(Outcome &outcome)
{
    outcome.storage = snapshot();
    outcome.calls = nvs().calls;
    outcome.errors = PreferencesModel::errors();
    outcome.notFound = PreferencesModel::notFound();
    outcome.log = PreferencesModel::log();
}

std::string errorOf(const std::string &mainError)
{
    if (mainError.empty()) return "";
    if (mainError == "Interrupted CLI provisioning recovery failed") return "USB recovery failed";
    if (mainError.compare(0U, 31U, "Pending claim record unreadable") == 0) return "pending claim unreadable";
    if (mainError == "Committed claim cleanup recovery failed") return "claim cleanup failed";
    return "unexpected: " + mainError;
}

// main 15a7fbd: begin() from the store on, then USB provisioning of a Wi-Fi change, then a commit
// (a claim, a Wi-Fi change).
Outcome runMain(const State &state)
{
    prepare(state);
    Outcome outcome;
    {
        main_15a7fbd::NivaloProvisioning provisioning;
        require(provisioning._store.begin(true), "main's store did not open");
        outcome.started = provisioning.beginFromStore();
        outcome.error = errorOf(provisioning.error);
        outcome.wifiSsid = provisioning.wifiSsid;
        outcome.portal = provisioning.portal;
        outcome.credentials = main_15a7fbd::serializeCredentials(provisioning._credentials).c_str();
        outcome.attempt = main_15a7fbd::serializePending(provisioning._claimAttempt).c_str();
        outcome.claimCode = provisioning._pendingClaimCode.c_str();
        outcome.pendingWifi = std::string(provisioning._pending.wifiSsid.c_str()) + "/" + provisioning._pending.wifiPassword.c_str();
        outcome.afterBoot = snapshot();
        outcome.provisioned = provisioning.finishCliProvisioning(
            credentials<main_15a7fbd::NivaloRuntimeCredentials>(Id, "usb-wifi", 'p'), true);
        outcome.provisionedCredentials = main_15a7fbd::serializeCredentials(provisioning._credentials).c_str();
        outcome.committed = provisioning._store.commit(credentials<main_15a7fbd::NivaloRuntimeCredentials>(NewId, "later", 'n'));
    }
    finish(outcome);
    return outcome;
}

// Takes the native read-only reads made since mark out of the recorded NVS calls: each is an
// "open nivalo-prov ro" up to its "close". Preferences' own reads go through its open handle.
void setNativeReadsAside(size_t mark)
{
    std::vector<std::string> &calls = nvs().calls;
    std::vector<std::string> kept(calls.begin(), calls.begin() + static_cast<std::ptrdiff_t>(mark));
    bool native = false;
    for (size_t index = mark; index < calls.size(); ++index)
    {
        if (!native && calls[index].compare(0U, 20U, "open nivalo-prov ro ") == 0)
        {
            // An open that failed has no close: it is the whole read.
            native = calls[index] == "open nivalo-prov ro 0";
            continue;
        }
        if (!native) kept.push_back(calls[index]);
        else if (calls[index] == "close nivalo-prov") native = false;
    }
    calls.swap(kept);
}

// The device's boot operations with its own extra reads taken out of the recorded NVS calls: the
// readability gate's, and the native check of a selected slot that read nothing (#82). Main makes
// none of them; every other call must be main's.
struct GateReadsAside
{
    NivaloBootOperations<Store> &device;
    bool claimRecordsReadable()
    {
        const size_t mark = nvs().calls.size();
        const bool readable = device.claimRecordsReadable();
        setNativeReadsAside(mark);
        return readable;
    }
    // The native check of a stage Preferences read as its default (#87): set aside only when NVS holds no
    // stage, or its tombstone, so a native read of a stage that reads differs from main and fails.
    NivaloStoreRead loadCliStaged()
    {
        const std::map<std::string, FakeNvs::Entry>::const_iterator stage = nvs().entries.find(std::string(Space) + "/cliStage");
        const bool defaulted = stage == nvs().entries.end() ||
                               (stage->second.isText && std::string(stage->second.bytes.begin(), stage->second.bytes.end()) ==
                                                            std::string(NivaloCliStageTombstone, sizeof(NivaloCliStageTombstone)));
        const size_t mark = nvs().calls.size();
        const NivaloStoreRead read = device.loadCliStaged();
        if (defaulted) setNativeReadsAside(mark);
        return read;
    }
    bool finishCliStage() { return device.finishCliStage(); }
    NivaloStoreRead loadCredentials()
    {
        const size_t mark = nvs().calls.size();
        const NivaloStoreRead read = device.loadCredentials();
        // Only the trusted-selector path's slot check: the untrusted ones aren't compared call by call.
        setNativeReadsAside(mark);
        return read;
    }
    NivaloStoreRead loadPending() { return device.loadPending(); }
    bool protocolStateReady() { return device.protocolStateReady(); }
    bool pendingWasCommitted() { return device.pendingWasCommitted(); }
    bool prepareClaimedState() { return device.prepareClaimedState(); }
    bool clearPending() { return device.clearPending(); }
};

// The device: the same, through the device's code; locals in the order of main's members. Main's
// decision only: begin() then runs admitPendingClaim(), below in pendingClaimService().
Outcome runDevice(const State &state)
{
    prepare(state);
    Outcome outcome;
    {
        Store store;
        NivaloDeviceStore deviceState;
        NivaloRuntimeCredentials saved, pending;
        NivaloPendingClaimAttempt attempt;
        String pendingClaimCode;
        require(store.begin(true), "the device's store did not open");
        NivaloBootOperations<Store> operations = {store,    deviceState, saved, attempt, NivaloRuntimeCredentials(),
                                                  ClaimUrl, false};
        GateReadsAside gated = {operations};
        const NivaloProvisioningBoot::Start start = NivaloProvisioningBoot::decide(gated);
        outcome.start = start;
        outcome.unused = store._unusedSlots;
        outcome.afterBoot = snapshot();
        // What NivaloProvisioning::begin() does on each start.
        outcome.started = true;
        switch (start)
        {
        case NivaloProvisioningBoot::USB_RECOVERY_FAILED:
            outcome.started = false;
            outcome.error = "USB recovery failed";
            break;
        case NivaloProvisioningBoot::PENDING_UNREADABLE:
            outcome.started = false;
            outcome.error = "pending claim unreadable";
            break;
        case NivaloProvisioningBoot::CLAIM_CLEANUP_FAILED:
            outcome.started = false;
            outcome.error = "claim cleanup failed";
            break;
        case NivaloProvisioningBoot::STORAGE_FAULT:
            outcome.started = false;
            outcome.error = "storage fault";
            break;
        case NivaloProvisioningBoot::CLAIM_FINISHED:
            attempt = NivaloPendingClaimAttempt();
            outcome.wifiSsid = saved.wifiSsid.c_str();
            break;
        case NivaloProvisioningBoot::RESUME_CLAIM:
            pendingClaimCode = attempt.claimCode;
            pending.wifiSsid = attempt.wifiSsid;
            pending.wifiPassword = attempt.wifiPassword;
            outcome.wifiSsid = attempt.wifiSsid.c_str();
            break;
        case NivaloProvisioningBoot::USB_RECOVERED:
        case NivaloProvisioningBoot::SAVED_CREDENTIALS:
            outcome.wifiSsid = saved.wifiSsid.c_str();
            break;
        case NivaloProvisioningBoot::UNCLAIMED:
        default:
            outcome.portal = true;
            break;
        }
        outcome.credentials = NivaloCredentialRecords::serializeCredentials(saved).c_str();
        outcome.attempt = NivaloCredentialRecords::serializePending(attempt).c_str();
        outcome.claimCode = pendingClaimCode.c_str();
        outcome.pendingWifi = std::string(pending.wifiSsid.c_str()) + "/" + pending.wifiPassword.c_str();
        outcome.provisioned = nivaloFinishCliProvisioning(
            store, deviceState, credentials<NivaloRuntimeCredentials>(Id, "usb-wifi", 'p'), true, saved);
        outcome.provisionedCredentials = NivaloCredentialRecords::serializeCredentials(saved).c_str();
        outcome.committed = store.commit(credentials<NivaloRuntimeCredentials>(NewId, "later", 'n'));
    }
    finish(outcome);
    return outcome;
}

bool isSlot(const char *where) { return where != NULL && (std::string(where) == "nivalo-prov/slotA" || std::string(where) == "nivalo-prov/slotB"); }
bool failsAt(const State &state, const char *where)
{
    return (state.lookupFails != NULL && std::string(state.lookupFails) == where) ||
           (state.readFails != NULL && std::string(state.readFails) == where);
}

// The selector doesn't read as A or B: missing, unreadable or another value.
bool selectorUntrusted(const State &state)
{
    const bool trusted = state.active != NULL && (std::string(state.active) == "A" || std::string(state.active) == "B") &&
                         !failsAt(state, "nivalo-prov/active");
    return !trusted;
}

// A claim record is there but can't be read (#82): a storage fault, not a missing record. A failed
// lookup reads as unreadable whether or not the record is there; a failed data read only when it is.
bool anyRecordUnreadable(const State &state)
{
    const char *keys[] = {"nivalo-prov/active", "nivalo-prov/slotA", "nivalo-prov/slotB", "nivalo-prov/pending",
                          "nivalo-prov/cliStage"};
    const char *values[] = {state.active, state.slotA, state.slotB, state.pending, state.stage};
    for (size_t index = 0U; index < 5U; ++index)
    {
        if (state.lookupFails != NULL && std::string(state.lookupFails) == keys[index]) return true;
        if (state.readFails != NULL && std::string(state.readFails) == keys[index] && values[index] != NULL) return true;
    }
    return false;
}

// The same board without its slots (and without failures on them): main's start there is the device's.
State withoutSlots(const State &state)
{
    State bare = state;
    bare.slotA = NULL;
    bare.slotB = NULL;
    if (isSlot(bare.lookupFails)) bare.lookupFails = NULL;
    if (isSlot(bare.readFails)) bare.readFails = NULL;
    return bare;
}

// What the device's boot may leave: what main's boot leaves on the bare board, with the saved slots
// back as they were (unless that boot wrote one, finishing a USB stage).
std::map<std::string, std::string> bootStorage(const State &state, const Outcome &bare)
{
    std::map<std::string, std::string> expected = bare.afterBoot;
    const char *slots[] = {state.slotA, state.slotB};
    const char *keys[] = {"nivalo-prov/slotA", "nivalo-prov/slotB"};
    for (size_t index = 0U; index < 2U; ++index)
    {
        if (slots[index] == NULL || expected.count(keys[index]) > 0U) continue;
        std::string value = "text:0:";
        value += slots[index];
        value.push_back('\0');
        expected[keys[index]] = value;
    }
    return expected;
}

// The selector a commit left, or 0.
char selectorAfter(const Outcome &outcome)
{
    const std::map<std::string, std::string>::const_iterator found = outcome.storage.find("nivalo-prov/active");
    if (found == outcome.storage.end() || found->second.compare(0U, 7U, "text:0:") != 0 || found->second.size() < 8U) return 0;
    return found->second[7];
}

// Why the device uses no saved slot on this board, as it reports it.
int expectedUnused(const State &state)
{
    const bool slotA = (state.slotA != NULL && state.slotA[0] != '\0') || (state.lookupFails != NULL && std::string(state.lookupFails) == "nivalo-prov/slotA");
    const bool slotB = (state.slotB != NULL && state.slotB[0] != '\0') || (state.lookupFails != NULL && std::string(state.lookupFails) == "nivalo-prov/slotB");
    if (anyRecordUnreadable(state)) return -2;  // the start stops before it loads anything: not compared
    if (selectorUntrusted(state))
    {
        if (!slotA && !slotB) return Store::SLOTS_USED_OR_NONE_SAVED;
        const bool missing = state.active == NULL || state.active[0] == '\0' || failsAt(state, "nivalo-prov/active");
        return missing ? Store::SELECTOR_MISSING : Store::SELECTOR_INVALID;
    }
    if (state.active == NULL) return -2;  // not read at boot (a USB stage was finished): not compared
    const char *selected = std::string(state.active) == "B" ? state.slotB : state.slotA;
    const char *where = std::string(state.active) == "B" ? "nivalo-prov/slotB" : "nivalo-prov/slotA";
    return selected == NULL || selected[0] == '\0' || failsAt(state, where) ? Store::SELECTED_SLOT_MISSING
                                                                            : Store::SLOTS_USED_OR_NONE_SAVED;
}

void sameAsMain()
{
    const std::string oldId = text(credentials<NivaloRuntimeCredentials>(OldId, "office", 'o'));
    const std::string id = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p', true));
    const std::string rotated = text(credentials<NivaloRuntimeCredentials>(Id, "new-wifi", 'p'));
    const std::string newId = text(credentials<NivaloRuntimeCredentials>(NewId, "office", 'n', true));
    // JSON, but not valid credentials.
    const std::string badPort = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p', false, 1883U));
    NivaloRuntimeCredentials upperHash = credentials<NivaloRuntimeCredentials>(Id, "office", 'p');
    upperHash.claimCodeSha256 = std::string(64U, 'A').c_str();
    const std::string badHash = text(upperHash);
    const std::string pendingForId = pendingText('p');
    const std::string pendingForNew = pendingText('n');
    const std::string pendingBadCode = pendingText('p', "ABCD234");
    const char *O = oldId.c_str(), *I = id.c_str(), *R = rotated.c_str(), *N = newId.c_str();
    const char *PI = pendingForId.c_str(), *PN = pendingForNew.c_str();
    const char *T = Tombstone;

    const State states[] = {
        // name, active, slotA, slotB, pending, stage, protocol state, lookup fails, read fails, write fails
        {"fresh or factory reset", NULL, NULL, NULL, NULL, NULL, NO_STATE, NULL, NULL, NULL},
        {"first claim interrupted before a slot was durable", NULL, NULL, NULL, PN, NULL, NO_STATE, NULL, NULL, NULL},
        {"first commit interrupted after slot B", NULL, NULL, N, PN, NULL, NO_STATE, NULL, NULL, NULL},
        {"first commit interrupted after the selector", "B", NULL, N, PN, NULL, NO_STATE, NULL, NULL, NULL},
        {"claimed, slot B selected", "B", O, I, T, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"claimed, committed claim not cleaned up", "B", O, I, PI, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"committed claim, protocol state not yet initialized", "B", O, I, PI, NULL, NO_STATE, NULL, NULL, NULL},
        {"committed claim, protocol state of the old identity", "B", O, I, PI, NULL, STATE_OF_OLD_ID, NULL, NULL, NULL},
        {"committed claim, protocol state unavailable", "B", O, I, PI, NULL, STATE_UNAVAILABLE, NULL, NULL, NULL},
        {"committed claim, cleanup write fails", "B", O, I, PI, NULL, STATE_OF_ID, NULL, NULL, "nivalo-prov/pending"},
        {"claimed, another claim pending", "B", O, I, PN, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"claimed, B selected, A empty", "B", NULL, I, T, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"claimed, B selected, A empty, selector lookup fails", "B", NULL, I, T, NULL, STATE_OF_ID, "nivalo-prov/active",
         NULL, NULL},
        {"rotation interrupted before the selector switch", "B", R, I, T, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"rotation finished", "A", R, I, T, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"no selector, only slot A", NULL, O, NULL, NULL, NULL, STATE_OF_OLD_ID, NULL, NULL, NULL},
        {"no selector, both slots", NULL, R, I, T, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"no selector, slot A damaged", NULL, "not json", I, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"no selector, slot A not valid credentials", NULL, badPort.c_str(), I, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"no selector, slot A with a bad claim hash", NULL, badHash.c_str(), I, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"no selector, slot A unreadable", NULL, O, I, NULL, NULL, STATE_OF_ID, NULL, "nivalo-prov/slotA", NULL},
        {"no selector, slot A lookup fails", NULL, O, I, NULL, NULL, STATE_OF_ID, "nivalo-prov/slotA", NULL, NULL},
        {"selector C", "C", O, I, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"selector AB", "AB", O, I, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"selector empty", "", O, I, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"selector unreadable", "B", O, I, NULL, NULL, STATE_OF_ID, NULL, "nivalo-prov/active", NULL},
        {"selector lookup fails", "B", O, I, NULL, NULL, STATE_OF_ID, "nivalo-prov/active", NULL, NULL},
        {"selected slot missing", "B", O, NULL, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"selected slot damaged", "B", O, "not json", NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"selected slot empty", "B", O, "", NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"selected slot not valid credentials", "B", O, badPort.c_str(), NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"selected slot unreadable", "B", O, I, NULL, NULL, STATE_OF_ID, NULL, "nivalo-prov/slotB", NULL},
        {"selected slot lookup fails", "B", O, I, NULL, NULL, STATE_OF_ID, "nivalo-prov/slotB", NULL, NULL},
        {"selected slot A missing, slot B valid", "A", NULL, I, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"unselected slot damaged", "B", "not json", I, T, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"both slots damaged", "B", "not json", "not json", NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"no selector, slot B only (selector erased after the first claim)", NULL, NULL, I, T, NULL, STATE_OF_ID, NULL, NULL,
         NULL},
        {"no selector, both slots damaged", NULL, "not json", "not json", NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"no selector, slot B damaged", NULL, O, "not json", NULL, NULL, STATE_OF_OLD_ID, NULL, NULL, NULL},
        {"no selector, slot B lookup fails", NULL, NULL, I, NULL, NULL, STATE_OF_ID, "nivalo-prov/slotB", NULL, NULL},
        {"selector C, another claim pending", "C", O, I, PN, NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"no selector, slot A matches the pending claim, no protocol state", NULL, I, NULL, PI, NULL, NO_STATE, NULL, NULL,
         NULL},
        {"USB stage to finish", "B", O, I, T, R, STATE_OF_ID, NULL, NULL, NULL},
        {"USB stage to finish, pending claim to supersede", "B", O, I, PI, R, STATE_OF_ID, NULL, NULL, NULL},
        {"USB stage to finish, no protocol state", "B", O, I, T, R, NO_STATE, NULL, NULL, NULL},
        {"USB stage to finish, protocol state of the old identity", "B", O, I, T, R, STATE_OF_OLD_ID, NULL, NULL, NULL},
        {"USB stage to finish, protocol state unreadable", "B", O, I, T, R, STATE_UNREADABLE, NULL, NULL, NULL},
        {"USB stage to finish, protocol state unavailable", "B", O, I, T, R, STATE_UNAVAILABLE, NULL, NULL, NULL},
        {"USB stage to finish, slot write fails", "B", O, I, T, R, STATE_OF_ID, NULL, NULL, "nivalo-prov/slotA"},
        {"USB stage to finish, selector write fails", "B", O, I, T, R, STATE_OF_ID, NULL, NULL, "nivalo-prov/active"},
        {"USB stage to finish, supersede fails", "B", O, I, PI, R, STATE_OF_ID, NULL, NULL, "nivalo-prov/pending"},
        {"USB stage to finish, stage clear fails", "B", O, I, T, R, STATE_OF_ID, NULL, NULL, "nivalo-prov/cliStage"},
        {"USB stage to finish on a unit without credentials", NULL, NULL, NULL, NULL, R, STATE_OF_ID, NULL, NULL, NULL},
        {"USB stage finished", "B", O, I, T, T, STATE_OF_ID, NULL, NULL, NULL},
        {"USB stage damaged", "B", O, I, T, "not json", STATE_OF_ID, NULL, NULL, NULL},
        {"USB stage not valid credentials", "B", O, I, T, badPort.c_str(), STATE_OF_ID, NULL, NULL, NULL},
        {"USB stage unreadable", "B", O, I, T, R, STATE_OF_ID, NULL, "nivalo-prov/cliStage", NULL},
        {"USB stage lookup fails", "B", O, I, T, R, STATE_OF_ID, "nivalo-prov/cliStage", NULL, NULL},
        {"pending unreadable, protocol state ready", "B", O, I, PI, NULL, STATE_OF_ID, NULL, "nivalo-prov/pending", NULL},
        {"pending unreadable, no protocol state", "B", O, I, PI, NULL, NO_STATE, NULL, "nivalo-prov/pending", NULL},
        {"pending unreadable, protocol state of the old identity", "B", O, I, PI, NULL, STATE_OF_OLD_ID, NULL,
         "nivalo-prov/pending", NULL},
        {"pending unreadable, protocol state unreadable", "B", O, I, PI, NULL, STATE_UNREADABLE, NULL,
         "nivalo-prov/pending", NULL},
        {"pending unreadable, no credentials", NULL, NULL, NULL, PN, NULL, NO_STATE, NULL, "nivalo-prov/pending", NULL},
        {"pending lookup fails", "B", O, I, PI, NULL, STATE_OF_ID, "nivalo-prov/pending", NULL, NULL},
        {"pending damaged", "B", O, I, "garbage", NULL, STATE_OF_ID, NULL, NULL, NULL},
        {"pending not a valid attempt", "B", O, I, pendingBadCode.c_str(), NULL, NO_STATE, NULL, NULL, NULL},
        {"pending empty", NULL, NULL, NULL, "", NULL, NO_STATE, NULL, NULL, NULL},
        {"commit: slot write fails", "B", O, I, T, NULL, STATE_OF_ID, NULL, NULL, "nivalo-prov/slotA"},
        {"commit: selector write fails", "B", O, I, T, NULL, STATE_OF_ID, NULL, NULL, "nivalo-prov/active"},
        {"first commit: slot B write fails", NULL, NULL, NULL, PN, NULL, NO_STATE, NULL, NULL, "nivalo-prov/slotB"},
        {"first commit: selector write fails", NULL, NULL, NULL, PN, NULL, NO_STATE, NULL, NULL, "nivalo-prov/active"},
    };
    std::set<int> starts;
    size_t untrusted = 0U;
    size_t unreadable = 0U;
    size_t quieted = 0U;
    for (size_t index = 0U; index < sizeof(states) / sizeof(states[0]); ++index)
    {
        const State &state = states[index];
        const std::string name = state.name;
        const Outcome expected = runMain(state);
        const Outcome actual = runDevice(state);
        starts.insert(actual.start);
        if (expectedUnused(state) != -2)
            require(actual.unused == expectedUnused(state), name + ": the reason for using no saved slot differs");
        if (anyRecordUnreadable(state))
        {
            ++unreadable;
            // Issue #82 (#84 review): the record may hold or name a committed claim. The start stops:
            // no stage recovers, no pending claim resumes (it may be committed), setup doesn't open,
            // nothing is in memory, and the boot writes nothing.
            require(actual.start == NivaloProvisioningBoot::STORAGE_FAULT, name + ": an unreadable record didn't stop the start");
            require(!actual.started && !actual.portal && actual.wifiSsid.empty(), name + ": the start went on");
            require(actual.claimCode.empty() && actual.attempt == NivaloCredentialRecords::serializePending(NivaloPendingClaimAttempt()).c_str(),
                    name + ": a pending claim was taken up");
            require(actual.credentials == NivaloCredentialRecords::serializeCredentials(NivaloRuntimeCredentials()).c_str(),
                    name + ": credentials were loaded");
            require(actual.errors <= expected.errors, name + ": more NVS errors logged than main");
            prepare(state);
            require(actual.afterBoot == snapshot(), name + ": the boot wrote something");
            continue;
        }
        if (selectorUntrusted(state))
        {
            ++untrusted;
            // Issue #44: no slot is used. The start is main's on the same board without its slots.
            const Outcome bare = runMain(withoutSlots(state));
            require(actual.started == bare.started && actual.error == bare.error,
                    name + ": start result differs from main's without saved slots");
            require(actual.wifiSsid == bare.wifiSsid && actual.portal == bare.portal,
                    name + ": next step differs from main's without saved slots");
            require(actual.credentials == bare.credentials, name + ": a saved slot was used");
            require(actual.attempt == bare.attempt && actual.claimCode == bare.claimCode && actual.pendingWifi == bare.pendingWifi,
                    name + ": pending claim in memory differs from main's without saved slots");
            require(actual.errors <= expected.errors, name + ": more NVS errors logged than main");
            // The boot writes what main's boot writes on the bare board, and leaves the saved slots
            // and the selector as they were.
            require(actual.afterBoot == bootStorage(state, bare), name + ": the boot wrote something main wouldn't");
            // A commit that succeeds leaves a selector a later start trusts.
            if (actual.committed)
                require(selectorAfter(actual) == 'A' || selectorAfter(actual) == 'B', name + ": a commit left no selector");
            continue;
        }
        require(actual.started == expected.started && actual.error == expected.error,
                name + ": start result differs (main: " + (expected.error.empty() ? "started" : expected.error) + ")");
        require(actual.wifiSsid == expected.wifiSsid && actual.portal == expected.portal, name + ": next step differs");
        require(actual.credentials == expected.credentials, name + ": credentials in memory differ");
        require(actual.attempt == expected.attempt && actual.claimCode == expected.claimCode &&
                    actual.pendingWifi == expected.pendingWifi,
                name + ": pending claim in memory differs");
        require(actual.provisioned == expected.provisioned && actual.provisionedCredentials == expected.provisionedCredentials,
                name + ": USB provisioning differs");
        require(actual.committed == expected.committed, name + ": commit result differs");
        require(actual.calls == expected.calls, name + ": NVS calls differ (a read repeated, skipped or added)");
        // The same lines as main's, key by key and in order, but for those of a key that isn't there (#45).
        require(actual.notFound == 0 && actual.log == withoutNotFound(expected.log),
                name + ": logged errors differ (other than main's NOT_FOUND lines)");
        if (expected.notFound > 0) ++quieted;
        require(actual.storage == expected.storage, name + ": NVS differs afterwards");
    }
    // Every way begin() can go is among them, and every selector this start can't trust.
    require(starts.size() == 9U, "a boot path is never reached");
    // Main logs a NOT_FOUND line on most of them (#45): an erased board's, a claimed board's.
    require(quieted >= 10U, "few boards had main's NOT_FOUND lines to quiet");
    require(unreadable >= 15U, "the boards with a record that can't be read are not all among them");
    require(untrusted >= 20U, "the boards without a trusted selector are not all among them");
}

// #45: a key gone at the second call (erased between the length lookup and the read) gets no line
// either, in both reads; any other failure there is logged as main logs it. Same results as main's.
void secondCallSameAsMain()
{
    const esp_err_t failures[] = {ESP_ERR_NVS_NOT_FOUND, ESP_FAIL, ESP_ERR_NVS_INVALID_HANDLE};
    for (size_t index = 0U; index < sizeof(failures) / sizeof(failures[0]); ++index)
    {
        const std::string name = "second call fails with " + std::to_string(failures[index]);
        String strings[2];
        size_t lengths[2] = {0U, 0U};
        PreferencesModel::Log logs[2];
        for (int side = 0; side < 2; ++side)
        {
            nvs().reset();
            nvs_handle_t handle = 0;
            require(nvs_open(Space, NVS_READWRITE, &handle) == ESP_OK && nvs_set_str(handle, "slotA", "{\"a\":1}") == ESP_OK,
                    "test setup write");
            nvs_close(handle);
            nvs().readErrors["nivalo-prov/slotA"] = failures[index];
            PreferencesModel::reset();
            char buffer[32];
            if (side == 0)
            {
                PreferencesModel preferences;
                require(preferences.begin(Space, true), "test setup open");
                strings[side] = preferences.getString("slotA", "default");
                lengths[side] = preferences.getString("slotA", buffer, sizeof(buffer));
            }
            else
            {
                QuietPreferences preferences;
                require(preferences.begin(Space, true), "test setup open");
                strings[side] = preferences.getString("slotA", "default");
                lengths[side] = preferences.getString("slotA", buffer, sizeof(buffer));
            }
            logs[side] = PreferencesModel::log();
        }
        require(strings[0] == strings[1] && strings[1] == "default" && lengths[0] == lengths[1] && lengths[1] == 0U,
                name + ": a result differs from main's");
        require(logs[0].size() == 2U && logs[1] == withoutNotFound(logs[0]), name + ": logged errors differ from main's");
    }
}

void setupCodeSameAsMain()
{
    struct Case
    {
        const char *name;
        bool space;
        const char *code;
        bool openFails;
        bool lookupFails;
        bool readFails;
        // The read after the length lookup finds the key gone (erased in between).
        bool vanishes = false;
    } cases[] = {
        {"namespace absent", false, NULL, false, false, false},
        {"namespace fails to open", true, "ABCDEFGHJKMNPQRS", true, false, false},
        {"code absent", true, NULL, false, false, false},
        {"code stored", true, "ABCDEFGHJKMNPQRS", false, false, false},
        {"code with a letter outside the alphabet", true, "ABCDEFGHIKMNPQRS", false, false, false},
        {"code in lower case", true, "abcdefghjkmnpqrs", false, false, false},
        {"code too short", true, "ABCDEFGHJKMNPQR", false, false, false},
        {"code too long", true, "ABCDEFGHJKMNPQRST", false, false, false},
        {"code empty", true, "", false, false, false},
        {"code lookup fails", true, "ABCDEFGHJKMNPQRS", false, true, false},
        {"code read fails", true, "ABCDEFGHJKMNPQRS", false, false, true},
        {"code gone between the length and the read", true, "ABCDEFGHJKMNPQRS", false, false, false, true},
    };
    for (size_t index = 0U; index < sizeof(cases) / sizeof(cases[0]); ++index)
    {
        const Case &item = cases[index];
        const std::string name = std::string("setup code, ") + item.name;
        bool results[2] = {false, false};
        PreferencesModel::Log logs[2];
        std::string codes[2];
        std::vector<std::string> calls[2];
        for (int side = 0; side < 2; ++side)
        {
            nvs().reset();
            if (item.space)
            {
                nvs_handle_t handle = 0;
                require(nvs_open(Factory, NVS_READWRITE, &handle) == ESP_OK, "test setup could not open the namespace");
                if (item.code != NULL) require(nvs_set_str(handle, "setupCode", item.code) == ESP_OK, "test setup write");
                nvs_close(handle);
            }
            if (item.openFails) nvs().openErrors[Factory] = ESP_FAIL;
            if (item.lookupFails) nvs().lookupErrors["nivalo-fact/setupCode"] = ESP_FAIL;
            if (item.readFails) nvs().unreadable.insert("nivalo-fact/setupCode");
            if (item.vanishes) nvs().readErrors["nivalo-fact/setupCode"] = ESP_ERR_NVS_NOT_FOUND;
            nvs().calls.clear();
            PreferencesModel::reset();
            char code[17];
            memset(code, '#', sizeof(code));
            if (side == 0)
            {
                main_15a7fbd::NivaloProvisioning provisioning;
                results[side] = provisioning.loadSetupCode(code);
            }
            else
                results[side] = nivaloLoadSetupCode<QuietPreferences>(code);
            codes[side] = std::string(code, sizeof(code));
            calls[side] = nvs().calls;
            logs[side] = PreferencesModel::log();
        }
        require(results[0] == results[1] && codes[0] == codes[1], name + ": differs from main");
        // The same calls as main's, and its lines, key by key and in order, but for those about a key
        // that isn't there (#45).
        require(calls[0] == calls[1] && logs[1] == withoutNotFound(logs[0]), name + ": NVS calls or logged errors differ from main");
        if (item.vanishes)
            require(logs[0].size() == 1U && logs[0][0].second == ESP_ERR_NVS_NOT_FOUND && logs[1].empty(),
                    name + ": main's line for the key gone at the read isn't the one left out");
    }
}

std::string host(const char *url)
{
    char output[64];
    nivaloUrlHost(url, output, sizeof(output));
    return output;
}

std::string environment(const char *url)
{
    char output[96];
    nivaloDescribeEnvironment(url, output, sizeof(output));
    return output;
}

void consoleUrls()
{
    require(host("https://iot-api.nivalo.io/v1/device-claims/exchange") == "iot-api.nivalo.io", "plain host");
    require(host("https://user:secret@Evil.Example:8443/path?sig=abc#frag") == "evil.example", "userinfo kept");
    require(host("https://token@iot-api.nivalo.io") == "iot-api.nivalo.io", "token kept");
    require(host("https://a@b@iot-api.nivalo.io/x") == "iot-api.nivalo.io", "nested userinfo kept");
    require(host("https://iot-api.nivalo.io/v1?next=user@other.example") == "iot-api.nivalo.io", "query taken for userinfo");
    require(host("https://iot-api.nivalo.io?token=secret") == "iot-api.nivalo.io", "query kept");
    require(host("https://[::1]:8443/x") == "[::1]", "IPv6 literal");
    require(host("https://secret@") == "" && host(NULL) == "", "empty host");
    char small[5];
    nivaloUrlHost("https://token@abcdefgh.example", small, sizeof(small));
    require(std::string(small) == "abcd", "host not cut to capacity");
    require(environment("https://secret@iot-api-staging.nivalo.io/v1") == "staging", "staging");
    require(environment("https://iot-api.nivalo.io") == "production", "production");
    require(environment("https://tok:pw@local.test:1/x?sig=1") == "API local.test", "other API host");
    require(environment(NULL) == "no API origin", "no origin");

    // MQTT hosts: a name or an address, never a URL.
    const char *plain[] = {"mqtt.nivalo.io", "MQTT.Nivalo.IO.", "192.168.1.10", "::1", "fd00::1", "[::1]", "broker_1",
                           "localhost"};
    for (size_t index = 0U; index < sizeof(plain) / sizeof(plain[0]); ++index)
        require(nivaloIsPlainHost(plain[index]), std::string("plain host refused: ") + plain[index]);
    const char *urls[] = {"", "mqtt://mqtt.nivalo.io", "user:pw@mqtt.nivalo.io", "mqtt.nivalo.io/x",
                          "mqtt.nivalo.io?token=1", "mqtt.nivalo.io#f", "mqtt nivalo.io", "mqtt\tnivalo.io",
                          "mqtt.nivalo.io\n", "mqtt%2enivalo.io"};
    for (size_t index = 0U; index < sizeof(urls) / sizeof(urls[0]); ++index)
        require(!nivaloIsPlainHost(urls[index]), "URL accepted as a host");
    require(!nivaloIsPlainHost(NULL) && !nivaloIsPlainHost(std::string(254U, 'a').c_str()) &&
                nivaloIsPlainHost(std::string(253U, 'a').c_str()),
            "host length bound");
    // An absolute name: one root dot on top of the 253.
    require(nivaloIsPlainHost((std::string(253U, 'a') + ".").c_str()) &&
                !nivaloIsPlainHost((std::string(254U, 'a') + ".").c_str()) && !nivaloIsPlainHost("."),
            "trailing root dot");
}

// begin() continues a pending claim only with the claim service it was made for: after a USB
// reflash to another environment's image, a claim code and proposed credential made for the old
// one are discarded, never sent to the new one. The device keeps attempts under the versioned key,
// which older firmware never reads, and still reads (then finishes or discards) the older key.
void pendingClaimService()
{
    const std::string id = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p', true));
    const std::string here = pendingText('n', "ABCD2345", ClaimUrl);
    const std::string other = pendingText('n', "ABCD2345", OtherClaimUrl);
    const std::string otherPort = pendingText('n', "ABCD2345", "https://iot-api.nivalo.io:8443/v1/device-claims/exchange");
    const std::string older = pendingText('n');
    // Claims whose identity is already committed (secret 'p', as in id).
    const std::string committedOther = pendingText('p', "ABCD2345", OtherClaimUrl);
    const std::string committedOlder = pendingText('p');
    const char *I = id.c_str();

    struct Case
    {
        // pending: the older key, as older firmware left it.
        State state;
        // The versioned key, or NULL.
        const char *versioned;
        NivaloProvisioningBoot::Start start;
        bool resumed;
    };
    const Case cases[] = {
        {{"made for this claim service", NULL, NULL, NULL, NULL, NULL, NO_STATE, NULL, NULL, NULL}, here.c_str(),
         NivaloProvisioningBoot::RESUME_CLAIM, true},
        {{"made for this service, older firmware's record beside it", NULL, NULL, NULL, older.c_str(), NULL, NO_STATE, NULL,
          NULL, NULL},
         here.c_str(), NivaloProvisioningBoot::RESUME_CLAIM, true},
        {{"made for another environment", NULL, NULL, NULL, NULL, NULL, NO_STATE, NULL, NULL, NULL}, other.c_str(),
         NivaloProvisioningBoot::UNCLAIMED, false},
        {{"made for another port", NULL, NULL, NULL, NULL, NULL, NO_STATE, NULL, NULL, NULL}, otherPort.c_str(),
         NivaloProvisioningBoot::UNCLAIMED, false},
        {{"recorded by older firmware", NULL, NULL, NULL, older.c_str(), NULL, NO_STATE, NULL, NULL, NULL}, NULL,
         NivaloProvisioningBoot::UNCLAIMED, false},
        {{"claimed, another environment's claim pending", "B", NULL, I, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
         other.c_str(), NivaloProvisioningBoot::SAVED_CREDENTIALS, false},
        {{"another environment's, discard fails", NULL, NULL, NULL, NULL, NULL, NO_STATE, NULL, NULL,
          "nivalo-prov/pendingV2"},
         other.c_str(), NivaloProvisioningBoot::PENDING_DISCARD_FAILED, false},
        {{"older firmware's, discard fails", NULL, NULL, NULL, older.c_str(), NULL, NO_STATE, NULL, NULL,
          "nivalo-prov/pending"},
         NULL, NivaloProvisioningBoot::PENDING_DISCARD_FAILED, false},
        // Finishing a committed claim sends nothing.
        {{"committed claim of another environment", "B", NULL, I, NULL, NULL, STATE_OF_ID, NULL, NULL, NULL},
         committedOther.c_str(), NivaloProvisioningBoot::CLAIM_FINISHED, false},
        {{"committed claim left by older firmware", "B", NULL, I, committedOlder.c_str(), NULL, STATE_OF_ID, NULL, NULL,
          NULL},
         NULL, NivaloProvisioningBoot::CLAIM_FINISHED, false},
    };
    for (size_t index = 0U; index < sizeof(cases) / sizeof(cases[0]); ++index)
    {
        const Case &c = cases[index];
        const std::string name = c.state.name;
        prepare(c.state);
        if (c.versioned != NULL)
        {
            // Written past the failures prepare() set up, which are for the device's own calls.
            const std::map<std::string, esp_err_t> failures = nvs().writeErrors;
            nvs().writeErrors.clear();
            nvs_handle_t handle = 0;
            require(nvs_open(Space, NVS_READWRITE, &handle) == ESP_OK &&
                        nvs_set_str(handle, NivaloPendingClaimKey, c.versioned) == ESP_OK,
                    "test setup could not write the versioned pending claim");
            nvs_close(handle);
            nvs().writeErrors = failures;
        }
        Store store;
        store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
        NivaloDeviceStore deviceState;
        NivaloRuntimeCredentials saved;
        NivaloPendingClaimAttempt attempt;
        require(store.begin(true), "the device's store did not open");
        NivaloBootOperations<Store> operations = {store,    deviceState, saved, attempt, NivaloRuntimeCredentials(),
                                                  ClaimUrl, false};
        const NivaloProvisioningBoot::Start start =
            NivaloProvisioningBoot::admitPendingClaim(NivaloProvisioningBoot::decide(operations), operations);
        require(start == c.start, name + ": starts another way");
        // As begin() does on a finished claim.
        if (start == NivaloProvisioningBoot::CLAIM_FINISHED) attempt = NivaloPendingClaimAttempt();
        // What begin() continues with: the claim code it would send, and what a restart reads.
        require(c.resumed ? attempt.claimCode == "ABCD2345" && NivaloCredentialRecords::pendingMadeFor(attempt, ClaimUrl)
                          : attempt.claimCode.length() == 0U,
                name + (c.resumed ? ": the claim is not continued" : ": a claim code stays in memory"));
        nvs().writeErrors.clear();
        Store reread;
        reread.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
        NivaloPendingClaimAttempt left;
        require(reread.begin(true), "reread store");
        const NivaloStoreRead read = reread.loadPending(left);
        if (c.resumed)
            require(read == NIVALO_STORE_OK && left.claimOrigin == attempt.claimOrigin, name + ": the attempt was not kept");
        else if (c.start != NivaloProvisioningBoot::PENDING_DISCARD_FAILED)
            require(read == NIVALO_STORE_MISSING, name + ": the attempt is still stored, a restart would send it");
    }

    // A new attempt goes to the versioned key only: older firmware, after a downgrade, reads the older
    // key and finds nothing to send.
    {
        prepare(State{"save", NULL, NULL, NULL, NULL, NULL, NO_STATE, NULL, NULL, NULL});
        Store store;
        store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
        NivaloPendingClaimAttempt attempt;
        require(store.begin(true) && NivaloCredentialRecords::parsePending(here.c_str(), attempt) &&
                    store.savePending(attempt),
                "save a new attempt");
        require(nvs().entries.count(std::string(Space) + "/" + NivaloPendingClaimKey) == 1U &&
                    nvs().entries.count(std::string(Space) + "/" + NivaloOlderPendingClaimKey) == 0U,
                "a new attempt is written where older firmware reads it");
        Store olderFirmware;
        NivaloPendingClaimAttempt seen;
        require(olderFirmware.begin(true) && olderFirmware.loadPending(seen) == NIVALO_STORE_MISSING,
                "older firmware reads a new attempt");
    }

    // The service of a claim URL: scheme and host in any letter case, the port written out.
    String origin;
    require(NivaloCredentialRecords::claimOrigin(ClaimUrl, origin) && origin == "https://iot-api.nivalo.io:443" &&
                NivaloCredentialRecords::claimOrigin("HTTPS://IoT-API.Nivalo.IO:443/v1/device-claims/exchange", origin) &&
                origin == "https://iot-api.nivalo.io:443",
            "claim origin");
    require(!NivaloCredentialRecords::claimOrigin("http://iot-api.nivalo.io/v1/device-claims/exchange", origin) &&
                !NivaloCredentialRecords::claimOrigin("https://user@iot-api.nivalo.io/v1", origin) &&
                !NivaloCredentialRecords::claimOrigin("https://iot-api.nivalo.io:0/v1", origin) &&
                !NivaloCredentialRecords::claimOrigin("https://iot-api.nivalo.io:65536/v1", origin) &&
                !NivaloCredentialRecords::claimOrigin("https://iot-api.nivalo.io?x=1", origin) &&
                !NivaloCredentialRecords::claimOrigin("https://", origin) && !NivaloCredentialRecords::claimOrigin(NULL, origin),
            "a claim URL that is not plain HTTPS has an origin");
    // NivaloProvisioning normalizes its claim URL once: scheme and host lower-cased, the rest exact.
    // An attempt admitted for a URL written in capitals then passes every check the claim exchange
    // makes (an https:// URL, a claim service this build may use, the attempt's own service).
    const String configured = "HTTPS://IoT-API.Nivalo.IO:443/v1/Device-Claims/Exchange";
    String normalized;
    require(NivaloCredentialRecords::normalizeClaimUrl(configured.c_str(), normalized) &&
                normalized == "https://iot-api.nivalo.io:443/v1/Device-Claims/Exchange",
            "claim URL normalization");
    NivaloPendingClaimAttempt admitted;
    require(NivaloCredentialRecords::parsePending(pendingText('n', "ABCD2345", configured.c_str()).c_str(), admitted) &&
                std::strncmp(normalized.c_str(), "https://", 8U) == 0 && NivaloBuild::claimUrlAllowed(normalized.c_str()) &&
                NivaloCredentialRecords::pendingMadeFor(admitted, normalized.c_str()) &&
                NivaloCredentialRecords::pendingMadeFor(admitted, configured.c_str()),
            "admission and the claim exchange disagree on a claim URL in capitals");
    String same, none, empty;
    require(NivaloCredentialRecords::normalizeClaimUrl("http://Example.COM/x", same) && same == "http://Example.COM/x" &&
                NivaloCredentialRecords::normalizeClaimUrl(NULL, none) && none == "" &&
                NivaloCredentialRecords::normalizeClaimUrl("", empty) && empty == "",
            "a claim URL changed that needs no normalizing");
    NivaloPendingClaimAttempt parsed;
    require(NivaloCredentialRecords::parsePending(here.c_str(), parsed) && NivaloCredentialRecords::pendingMadeFor(parsed, ClaimUrl) &&
                NivaloCredentialRecords::pendingMadeFor(parsed, "https://IOT-API.NIVALO.IO/v1/device-claims/exchange") &&
                !NivaloCredentialRecords::pendingMadeFor(parsed, OtherClaimUrl) &&
                !NivaloCredentialRecords::pendingMadeFor(parsed, NULL),
            "an attempt's claim service does not survive its record");
    require(NivaloCredentialRecords::parsePending(older.c_str(), parsed) && !NivaloCredentialRecords::pendingMadeFor(parsed, ClaimUrl),
            "an attempt without a claim service is sent");
}

// A unit with a pending claim of this image's own service, on the device's versioned key.
void preparePendingHere(const std::string &record)
{
    prepare(State{"pending here", NULL, NULL, NULL, NULL, NULL, NO_STATE, NULL, NULL, NULL});
    nvs_handle_t handle = 0;
    require(nvs_open(Space, NVS_READWRITE, &handle) == ESP_OK && nvs_set_str(handle, NivaloPendingClaimKey, record.c_str()) == ESP_OK,
            "test setup could not write the pending claim");
    nvs_close(handle);
    nvs().calls.clear();
}

NivaloProvisioningBoot::Start bootRecovery(const char *claimUrl, NivaloPendingClaimAttempt &attempt)
{
    Store store;
    store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
    NivaloDeviceStore deviceState;
    NivaloRuntimeCredentials saved;
    require(store.begin(true), "the device's store did not open");
    NivaloBootOperations<Store> operations = {store, deviceState, saved, attempt, NivaloRuntimeCredentials(), claimUrl, false};
    return NivaloProvisioningBoot::admitPendingClaim(NivaloProvisioningBoot::decide(operations), operations);
}

// NivaloProvisioning::begin() prepares its claim URL (normalizeClaimUrl()) before anything touches
// NVS, and stops with an error when the copy cannot be allocated. Boot recovery with the empty URL
// that would leave takes this service's own pending claim for another's and discards it; stopping
// first keeps it, and the restart resumes the claim. (begin() itself is not host-compiled: this
// follows its order.)
void claimUrlOutOfMemory()
{
    const std::string here = pendingText('n', "ABCD2345", ClaimUrl);
    preparePendingHere(here);
    for (int successful = 0; successful <= 1; ++successful)
    {
        String url = "left over";
        String::concatsBeforeFailure() = successful;
        const bool prepared = NivaloCredentialRecords::normalizeClaimUrl(ClaimUrl, url);
        String::concatsBeforeFailure() = -1;
        String origin;
        require(!prepared && url.length() == 0U && !NivaloCredentialRecords::claimOrigin(url.c_str(), origin),
                "a claim URL that could not be copied lets begin() go on");
    }
    require(nvs().calls.empty(), "NVS was touched before the claim URL was ready");

    // The restart: the claim URL is ready and boot recovery continues the same claim.
    String url;
    NivaloPendingClaimAttempt attempt;
    require(NivaloCredentialRecords::normalizeClaimUrl(ClaimUrl, url) && url == ClaimUrl &&
                bootRecovery(url.c_str(), attempt) == NivaloProvisioningBoot::RESUME_CLAIM &&
                attempt.claimCode == "ABCD2345",
            "the claim is not resumed after the restart");

    // Why begin() stops: boot recovery on the empty URL would discard the same claim.
    preparePendingHere(here);
    NivaloPendingClaimAttempt discarded;
    require(bootRecovery("", discarded) == NivaloProvisioningBoot::UNCLAIMED && discarded.claimCode.length() == 0U,
            "boot recovery on an empty claim URL no longer discards: revisit this test");
}

// USB provisioning says whether it wrote the stored credentials, also when it failed after
// switching them and the credentials in RAM stayed the old ones. The Nivalo service then restarts
// the board instead of running a device on credentials that are no longer the stored ones.
void usbProvisioningActiveWritten()
{
    const std::string id = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p', true));
    const NivaloRuntimeCredentials rotated = credentials<NivaloRuntimeCredentials>(Id, "usb-wifi", 'q');
    struct Case
    {
        const char *name;
        Protocol protocol;
        const char *writeFails;
        bool finished;
        bool activeWritten;
        // The stored credentials are the new ones.
        bool storedRotated;
    };
    const Case cases[] = {
        {"finished", STATE_OF_ID, NULL, true, true, true},
        {"the stage write fails", STATE_OF_ID, "nivalo-prov/cliStage", false, false, false},
        // A failed selector write counts as written: on a device it may still have reached flash.
        {"the selector write fails", STATE_OF_ID, "nivalo-prov/active", false, true, false},
        // After the selector switch: the pending claim cannot be superseded, or the protocol state
        // does not read back.
        {"superseding the pending claim fails after the switch", STATE_OF_ID, "nivalo-prov/pending", false, true, true},
        {"the protocol state is unreadable after the switch", STATE_UNREADABLE, NULL, false, true, true},
    };
    for (size_t index = 0U; index < sizeof(cases) / sizeof(cases[0]); ++index)
    {
        const Case &c = cases[index];
        const std::string name = c.name;
        const State state = {c.name, "B", NULL, id.c_str(), NULL, NULL, c.protocol, NULL, NULL, c.writeFails};
        prepare(state);
        Store store;
        NivaloDeviceStore deviceState;
        NivaloRuntimeCredentials inRam;
        require(store.begin(true) && store.load(inRam) && text(inRam) == id, name + ": test setup");
        bool activeWritten = !c.activeWritten;
        const bool finished = nivaloFinishCliProvisioning(store, deviceState, rotated, true, inRam, &activeWritten);
        NivaloRuntimeCredentials stored;
        require(store.load(stored), name + ": the stored credentials do not load");
        require(finished == c.finished, name + ": finished");
        require(activeWritten == c.activeWritten, name + ": whether the stored credentials were written");
        require(text(stored) == (c.storedRotated ? text(rotated) : id), name + ": the stored credentials");
        require(text(inRam) == (c.finished ? text(rotated) : id), name + ": the credentials in RAM");
    }
}
} // namespace

// USB manual provisioning (NivaloCredentialRecords::parseManualProvision()) reads each credential
// field at its decoded length: one with an escaped NUL is refused, never cut at the NUL, and a copy
// that could not be made refuses the request.
std::string provisionRequest(const std::string &ssid, const std::string &wifiPassword, const std::string &mqttPassword)
{
    return std::string("{\"schema\":\"nivalo.cli.provision.v1\",\"requestId\":\"r1\",\"wifi\":{\"ssid\":\"") + ssid +
           "\",\"password\":\"" + wifiPassword + "\"},\"mqtt\":{\"deviceId\":\"" + Id +
           "\",\"host\":\"mqtt.nivalo.io\",\"port\":8883,\"useTls\":true,\"clientId\":\"device-client\","
           "\"username\":\"device-user\",\"password\":\"" + mqttPassword + "\"}}";
}

bool parseProvision(const std::string &json, NivaloRuntimeCredentials &replacement)
{
    DynamicJsonDocument document(2048);
    require(deserializeJson(document, json) == DeserializationError::Ok, "provision request JSON");
    return NivaloCredentialRecords::parseManualProvision(document.as<JsonObjectConst>(), replacement);
}

void manualProvisionFields()
{
    NivaloRuntimeCredentials accepted;
    require(parseProvision(provisionRequest("kitchen", "12345678", "0123456789abcdef"), accepted) &&
                accepted.wifiSsid == "kitchen" && accepted.wifiPassword == "12345678" && accepted.deviceId == Id &&
                accepted.mqttHost == "mqtt.nivalo.io" && accepted.mqttPort == 8883U &&
                accepted.mqttClientId == "device-client" && accepted.mqttUsername == "device-user" &&
                accepted.mqttPassword == "0123456789abcdef",
            "a valid manual provision was refused or copied wrong");
    // kitchen\u0000guest decodes to 13 bytes. In each case the prefix before the NUL is itself a
    // valid value (an SSID; an 8-byte Wi-Fi password; a 16-byte MQTT password), so only reading the
    // whole decoded field refuses it.
    const char *withNul[][3] = {{"kitchen\\u0000guest", "12345678", "0123456789abcdef"},
                                {"kitchen", "12345678\\u0000tail", "0123456789abcdef"},
                                {"kitchen", "12345678", "0123456789abcdef\\u0000tail"}};
    for (size_t index = 0U; index < sizeof(withNul) / sizeof(withNul[0]); ++index)
    {
        NivaloRuntimeCredentials refused;
        require(!parseProvision(provisionRequest(withNul[index][0], withNul[index][1], withNul[index][2]), refused),
                "a field with an escaped NUL was accepted (case " + std::to_string(index) + ")");
    }
    // Each of the seven copies failing in turn (the Wi-Fi password second).
    for (int failing = 0; failing < 7; failing++)
    {
        NivaloRuntimeCredentials partial;
        DynamicJsonDocument document(2048);
        require(deserializeJson(document, provisionRequest("kitchen", "12345678", "0123456789abcdef")) ==
                    DeserializationError::Ok,
                "provision request JSON");
        String::assignmentsBeforeFailure() = failing;
        const bool parsed = NivaloCredentialRecords::parseManualProvision(document.as<JsonObjectConst>(), partial);
        String::assignmentsBeforeFailure() = -1;
        require(!parsed, "copy " + std::to_string(failing) + " failed and the request was accepted");
    }
}
// Before boot recovery, a staging or production build discards an interrupted USB provision for a
// broker it must not use (nivaloAdmitCliStage()), so recovery never commits it: the saved session
// stays as it is. Its own environment's stage is still finished, a stage that cannot be discarded
// stops the start, and a developer build reads nothing (its boot is main's, checked above).
void foreignCliStage()
{
    const std::string active = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p'));
    NivaloRuntimeCredentials staging = credentials<NivaloRuntimeCredentials>(Id, "usb-wifi", 'q', false, 8884U);
    staging.mqttHost = "mqtt-staging.nivalo.io";
    staging.environment = "staging";
    NivaloRuntimeCredentials production = credentials<NivaloRuntimeCredentials>(Id, "usb-wifi", 'q');
    production.environment = "production";
    NivaloRuntimeCredentials unrelated = production;
    unrelated.mqttHost = "broker.example.com";
    const std::string stagingStage = text(staging), productionStage = text(production), unrelatedStage = text(unrelated);
    struct Case
    {
        const char *name;
        const char *build;
        const std::string *stage;
        const char *writeFails;
        NivaloCliStageAdmission admission;
        NivaloProvisioningBoot::Start start;
        const char *ssid;
    };
    const Case cases[] = {
        {"a staging stage on production", "production", &stagingStage, NULL, NIVALO_CLI_STAGE_DISCARDED,
         NivaloProvisioningBoot::SAVED_CREDENTIALS, "office"},
        {"a production stage on staging", "staging", &productionStage, NULL, NIVALO_CLI_STAGE_DISCARDED,
         NivaloProvisioningBoot::SAVED_CREDENTIALS, "office"},
        {"an unrelated broker's stage on production", "production", &unrelatedStage, NULL, NIVALO_CLI_STAGE_DISCARDED,
         NivaloProvisioningBoot::SAVED_CREDENTIALS, "office"},
        {"production's own stage", "production", &productionStage, NULL, NIVALO_CLI_STAGE_NONE_OR_KEPT,
         NivaloProvisioningBoot::USB_RECOVERED, "usb-wifi"},
        {"a developer build", NULL, &stagingStage, NULL, NIVALO_CLI_STAGE_NONE_OR_KEPT,
         NivaloProvisioningBoot::USB_RECOVERED, "usb-wifi"},
    };
    for (const Case &c : cases)
    {
        prepare(State{c.name, "A", active.c_str(), NULL, NULL, c.stage->c_str(), STATE_OF_ID, NULL, NULL, c.writeFails});
        Store store;
        store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
        require(store.begin(true), "the device's store did not open");
        nvs().calls.clear();
        const NivaloCliStageAdmission admission = nivaloAdmitCliStage(store, c.build);
        require(admission == c.admission, std::string(c.name) + ": wrong stage admission");
        if (c.build == NULL) require(nvs().calls.empty(), std::string(c.name) + ": the admission touched NVS");
        NivaloDeviceStore deviceState;
        NivaloRuntimeCredentials saved;
        NivaloPendingClaimAttempt attempt;
        NivaloBootOperations<Store> operations = {store, deviceState, saved, attempt, NivaloRuntimeCredentials(), ClaimUrl, false};
        const NivaloProvisioningBoot::Start start =
            NivaloProvisioningBoot::admitPendingClaim(NivaloProvisioningBoot::decide(operations), operations);
        require(start == c.start && saved.wifiSsid == c.ssid, std::string(c.name) + ": wrong start or saved session");
        if (admission == NIVALO_CLI_STAGE_DISCARDED)
            require(saved.mqttHost == "mqtt.nivalo.io" && saved.mqttPort == 8883U,
                    std::string(c.name) + ": the active credentials changed");
    }

    // A foreign stage that cannot be discarded stops the start before recovery could commit it.
    prepare(State{"undiscardable", "A", active.c_str(), NULL, NULL, stagingStage.c_str(), STATE_OF_ID, NULL, NULL,
                  "nivalo-prov/cliStage"});
    Store store;
    store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
    require(store.begin(true), "the device's store did not open");
    // #84 round 3: a stage that couldn't be discarded holds the board in the claim guard.
    require(nivaloStageAdmissionHoldsGuard(NIVALO_CLI_STAGE_DISCARD_FAILED) &&
                !nivaloStageAdmissionHoldsGuard(NIVALO_CLI_STAGE_DISCARDED) &&
                !nivaloStageAdmissionHoldsGuard(NIVALO_CLI_STAGE_NONE_OR_KEPT),
            "a stage that couldn't be discarded doesn't hold the board");
    require(nivaloAdmitCliStage(store, "production") == NIVALO_CLI_STAGE_DISCARD_FAILED,
            "a foreign stage that could not be discarded was not reported");
    NivaloRuntimeCredentials left;
    require(store.loadCliStaged(left) == NIVALO_STORE_OK && left.mqttHost == "mqtt-staging.nivalo.io",
            "the undiscarded stage is not left as it was");

    // #87: a stage that read at the gate but not at admission stops the start too, never taken for
    // none: a recovery that read it later would commit a stage admission couldn't check.
    nvs().unreadable.insert(std::string(Space) + "/cliStage");
    require(nivaloAdmitCliStage(store, "production") == NIVALO_CLI_STAGE_UNREADABLE &&
                nivaloStageAdmissionHoldsGuard(NIVALO_CLI_STAGE_UNREADABLE),
            "an unreadable stage passed admission as no stage");
    nvs().unreadable.clear();

    // #94 review: NVS read the stage, but Preferences couldn't allocate its copy (an empty, invalid
    // String). Unread, for want of memory: never taken for no stage.
    PreferencesModel::copiesBeforeFailure() = 0;
    require(nivaloAdmitCliStage(store, "production") == NIVALO_CLI_STAGE_UNREADABLE && store.readOutOfMemory(),
            "a stage whose copy couldn't be allocated passed admission as no stage");
    PreferencesModel::copiesBeforeFailure() = -1;
}

// Issue #44: with the selector there but unreadable when a commit reads it, commit() writes no
// slot (main's default A would overwrite the live slot B) and says why; a missing one is main's A.
void commitWithAnUnreadableSelector()
{
    const std::string old = text(credentials<NivaloRuntimeCredentials>(OldId, "office", 'o'));
    const std::string live = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p'));
    const NivaloRuntimeCredentials replacement = credentials<NivaloRuntimeCredentials>(NewId, "later", 'n');
    const char *failures[] = {"lookup", "data read"};
    for (size_t failure = 0U; failure < 2U; ++failure)
    {
        const State state = {"commit", "B", old.c_str(), live.c_str(), Tombstone, NULL, STATE_OF_ID, NULL, NULL, NULL};
        prepare(state);
        Store store;
        require(store.begin(true), "the store did not open");
        NivaloRuntimeCredentials loaded;
        require(store.load(loaded) && text(loaded) == live, "slot B is not the one loaded");
        const std::map<std::string, std::string> before = snapshot();
        if (failure == 0U)
            nvs().lookupErrors["nivalo-prov/active"] = ESP_FAIL;
        else
            nvs().unreadable.insert("nivalo-prov/active");
        require(!store.commit(replacement), std::string(failures[failure]) + ": a commit with an unreadable selector succeeded");
        require(store._commitSelectorUnreadable, std::string(failures[failure]) + ": the refusal is not reported");
        require(snapshot() == before, std::string(failures[failure]) + ": a commit with an unreadable selector wrote something");
    }

    // A missing selector (fresh, erased) is main's A: the commit writes slot B and the selector.
    const State fresh = {"fresh", NULL, NULL, NULL, NULL, NULL, NO_STATE, NULL, NULL, NULL};
    prepare(fresh);
    Store store;
    require(store.begin(true), "the store did not open");
    require(store.commit(replacement) && !store._commitSelectorUnreadable, "a fresh board's first commit failed");
    NivaloRuntimeCredentials committed;
    require(store.load(committed) && text(committed) == text(replacement) && std::string(store._loadedSlot) == "slotB",
            "a fresh board's first commit is not slot B");
}

// A start's decision on the store as it is now (what begin() does first).
NivaloProvisioningBoot::Start bootOnce()
{
    Store store;
    NivaloDeviceStore deviceState;
    NivaloRuntimeCredentials saved;
    NivaloPendingClaimAttempt attempt;
    require(store.begin(true), "the store did not open");
    NivaloBootOperations<Store> operations = {store, deviceState, saved, attempt, NivaloRuntimeCredentials(), ClaimUrl, false};
    const NivaloProvisioningBoot::Start start = NivaloProvisioningBoot::decide(operations);
    deviceState.end();
    return start;
}

// Issue #82: the selector switch took, but reading it back failed. Read once more, the commit
// succeeds; when it keeps failing, the commit is unconfirmed, not failed: the selector names the new
// slot, so a start that reads it again uses the claimed credentials, never setup as if unclaimed.
void commitReadBack()
{
    const std::string live = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p'));
    const NivaloRuntimeCredentials replacement = credentials<NivaloRuntimeCredentials>(NewId, "later", 'n');
    const State state = {"commit", "B", NULL, live.c_str(), Tombstone, NULL, STATE_OF_ID, NULL, NULL, NULL};

    // Fails once: read again, and committed to slot A.
    prepare(state);
    {
        Store store;
        require(store.begin(true), "the store did not open");
        nvs().failingReadsAfterWrite["nivalo-prov/active"] = 1;
        require(store.commit(replacement), "a selector read-back that failed once was not read again");
        require(!store._commitUnconfirmed && !store._commitSelectorUnreadable, "a confirmed commit reports a failure");
        NivaloRuntimeCredentials loaded;
        require(store.load(loaded) && text(loaded) == text(replacement) && std::string(store._loadedSlot) == "slotA",
                "the commit read back once more is not slot A");
    }

    // Keeps failing, in the middle of a claim (its pending attempt is the recovery marker):
    // unconfirmed; every restart while it still fails stops, with no claim and no setup; once it
    // reads, the start finishes the committed claim instead of exchanging it again (#84 review).
    const std::string pending = pendingText('n');
    const NivaloRuntimeCredentials claimed = credentials<NivaloRuntimeCredentials>(NewId, "office", 'n', true);
    const State claiming = {"claim commit", "B", NULL, live.c_str(), pending.c_str(), NULL, STATE_OF_ID, NULL, NULL, NULL};
    prepare(claiming);
    {
        Store store;
        require(store.begin(true), "the store did not open");
        nvs().failingReadsAfterWrite["nivalo-prov/active"] = 1000;
        require(!store.commit(claimed), "a commit whose selector never read back succeeded");
        require(store._commitUnconfirmed && !store._commitSelectorUnreadable, "the unconfirmed commit is not reported as such");
        require(store._commitFault != NULL && std::string(store._commitFault).find("selector") != std::string::npos,
                "the unconfirmed commit doesn't say the selector didn't read back");
        require(nvs().failingReads["nivalo-prov/active"] == 1000 - static_cast<int>(NivaloCommitReadAttempts),
                "the read-back was not tried a bounded number of times");
        require(store.unreadableClaimRecord() != NULL, "the gate passes while the selector still fails");
    }
    for (int restart = 0; restart < 2; ++restart)
        require(bootOnce() == NivaloProvisioningBoot::STORAGE_FAULT,
                "a restart with the selector still unreadable resumed the claim or opened setup");
    nvs().failingReads.clear();
    {
        Store store;
        require(store.begin(true) && store.unreadableClaimRecord() == NULL, "the gate doesn't pass once the selector reads");
    }
    require(bootOnce() == NivaloProvisioningBoot::CLAIM_FINISHED,
            "once the selector reads, the start doesn't finish the committed claim");

    // The credentials the switched selector names fail to read once: read again, committed.
    prepare(state);
    {
        Store store;
        require(store.begin(true), "the store did not open");
        nvs().failingReadsAfterWrite["nivalo-prov/active"] = 2;
        require(store.commit(replacement) && !store._commitUnconfirmed,
                "a commit whose selector read back on the last attempt was not confirmed");
    }

    // A selector that is there but fails its first read is read again before the commit refuses.
    prepare(state);
    {
        Store store;
        require(store.begin(true), "the store did not open");
        nvs().failingReads["nivalo-prov/active"] = 1;
        require(store.commit(replacement) && !store._commitSelectorUnreadable,
                "a selector whose first read failed was not read again");
        NivaloRuntimeCredentials loaded;
        require(store.load(loaded) && std::string(store._loadedSlot) == "slotA", "that commit is not slot A");
    }
}

// Issue #82 (#84 review): while the board may hold a claim it can't confirm, nothing may treat it
// as unclaimed. NivaloProvisioning asks the guard on each path: the claim exchange, every way into
// setup (the setup button's enterSetupMode(), factoryReset()'s portal, an unclaimed start, a claim
// given up, the portal form), a USB claim and a USB provision. Only a verified erase lifts it.
void claimGuard()
{
    NivaloClaimGuard guard;
    const NivaloClaimGuard::Request all[] = {NivaloClaimGuard::EXCHANGE_CLAIM, NivaloClaimGuard::OPEN_SETUP,
                                             NivaloClaimGuard::USB_CLAIM, NivaloClaimGuard::USB_PROVISION,
                                             NivaloClaimGuard::USB_IDENTIFY};
    for (size_t index = 0U; index < 5U; ++index) require(guard.allows(all[index]), "an idle guard refuses something");

    guard.engage(NivaloClaimGuard::COMMIT_UNCONFIRMED);
    require(!guard.allows(NivaloClaimGuard::OPEN_SETUP), "the setup button opens setup after an unconfirmed first claim");
    require(!guard.allows(NivaloClaimGuard::EXCHANGE_CLAIM) && !guard.allows(NivaloClaimGuard::USB_CLAIM) &&
                !guard.allows(NivaloClaimGuard::USB_PROVISION),
            "a claim or provision can replace a claim that may be committed");
    require(guard.allows(NivaloClaimGuard::USB_IDENTIFY), "USB identification is refused");
    guard.engage(NivaloClaimGuard::RECORD_UNREADABLE);
    require(guard.cause() == NivaloClaimGuard::COMMIT_UNCONFIRMED, "a later cause replaced the first");

    // factoryReset(): a failed or unverified erase keeps it, so setup stays closed; a verified one lifts it.
    guard.erased(false);
    require(guard.engaged() && !guard.allows(NivaloClaimGuard::OPEN_SETUP), "a failed erase lifted the guard");
    guard.erased(true);
    require(!guard.engaged() && guard.allows(NivaloClaimGuard::OPEN_SETUP), "a verified erase didn't lift the guard");
    // On a board nothing held, a failed erase engages it: the identity may have survived (#84 re-check).
    guard.erased(false);
    require(guard.cause() == NivaloClaimGuard::ERASE_UNVERIFIED && !guard.allows(NivaloClaimGuard::OPEN_SETUP) &&
                !guard.allows(NivaloClaimGuard::USB_CLAIM) && guard.allows(NivaloClaimGuard::USB_IDENTIFY),
            "a failed erase on an unguarded board left setup or claims open");
    guard.erased(true);

    // What factoryReset() verifies: every record reads as absent after the erase.
    const std::string live = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p'));
    const std::string pending = pendingText('n');
    const State claimedBoard = {"claimed", "B", live.c_str(), live.c_str(), pending.c_str(), NULL, STATE_OF_ID, NULL, NULL, NULL};
    prepare(claimedBoard);
    {
        Store store;
        require(store.begin(true), "the store did not open");
        require(!store.erased(), "a claimed board reads as erased");
        require(store.clear() && store.erased(), "a cleared store doesn't read as erased");
    }
    prepare(claimedBoard);
    nvs().lookupErrors["nivalo-prov/active"] = ESP_FAIL;
    {
        Store store;
        require(store.begin(true), "the store did not open");
        require(store.clear() && !store.erased(), "an erase that can't be verified reads as erased");
    }
}

// Issue #82 (#84 re-check): the readability gate classifies every claim record before anything
// else a start does. Each record (the selector, both slots, the pending claim's key and the older
// one, the USB stage) as absent, valid, invalid, with its lookup failing or its data read failing,
// on a claimed board with a USB stage left or not: a record that is there but can't be read stops
// the start (STORAGE_FAULT, which holds the claim guard) and nothing is written; an absent, valid or
// invalid one keeps the start's rules, which sameAsMain() checks against main.
void claimRecordGate()
{
    const std::string old = text(credentials<NivaloRuntimeCredentials>(OldId, "office", 'o'));
    const std::string live = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p', true));
    const std::string stage = text(credentials<NivaloRuntimeCredentials>(Id, "new-wifi", 'p'));
    const std::string pending = pendingText('n', "ABCD2345", ClaimUrl);
    const char *keys[] = {"active", "slotA", "slotB", NivaloPendingClaimKey, NivaloOlderPendingClaimKey, "cliStage"};
    const std::string valid[] = {"B", old, live, pending, pending, stage};
    const char *variants[] = {"absent", "valid", "invalid", "lookup fails", "data read fails"};
    size_t cases = 0U;
    for (size_t record = 0U; record < 6U; ++record)
        for (size_t variant = 0U; variant < 5U; ++variant)
            for (int staged = 0; staged < 2; ++staged)
            {
                const bool isStage = std::string(keys[record]) == "cliStage";
                if (isStage && staged == 1) continue;  // the stage is the record varied
                const std::string name = std::string(keys[record]) + " " + variants[variant] + (staged ? ", USB stage left" : "");
                // A claimed board: B selected, both slots, no pending claim (superseded), the stage as asked.
                std::map<std::string, std::string> values;
                values["active"] = "B";
                values["slotA"] = old;
                values["slotB"] = live;
                values[NivaloPendingClaimKey] = Tombstone;
                if (staged) values["cliStage"] = stage;
                if (variant == 0U)
                    values.erase(keys[record]);
                else if (variant == 2U)
                    values[keys[record]] = "garbage";
                else
                    values[keys[record]] = valid[record];

                nvs().reset();
                {
                    NivaloDeviceStore deviceState;
                    require(deviceState.initializeIdentity(Id), "test setup could not initialize the protocol state");
                    deviceState.end();
                }
                nvs_handle_t handle = 0;
                require(nvs_open(Space, NVS_READWRITE, &handle) == ESP_OK, "test setup could not open the namespace");
                for (std::map<std::string, std::string>::const_iterator entry = values.begin(); entry != values.end(); ++entry)
                    require(nvs_set_str(handle, entry->first.c_str(), entry->second.c_str()) == ESP_OK, "test setup write");
                nvs_close(handle);
                const std::string where = std::string(Space) + "/" + keys[record];
                if (variant == 3U) nvs().lookupErrors[where] = ESP_FAIL;
                if (variant == 4U) nvs().unreadable.insert(where);
                const std::map<std::string, std::string> before = snapshot();

                Store store;
                require(store.begin(true), name + ": the store did not open");
                store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
                NivaloDeviceStore deviceState;
                NivaloRuntimeCredentials saved;
                NivaloPendingClaimAttempt attempt;
                NivaloBootOperations<Store> operations = {store, deviceState, saved, attempt, NivaloRuntimeCredentials(), ClaimUrl, false};
                const NivaloProvisioningBoot::Start start = NivaloProvisioningBoot::decide(operations);
                deviceState.end();
                NivaloClaimGuard guard;
                if (NivaloProvisioningBoot::holdsClaimGuard(start)) guard.engage(NivaloClaimGuard::RECORD_UNREADABLE);

                if (variant >= 3U)
                {
                    require(start == NivaloProvisioningBoot::STORAGE_FAULT, name + ": an unreadable record didn't stop the start");
                    require(snapshot() == before, name + ": the start wrote something");
                    require(!guard.allows(NivaloClaimGuard::OPEN_SETUP) && !guard.allows(NivaloClaimGuard::USB_CLAIM) &&
                                !guard.allows(NivaloClaimGuard::USB_PROVISION) && guard.allows(NivaloClaimGuard::USB_IDENTIFY),
                            name + ": the guard doesn't hold the board");
                    const char *named = store.unreadableClaimRecord();
                    require(named != NULL && std::string(named) == keys[record], name + ": the gate doesn't name this record");
                }
                else
                {
                    require(start != NivaloProvisioningBoot::STORAGE_FAULT, name + ": a readable record stopped the start");
                    require(!guard.engaged(), name + ": the guard holds a readable board");
                }
                ++cases;
            }
    require(cases == 6U * 5U * 2U - 5U, "a record, variant or stage case was skipped");
}

// A claimed board (B selected, both slots, no pending claim, the protocol state of its identity), as
// the guarded-entry and gate tests start from; the device's pending keys.
void prepareClaimedBoard()
{
    const std::string old = text(credentials<NivaloRuntimeCredentials>(OldId, "office", 'o'));
    const std::string live = text(credentials<NivaloRuntimeCredentials>(Id, "office", 'p', true));
    const std::string pending = pendingText('n', "ABCD2345", ClaimUrl);
    nvs().reset();
    {
        NivaloDeviceStore deviceState;
        require(deviceState.initializeIdentity(Id), "test setup could not initialize the protocol state");
        deviceState.end();
    }
    nvs_handle_t handle = 0;
    require(nvs_open(Space, NVS_READWRITE, &handle) == ESP_OK, "test setup could not open the namespace");
    const char *keys[] = {"active", "slotA", "slotB", NivaloPendingClaimKey, NivaloOlderPendingClaimKey, "cliStage"};
    const std::string values[] = {"B", old, live, Tombstone, pending, Tombstone};
    for (size_t index = 0U; index < 6U; ++index)
        require(nvs_set_str(handle, keys[index], values[index].c_str()) == ESP_OK, "test setup write");
    nvs_close(handle);
    nvs().calls.clear();
}

// #84 round 3: every guarded entry admits by the gate (NivaloClaimGuard::admit()), not only boot. On a
// board that started cleanly, a record that becomes unreadable makes each guarded request refused,
// with nothing written, the guard engaged and the record named; identification still goes through,
// and every request goes through while every record reads.
void guardedEntries()
{
    const NivaloClaimGuard::Request requests[] = {NivaloClaimGuard::EXCHANGE_CLAIM, NivaloClaimGuard::OPEN_SETUP,
                                                  NivaloClaimGuard::SUBMIT_SETUP, NivaloClaimGuard::USB_CLAIM,
                                                  NivaloClaimGuard::USB_PROVISION, NivaloClaimGuard::USB_SETUP_CODE};
    const char *names[] = {"claim exchange", "setup (startPortal, the button)", "portal form", "USB claim", "USB provision",
                           "USB setup code"};
    const char *keys[] = {"active", "slotA", "slotB", NivaloPendingClaimKey, NivaloOlderPendingClaimKey, "cliStage"};
    for (size_t request = 0U; request < 6U; ++request)
    {
        // Every record reads: admitted, and the guard stays idle.
        prepareClaimedBoard();
        {
            Store store;
            require(store.begin(true), "the store did not open");
            store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
            NivaloClaimGuard guard;
            require(guard.admit(requests[request], store) && !guard.engaged(), std::string(names[request]) + ": refused on a readable board");
        }
        for (size_t record = 0U; record < 6U; ++record)
            for (int failure = 0; failure < 2; ++failure)
            {
                const std::string name = std::string(names[request]) + ", " + keys[record] + (failure ? " data read fails" : " lookup fails");
                prepareClaimedBoard();
                Store store;
                require(store.begin(true), name + ": the store did not open");
                store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
                // The start was clean; the record fails afterwards.
                const std::string where = std::string(Space) + "/" + keys[record];
                if (failure) nvs().unreadable.insert(where);
                else nvs().lookupErrors[where] = ESP_FAIL;
                const std::map<std::string, std::string> before = snapshot();
                NivaloClaimGuard guard;
                require(!guard.admit(requests[request], store), name + ": admitted");
                require(guard.engaged() && guard.cause() == NivaloClaimGuard::RECORD_UNREADABLE, name + ": the guard isn't engaged");
                require(guard.unreadableRecord() != NULL && std::string(guard.unreadableRecord()) == keys[record],
                        name + ": the record isn't named");
                require(snapshot() == before, name + ": something was written");
                require(guard.admit(NivaloClaimGuard::USB_IDENTIFY, store), name + ": identification refused");
                // Once held, it stays held even when the record reads again.
                nvs().unreadable.clear();
                nvs().lookupErrors.clear();
                require(!guard.admit(requests[request], store), name + ": admitted once the record read again");
            }
    }
}

// #84 round 3: a read that fails after the gate passed (the selector, the slot it names, the pending
// claim, and since #87 the USB stage) is STORAGE_FAULT, never taken for no credentials, no claim or
// no stage, and nothing is written.
struct FailAfterGate
{
    NivaloBootOperations<Store> &device;
    const char *key;
    bool claimRecordsReadable()
    {
        const bool readable = device.claimRecordsReadable();
        nvs().unreadable.insert(std::string(Space) + "/" + key);
        return readable;
    }
    NivaloStoreRead loadCliStaged() { return device.loadCliStaged(); }
    bool finishCliStage() { return device.finishCliStage(); }
    NivaloStoreRead loadCredentials() { return device.loadCredentials(); }
    NivaloStoreRead loadPending() { return device.loadPending(); }
    bool protocolStateReady() { return device.protocolStateReady(); }
    bool pendingWasCommitted() { return device.pendingWasCommitted(); }
    bool prepareClaimedState() { return device.prepareClaimedState(); }
    bool clearPending() { return device.clearPending(); }
};

void readFailingAfterTheGate()
{
    const char *keys[] = {"active", "slotB", NivaloPendingClaimKey, "cliStage"};
    for (size_t index = 0U; index < 4U; ++index)
    {
        prepareClaimedBoard();
        Store store;
        require(store.begin(true), "the store did not open");
        store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
        NivaloDeviceStore deviceState;
        NivaloRuntimeCredentials saved;
        NivaloPendingClaimAttempt attempt;
        NivaloBootOperations<Store> operations = {store, deviceState, saved, attempt, NivaloRuntimeCredentials(), ClaimUrl, false};
        FailAfterGate failing = {operations, keys[index]};
        const std::map<std::string, std::string> before = snapshot();
        const NivaloProvisioningBoot::Start start = NivaloProvisioningBoot::decide(failing);
        deviceState.end();
        require(start == NivaloProvisioningBoot::STORAGE_FAULT,
                std::string(keys[index]) + " failing after the gate: the start went on as if it were absent");
        require(snapshot() == before, std::string(keys[index]) + " failing after the gate: the start wrote something");
    }
}

// #84 round 3: the probe restarts once per power-on, then holds; a new power-on may restart once
// again. #87: the RTC record counts only with its check, and every start settles it by the reset.
void probeRestartsOnce()
{
    // RTC memory after a power-on holds anything, a spent record that looks valid included.
    NivaloGuardRestarts restarts = {0xDEADBEEFU, 7U, 0U};
    nivaloGuardRestartsAtBoot(restarts, NivaloGuardReset::POWER_ON);
    require(!nivaloGuardMayRestart(false, restarts), "the probe restarted while a record failed");
    require(nivaloGuardMayRestart(true, restarts), "the probe didn't restart once the records read");
    require(!nivaloGuardMayRestart(true, restarts) && !nivaloGuardMayRestart(true, restarts),
            "the probe restarted a second time in one power-on");

    // The restart it made (a software reset) keeps the count.
    nivaloGuardRestartsAtBoot(restarts, NivaloGuardReset::OTHER);
    require(!nivaloGuardMayRestart(true, restarts), "the probe restarted again after its own restart");

    // Bytes left from before that look like a spent record don't cost a power-on its restart.
    NivaloGuardRestarts leftover;
    nivaloGuardRestartsSet(leftover, 1U);
    nivaloGuardRestartsAtBoot(leftover, NivaloGuardReset::POWER_ON);
    require(nivaloGuardMayRestart(true, leftover), "a power-on with a spent-looking record didn't restart");

    // A brown-out is no power-on: a record that survived carries on, spent or not...
    nivaloGuardRestartsAtBoot(restarts, NivaloGuardReset::BROWNOUT);
    require(!nivaloGuardMayRestart(true, restarts), "a brown-out gave the board another restart");
    NivaloGuardRestarts unspent;
    nivaloGuardRestartsSet(unspent, 0U);
    nivaloGuardRestartsAtBoot(unspent, NivaloGuardReset::BROWNOUT);
    require(nivaloGuardMayRestart(true, unspent), "a brown-out cost the board its restart");

    // ...and one it lost leaves none: the board can't tell whether it restarted already.
    NivaloGuardRestarts damaged = restarts;
    damaged.count = 0U;  // the magic intact, the check no longer the fields'
    nivaloGuardRestartsAtBoot(damaged, NivaloGuardReset::BROWNOUT);
    require(!nivaloGuardMayRestart(true, damaged), "a brown-out that lost the record re-armed the budget");
    NivaloGuardRestarts cleared = {0U, 0U, 0U};
    nivaloGuardRestartsAtBoot(cleared, NivaloGuardReset::BROWNOUT);
    require(!nivaloGuardMayRestart(true, cleared), "a brown-out that cleared the record re-armed the budget");

    // A wake from deep sleep likewise: a sketch that powers RTC memory down mustn't earn a restart per wake.
    NivaloGuardRestarts slept;
    nivaloGuardRestartsSet(slept, 0U);
    nivaloGuardRestartsAtBoot(slept, NivaloGuardReset::DEEP_SLEEP);
    require(nivaloGuardMayRestart(true, slept), "a wake from deep sleep cost the board its restart");
    nivaloGuardRestartsAtBoot(slept, NivaloGuardReset::DEEP_SLEEP);
    require(!nivaloGuardMayRestart(true, slept), "a wake from deep sleep gave the board another restart");
    NivaloGuardRestarts sleptAway = {0U, 0U, 0U};
    nivaloGuardRestartsAtBoot(sleptAway, NivaloGuardReset::DEEP_SLEEP);
    require(!nivaloGuardMayRestart(true, sleptAway), "a wake that lost the record re-armed the budget");

    // Any other reset with a record that doesn't check starts a budget, as before.
    damaged = restarts;
    damaged.count = 0U;
    nivaloGuardRestartsAtBoot(damaged, NivaloGuardReset::OTHER);
    require(nivaloGuardMayRestart(true, damaged), "a software reset with a damaged record didn't restart");

    // A record that doesn't check, without a start settling it, allows nothing.
    NivaloGuardRestarts unsettled = {NivaloGuardRestartsMagic, 0U, 0U};
    require(!nivaloGuardMayRestart(true, unsettled), "an unchecked record allowed a restart");
}

// A record the 4 KiB JSON document can't hold: valid JSON of 220 members, so the parse fails for want
// of memory (ArduinoJson NoMemory, which a failed allocation of the document gives too), not
// because it isn't a record.
std::string tooLargeForTheParser()
{
    std::string json = "{";
    for (int index = 0; index < 220; ++index) json += (index ? ",\"k" : "\"k") + std::to_string(index) + "\":0";
    return json + "}";
}

// #84 final: a parse that runs out of memory on a claimed board (the selected slot, or the pending
// claim) is STORAGE_FAULT, never no credentials or no claim, with nothing written and the cause (out
// of memory) kept for the report.
void parseOutOfMemory()
{
    const std::string large = tooLargeForTheParser();
    require(large.size() < 4000U, "the test record must fit an NVS string");
    // #94: the USB stage too, which recovery would otherwise skip and admission take for none.
    const char *keys[] = {"slotB", NivaloPendingClaimKey, "cliStage"};
    for (size_t index = 0U; index < 3U; ++index)
    {
        prepareClaimedBoard();
        nvs_handle_t handle = 0;
        require(nvs_open(Space, NVS_READWRITE, &handle) == ESP_OK && nvs_set_str(handle, keys[index], large.c_str()) == ESP_OK,
                "test setup write");
        nvs_close(handle);
        const std::map<std::string, std::string> before = snapshot();
        Store store;
        require(store.begin(true), "the store did not open");
        store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
        require(store.unreadableClaimRecord() == NULL, "the gate refused a record that reads");
        if (std::string(keys[index]) == "cliStage")
        {
            require(nivaloAdmitCliStage(store, "production") == NIVALO_CLI_STAGE_UNREADABLE &&
                        nivaloStageAdmissionHoldsGuard(NIVALO_CLI_STAGE_UNREADABLE) && store.readOutOfMemory(),
                    "cliStage: admission took a parse out of memory for no stage");
            require(snapshot() == before, "cliStage: admission wrote something");
        }
        NivaloDeviceStore deviceState;
        NivaloRuntimeCredentials saved;
        NivaloPendingClaimAttempt attempt;
        NivaloBootOperations<Store> operations = {store, deviceState, saved, attempt, NivaloRuntimeCredentials(), ClaimUrl, false};
        const NivaloProvisioningBoot::Start start = NivaloProvisioningBoot::decide(operations);
        deviceState.end();
        require(start == NivaloProvisioningBoot::STORAGE_FAULT && NivaloProvisioningBoot::holdsClaimGuard(start),
                std::string(keys[index]) + ": a parse out of memory went on as if there were no record");
        require(store.readOutOfMemory(), std::string(keys[index]) + ": the cause (out of memory) isn't kept");
        require(snapshot() == before, std::string(keys[index]) + ": the start wrote something");
    }
    // A record that isn't one (damaged) keeps #81's rules: no credentials, not a fault.
    prepareClaimedBoard();
    {
        nvs_handle_t handle = 0;
        require(nvs_open(Space, NVS_READWRITE, &handle) == ESP_OK && nvs_set_str(handle, "slotB", "not json") == ESP_OK, "test setup write");
        nvs_close(handle);
        Store store;
        require(store.begin(true), "the store did not open");
        NivaloRuntimeCredentials loaded;
        require(!store.load(loaded) && !store.loadReadFailed() && store._loadedUnparsed, "a damaged slot isn't handled as before");
    }
}

// #84 final: a refused admit() changes nothing but the guard. Once the guard holds, a request reads
// nothing at all; the first refusal only reads (the gate).
void refusedAdmitChangesNothingButTheGuard()
{
    prepareClaimedBoard();
    Store store;
    require(store.begin(true), "the store did not open");
    store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
    nvs().lookupErrors[std::string(Space) + "/slotA"] = ESP_FAIL;
    const std::map<std::string, std::string> before = snapshot();
    NivaloClaimGuard guard;
    nvs().calls.clear();
    require(!guard.admit(NivaloClaimGuard::USB_CLAIM, store), "admitted with a record unreadable");
    for (size_t index = 0U; index < nvs().calls.size(); ++index)
        require(nvs().calls[index].compare(0U, 6U, "write ") != 0 && nvs().calls[index].compare(0U, 7U, "commit ") != 0,
                "a refused admit wrote: " + nvs().calls[index]);
    nvs().calls.clear();
    require(!guard.admit(NivaloClaimGuard::EXCHANGE_CLAIM, store), "a held guard admitted");
    require(nvs().calls.empty(), "a held guard's refusal touched NVS");
    require(snapshot() == before, "a refused admit changed NVS");
}

// #88: USB identification reports the guard ("guard"): absent while idle, else its cause and, for an
// unreadable record, the record; at most 20 characters, so the identify reply stays within 256 bytes.
void guardDescribed()
{
    char text[24];
    NivaloClaimGuard idle;
    require(idle.describe(text, sizeof(text)) == NULL, "an idle guard is reported");

    const char *records[] = {"active", "slotA", "slotB", NivaloPendingClaimKey, NivaloOlderPendingClaimKey, "cliStage"};
    for (size_t index = 0U; index < 6U; ++index)
    {
        NivaloClaimGuard guard;
        guard.engage(NivaloClaimGuard::RECORD_UNREADABLE, records[index]);
        const char *described = guard.describe(text, sizeof(text));
        require(described != NULL && std::string(described) == std::string("unreadable:") + records[index],
                std::string(records[index]) + ": the unreadable record isn't reported");
        require(strlen(described) <= 20U, std::string(records[index]) + ": the report is too long for the identify reply");
        // A later cause doesn't replace the first, nor its record.
        guard.engage(NivaloClaimGuard::COMMIT_UNCONFIRMED);
        require(std::string(guard.describe(text, sizeof(text))) == std::string("unreadable:") + records[index],
                "a later cause replaced the reported one");
    }
    // The boot found a record unreadable but the re-probe read them all: a plain "unreadable" (#89 review), never the
    // log's diagnostic text.
    {
        NivaloClaimGuard guard;
        guard.engage(NivaloClaimGuard::RECORD_UNREADABLE, NULL);
        const char *described = guard.describe(text, sizeof(text));
        require(described != NULL && std::string(described) == "unreadable", "an unnamed unreadable record isn't a plain unreadable");
    }
    const NivaloClaimGuard::Cause causes[] = {NivaloClaimGuard::COMMIT_UNCONFIRMED, NivaloClaimGuard::ERASE_UNVERIFIED,
                                              NivaloClaimGuard::STAGE_UNDISCARDED};
    const char *names[] = {"unconfirmed", "erase-unverified", "stage-undiscarded"};
    for (size_t index = 0U; index < 3U; ++index)
    {
        NivaloClaimGuard guard;
        guard.engage(causes[index]);
        const char *described = guard.describe(text, sizeof(text));
        require(described != NULL && std::string(described) == names[index], std::string(names[index]) + ": not reported");
    }
    // The gate's record is reported too.
    prepareClaimedBoard();
    Store store;
    require(store.begin(true), "the store did not open");
    store.usePendingClaimKeys(NivaloPendingClaimKey, NivaloOlderPendingClaimKey);
    nvs().lookupErrors[std::string(Space) + "/slotB"] = ESP_FAIL;
    NivaloClaimGuard admitted;
    require(!admitted.admit(NivaloClaimGuard::USB_CLAIM, store), "admitted with a record unreadable");
    require(std::string(admitted.describe(text, sizeof(text))) == "unreadable:slotB", "the gate's record isn't reported");
}

int main()
{
    guardDescribed();
    sameAsMain();
    secondCallSameAsMain();
    claimRecordGate();
    guardedEntries();
    readFailingAfterTheGate();
    probeRestartsOnce();
    parseOutOfMemory();
    refusedAdmitChangesNothingButTheGuard();
    commitWithAnUnreadableSelector();
    commitReadBack();
    claimGuard();
    foreignCliStage();
    setupCodeSameAsMain();
    consoleUrls();
    pendingClaimService();
    claimUrlOutOfMemory();
    usbProvisioningActiveWritten();
    manualProvisionFields();
    std::cout << "provisioning store: same as main on every state\n";
    return 0;
}

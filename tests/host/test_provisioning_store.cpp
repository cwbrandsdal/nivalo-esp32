// The provisioning store against the code it replaces. Every boot state a board can reach (and the
// damaged and unreadable ones) runs through the device code (the quiet reads of NivaloNvsProbe and
// NivaloQuietPreferences, NivaloCredentialSlots, NivaloProvisioningBoot) and through nivalo-esp32
// main at 15a7fbd, copied below as the oracle, on the same NVS stand-in and a model of
// Arduino-ESP32 2.0.17 Preferences. Both must give the same credentials, the same stage, the same
// boot path, the same commit result and the same bytes and writes in NVS afterwards; the device code
// must only drop the error log for keys that are absent. Also: console URLs and MQTT hosts.

#include <nvs.h>

#include "NivaloCredentialSlots.h"
#include "NivaloNvsProbe.h"
#include "NivaloProvisioningBoot.h"
#include "NivaloUrlHost.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace
{
const char Space[] = "nivalo-prov";
const char Factory[] = "nivalo-fact";
const char Tombstone[] = "superseded";
const char OldIdentity[] = "{\"deviceId\":\"11111111-1111-4111-8111-111111111111\"}";
const char Identity[] = "{\"deviceId\":\"22222222-2222-4222-8222-222222222222\"}";
const char RotatedIdentity[] = "{\"deviceId\":\"22222222-2222-4222-8222-222222222222\",\"wifiSsid\":\"new\"}";
const char NewIdentity[] = "{\"deviceId\":\"33333333-3333-4333-8333-333333333333\"}";
const char PendingForIdentity[] = "{\"claimFor\":{\"deviceId\":\"22222222-2222-4222-8222-222222222222\"}}";
const char PendingForNew[] = "{\"claimFor\":{\"deviceId\":\"33333333-3333-4333-8333-333333333333\"}}";

FakeNvs &nvs() { return FakeNvs::instance(); }

void require(bool condition, const std::string &message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

// The credential and pending parsers: a record is a JSON object (both sides use these).
bool parse(const std::string &text) { return !text.empty() && text[0] == '{'; }
// Whether the pending claim is the one the saved credentials came from (pendingIdentityWasCommitted).
bool committedFrom(const std::string &credentials, const std::string &pending)
{
    return !credentials.empty() && pending.find(credentials) != std::string::npos;
}

// Preferences of Arduino-ESP32 2.0.17 (libraries/Preferences/src/Preferences.cpp) as the store uses
// it, on the NVS stand-in; errors counts its log_e() calls.
class PreferencesModel
{
public:
    ~PreferencesModel() { end(); }
    bool begin(const char *space, bool readOnly)
    {
        if (_started) return false;
        _started = nvs_open(space, readOnly ? NVS_READONLY : NVS_READWRITE, &_handle) == ESP_OK;
        if (!_started) errors++;
        return _started;
    }
    void end()
    {
        if (_started) nvs_close(_handle);
        _started = false;
    }
    std::string getString(const char *key, const char *fallback)
    {
        if (!_started || key == NULL) return fallback;
        size_t length = 0U;
        if (nvs_get_str(_handle, key, NULL, &length) != ESP_OK)
        {
            errors++;
            return fallback;
        }
        std::vector<char> buffer(length > 0U ? length : 1U, '\0');
        if (nvs_get_str(_handle, key, buffer.data(), &length) != ESP_OK)
        {
            errors++;
            return fallback;
        }
        return std::string(buffer.data());
    }
    size_t getString(const char *key, char *value, size_t maxLength)
    {
        size_t length = 0U;
        if (!_started || key == NULL || value == NULL) return 0U;
        if (nvs_get_str(_handle, key, NULL, &length) != ESP_OK)
        {
            errors++;
            return 0U;
        }
        if (length > maxLength)
        {
            errors++;
            return 0U;
        }
        if (nvs_get_str(_handle, key, value, &length) != ESP_OK)
        {
            errors++;
            return 0U;
        }
        return length;
    }
    size_t putString(const char *key, const char *value)
    {
        if (!_started || key == NULL || value == NULL) return 0U;
        if (nvs_set_str(_handle, key, value) != ESP_OK || nvs_commit(_handle) != ESP_OK)
        {
            errors++;
            return 0U;
        }
        return strlen(value);
    }
    size_t putString(const char *key, const std::string &value) { return putString(key, value.c_str()); }

    int errors = 0;

private:
    nvs_handle_t _handle = 0;
    bool _started = false;
};

// main's NivaloProvisioningStore::loadPending() with its readNvsString() (unchanged by the device
// code, so both sides use it).
NivaloStoreRead loadPending(std::string *encoded)
{
    encoded->clear();
    nvs_handle_t handle = 0;
    const esp_err_t opened = nvs_open(Space, NVS_READONLY, &handle);
    if (opened != ESP_OK) return opened == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
    size_t length = 0U;
    const esp_err_t lookup = nvs_get_str(handle, "pending", NULL, &length);
    NivaloStoreRead result = lookup == ESP_ERR_NVS_NOT_FOUND ? NIVALO_STORE_MISSING : NIVALO_STORE_UNREADABLE;
    if (lookup == ESP_OK && length > 0U)
    {
        std::vector<char> buffer(length, '\0');
        size_t read = length;
        if (nvs_get_str(handle, "pending", buffer.data(), &read) == ESP_OK && read == length && buffer[length - 1U] == '\0')
        {
            *encoded = buffer.data();
            result = encoded->size() == length - 1U ? NIVALO_STORE_OK : NIVALO_STORE_UNREADABLE;
        }
    }
    nvs_close(handle);
    if (result != NIVALO_STORE_OK) return result;
    if (*encoded == Tombstone) return NIVALO_STORE_MISSING;
    return parse(*encoded) ? NIVALO_STORE_OK : NIVALO_STORE_CORRUPT;
}

// --- The oracle: nivalo-esp32 main at 15a7fbd, src/NivaloProvisioning.cpp ----------------------

namespace oracle
{
bool load(PreferencesModel &preferences, std::string *credentials)
{
    std::string active = preferences.getString("active", "A");
    std::string value = preferences.getString(active == "B" ? "slotB" : "slotA", "");
    *credentials = value;
    return value.length() > 0U && parse(value);
}

bool commit(PreferencesModel &preferences, const std::string &encoded)
{
    std::string current = preferences.getString("active", "A");
    const char *next = current == "A" ? "B" : "A";
    const char *key = next[0] == 'B' ? "slotB" : "slotA";
    if (preferences.putString(key, encoded) != encoded.length() || preferences.getString(key, "") != encoded)
        return false;
    if (preferences.putString("active", next) != 1U || preferences.getString("active", "") != next)
        return false;
    std::string committed;
    return load(preferences, &committed) && committed == encoded;
}

bool loadCliStaged(PreferencesModel &preferences, std::string *stage)
{
    *stage = preferences.getString("cliStage", Tombstone);
    return parse(*stage);
}

bool loadSetupCode(char code[17], int *errors)
{
    PreferencesModel factory;
    if (!factory.begin(Factory, true))
    {
        *errors += factory.errors;
        return false;
    }
    const size_t length = factory.getString("setupCode", code, 17U);
    factory.end();
    *errors += factory.errors;
    return length == 17U && strlen(code) == 16U;
}

// begin() after the stage, with the outcome named as NivaloProvisioningBoot names it.
template <typename Operations>
NivaloProvisioningBoot::Start begin(Operations &operations)
{
    bool hasCredentials = operations.loadCredentials();
    const NivaloStoreRead pendingRead = operations.loadPending();
    const bool hasPendingAttempt = pendingRead == NIVALO_STORE_OK;
    if (pendingRead == NIVALO_STORE_UNREADABLE || pendingRead == NIVALO_STORE_CORRUPT)
    {
        if (!hasCredentials || !operations.protocolStateReady()) return NivaloProvisioningBoot::PENDING_UNREADABLE;
        return NivaloProvisioningBoot::SAVED_CREDENTIALS;
    }
    if (hasCredentials && hasPendingAttempt && operations.pendingWasCommitted())
    {
        if (!operations.prepareClaimedState() || !operations.clearPending())
            return NivaloProvisioningBoot::CLAIM_CLEANUP_FAILED;
        return NivaloProvisioningBoot::CLAIM_FINISHED;
    }
    else if (hasPendingAttempt)
        return NivaloProvisioningBoot::RESUME_CLAIM;
    else if (hasCredentials)
        return NivaloProvisioningBoot::SAVED_CREDENTIALS;
    else
        return NivaloProvisioningBoot::UNCLAIMED;
}
} // namespace oracle

// --- The device code -----------------------------------------------------------------------------

typedef NivaloQuietPreferences<PreferencesModel, std::string> QuietPreferences;

// NivaloProvisioningStore::load(), commit() and loadCliStaged() and NivaloProvisioning::
// loadSetupCode() are these few lines around the code under test on the device.
namespace device
{
bool load(QuietPreferences &preferences, std::string *credentials)
{
    std::string value;
    const bool loaded = NivaloCredentialSlots::load(preferences, &value) && parse(value);
    *credentials = value;
    return loaded;
}

bool commit(QuietPreferences &preferences, const std::string &encoded)
{
    if (!NivaloCredentialSlots::commit(preferences, encoded)) return false;
    std::string committed;
    return load(preferences, &committed) && committed == encoded;
}

bool loadCliStaged(QuietPreferences &preferences, std::string *stage)
{
    *stage = preferences.getString("cliStage", Tombstone);
    return parse(*stage);
}

bool loadSetupCode(char code[17], int *errors)
{
    if (nivaloNvsAbsent(Factory, "setupCode")) return false;
    return oracle::loadSetupCode(code, errors);
}
} // namespace device

// Both sides' boot operations: the credential read differs, the rest is shared.
template <typename Load>
struct BootOperations
{
    Load load;
    PreferencesModel &preferences;
    bool protocolReady;
    std::string credentials;
    std::string pending;
    int calls;

    BootOperations(Load source, PreferencesModel &store, bool ready)
        : load(source), preferences(store), protocolReady(ready), calls(0)
    {
    }
    bool loadCredentials()
    {
        calls++;
        return load(&credentials);
    }
    NivaloStoreRead loadPending()
    {
        calls++;
        return ::loadPending(&pending);
    }
    bool protocolStateReady()
    {
        calls++;
        return protocolReady;
    }
    bool pendingWasCommitted()
    {
        calls++;
        return committedFrom(credentials, pending);
    }
    bool prepareClaimedState()
    {
        calls++;
        return true;
    }
    // main's clearPending().
    bool clearPending()
    {
        calls++;
        return preferences.putString("pending", Tombstone) == strlen(Tombstone) &&
               preferences.getString("pending", "") == Tombstone;
    }
};

struct State
{
    const char *name;
    const char *active;
    const char *slotA;
    const char *slotB;
    const char *pending;
    const char *stage;
    // "nivalo-prov/<key>" faults: the lookup fails, the data read fails, the write fails.
    const char *lookupFails;
    const char *readFails;
    const char *writeFails;
    bool protocolReady;
};

struct Outcome
{
    bool stageLoaded = false;
    std::string stage;
    NivaloProvisioningBoot::Start start = NivaloProvisioningBoot::UNCLAIMED;
    int bootCalls = 0;
    bool loaded = false;
    std::string credentials;
    bool committed = false;
    std::map<std::string, std::vector<uint8_t> > storage;
    std::vector<std::string> writes;
    int errors = 0;
};

void prepare(const State &state)
{
    nvs().reset();
    nvs_handle_t handle = 0;
    require(nvs_open(Space, NVS_READWRITE, &handle) == ESP_OK, "test setup could not open the namespace");
    const char *keys[] = {"active", "slotA", "slotB", "pending", "cliStage"};
    const char *values[] = {state.active, state.slotA, state.slotB, state.pending, state.stage};
    for (size_t index = 0U; index < 5U; ++index)
        if (values[index] != NULL) require(nvs_set_str(handle, keys[index], values[index]) == ESP_OK, "test setup write");
    nvs_close(handle);
    nvs().writes.clear();
    if (state.lookupFails != NULL) nvs().lookupErrors[std::string(Space) + "/" + state.lookupFails] = ESP_FAIL;
    if (state.readFails != NULL) nvs().unreadable.insert(std::string(Space) + "/" + state.readFails);
    if (state.writeFails != NULL) nvs().writeErrors[std::string(Space) + "/" + state.writeFails] = ESP_FAIL;
}

void capture(Outcome &outcome, int errors)
{
    for (std::map<std::string, FakeNvs::Entry>::const_iterator entry = nvs().entries.begin(); entry != nvs().entries.end();
         ++entry)
        outcome.storage[entry->first] = entry->second.bytes;
    outcome.writes = nvs().writes;
    outcome.errors = errors;
}

// The store's sequence in NivaloProvisioning::begin(): the stage, the boot decision, then (as a
// claim, a Wi-Fi change or USB provisioning would) one commit.
Outcome runOracle(const State &state)
{
    prepare(state);
    Outcome outcome;
    PreferencesModel preferences;
    require(preferences.begin(Space, false), "oracle store did not open");
    outcome.stageLoaded = oracle::loadCliStaged(preferences, &outcome.stage);
    struct Load
    {
        PreferencesModel *preferences;
        bool operator()(std::string *credentials) { return oracle::load(*preferences, credentials); }
    } load = {&preferences};
    BootOperations<Load> boot(load, preferences, state.protocolReady);
    outcome.start = oracle::begin(boot);
    outcome.bootCalls = boot.calls;
    outcome.loaded = oracle::load(preferences, &outcome.credentials);
    outcome.committed = oracle::commit(preferences, NewIdentity);
    capture(outcome, preferences.errors);
    return outcome;
}

Outcome runDevice(const State &state)
{
    prepare(state);
    Outcome outcome;
    PreferencesModel preferences;
    require(preferences.begin(Space, false), "device store did not open");
    NivaloNvsProbe probe;
    require(probe.open(Space), "probe did not open");
    QuietPreferences quiet = {preferences, probe};
    outcome.stageLoaded = device::loadCliStaged(quiet, &outcome.stage);
    struct Load
    {
        QuietPreferences *preferences;
        bool operator()(std::string *credentials) { return device::load(*preferences, credentials); }
    } load = {&quiet};
    BootOperations<Load> boot(load, preferences, state.protocolReady);
    outcome.start = NivaloProvisioningBoot::decide(boot);
    outcome.bootCalls = boot.calls;
    outcome.loaded = device::load(quiet, &outcome.credentials);
    outcome.committed = device::commit(quiet, NewIdentity);
    capture(outcome, preferences.errors);
    return outcome;
}

void sameAsMain()
{
    const State states[] = {
        // name, active, slotA, slotB, pending, stage, lookup fails, read fails, write fails, protocol ready
        {"fresh or factory reset", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, true},
        {"first claim interrupted before a slot was durable", NULL, NULL, NULL, PendingForNew, NULL, NULL, NULL, NULL, true},
        {"first commit interrupted after slot B", NULL, NULL, Identity, PendingForIdentity, NULL, NULL, NULL, NULL, true},
        {"claimed, slot B selected", "B", OldIdentity, Identity, Tombstone, NULL, NULL, NULL, NULL, true},
        {"claimed, committed claim not cleaned up", "B", OldIdentity, Identity, PendingForIdentity, NULL, NULL, NULL, NULL, true},
        {"rotation interrupted before the selector switch", "B", RotatedIdentity, Identity, Tombstone, NULL, NULL, NULL, NULL, true},
        {"rotation finished", "A", RotatedIdentity, Identity, Tombstone, NULL, NULL, NULL, NULL, true},
        {"no selector, only slot A", NULL, OldIdentity, NULL, NULL, NULL, NULL, NULL, NULL, true},
        {"no selector, both slots", NULL, RotatedIdentity, Identity, Tombstone, NULL, NULL, NULL, NULL, true},
        {"no selector, slot A damaged", NULL, "not json", Identity, NULL, NULL, NULL, NULL, NULL, true},
        {"no selector, slot A unreadable", NULL, OldIdentity, Identity, NULL, NULL, NULL, "slotA", NULL, true},
        {"no selector, slot A lookup fails", NULL, OldIdentity, Identity, NULL, NULL, "slotA", NULL, NULL, true},
        {"selector C", "C", OldIdentity, Identity, NULL, NULL, NULL, NULL, NULL, true},
        {"selector AB", "AB", OldIdentity, Identity, NULL, NULL, NULL, NULL, NULL, true},
        {"selector empty", "", OldIdentity, Identity, NULL, NULL, NULL, NULL, NULL, true},
        {"selector unreadable", "B", OldIdentity, Identity, NULL, NULL, NULL, "active", NULL, true},
        {"selector lookup fails", "B", OldIdentity, Identity, NULL, NULL, "active", NULL, NULL, true},
        {"selected slot missing", "B", OldIdentity, NULL, NULL, NULL, NULL, NULL, NULL, true},
        {"selected slot damaged", "B", OldIdentity, "not json", NULL, NULL, NULL, NULL, NULL, true},
        {"selected slot empty", "B", OldIdentity, "", NULL, NULL, NULL, NULL, NULL, true},
        {"selected slot unreadable", "B", OldIdentity, Identity, NULL, NULL, NULL, "slotB", NULL, true},
        {"selected slot lookup fails", "B", OldIdentity, Identity, NULL, NULL, "slotB", NULL, NULL, true},
        {"USB provisioning stage to finish", "B", OldIdentity, Identity, Tombstone, RotatedIdentity, NULL, NULL, NULL, true},
        {"USB provisioning stage finished", "B", OldIdentity, Identity, Tombstone, Tombstone, NULL, NULL, NULL, true},
        {"USB provisioning stage damaged", "B", OldIdentity, Identity, Tombstone, "not json", NULL, NULL, NULL, true},
        {"USB provisioning stage unreadable", "B", OldIdentity, Identity, Tombstone, Identity, NULL, "cliStage", NULL, true},
        {"pending unreadable, protocol state ready", "B", OldIdentity, Identity, PendingForIdentity, NULL, NULL, "pending", NULL, true},
        {"pending unreadable, protocol state not ready", "B", OldIdentity, Identity, PendingForIdentity, NULL, NULL, "pending", NULL, false},
        {"pending unreadable, no credentials", NULL, NULL, NULL, PendingForNew, NULL, NULL, "pending", NULL, true},
        {"pending damaged", "B", OldIdentity, Identity, "garbage", NULL, NULL, NULL, NULL, true},
        {"commit: slot write fails", "B", OldIdentity, Identity, Tombstone, NULL, NULL, NULL, "slotA", true},
        {"commit: selector write fails", "B", OldIdentity, Identity, Tombstone, NULL, NULL, NULL, "active", true},
        {"first commit: slot B write fails", NULL, NULL, NULL, PendingForNew, NULL, NULL, NULL, "slotB", true},
        {"first commit: selector write fails", NULL, NULL, NULL, PendingForNew, NULL, NULL, NULL, "active", true},
    };
    for (size_t index = 0U; index < sizeof(states) / sizeof(states[0]); ++index)
    {
        const State &state = states[index];
        const std::string name = state.name;
        const Outcome expected = runOracle(state);
        const Outcome actual = runDevice(state);
        require(actual.stageLoaded == expected.stageLoaded && actual.stage == expected.stage, name + ": USB stage differs");
        require(actual.start == expected.start && actual.bootCalls == expected.bootCalls, name + ": boot path differs");
        require(actual.loaded == expected.loaded && actual.credentials == expected.credentials,
                name + ": saved credentials differ");
        require(actual.committed == expected.committed, name + ": commit result differs");
        require(actual.storage == expected.storage && actual.writes == expected.writes, name + ": NVS differs after commit");
        // Quieter, never louder: no log for an absent key, and a real error in a key read or written
        // through Preferences still logged (the pending claim was always read natively, unlogged).
        require(actual.errors <= expected.errors, name + ": more errors logged");
        const bool preferencesFault = (state.lookupFails != NULL && strcmp(state.lookupFails, "pending") != 0) ||
                                      (state.readFails != NULL && strcmp(state.readFails, "pending") != 0) ||
                                      state.writeFails != NULL;
        if (!preferencesFault) require(actual.errors == 0, name + ": an absent key was logged");
        if (preferencesFault) require(actual.errors > 0, name + ": a real error was not logged");
    }
    // The fresh board is where main logged its "NOT_FOUND" errors.
    require(runOracle(states[0]).errors > 0, "the oracle does not log absent keys");
}

void setupCodeSameAsMain()
{
    struct Case
    {
        const char *name;
        bool space;
        const char *code;
        bool lookupFails;
        bool readFails;
    } cases[] = {
        {"namespace absent", false, NULL, false, false},
        {"code absent", true, NULL, false, false},
        {"code stored", true, "ABCDEFGHJKMNPQRS", false, false},
        {"code too short", true, "ABCDEFGHJKMNPQR", false, false},
        {"code too long", true, "ABCDEFGHJKMNPQRST", false, false},
        {"code lookup fails", true, "ABCDEFGHJKMNPQRS", true, false},
        {"code read fails", true, "ABCDEFGHJKMNPQRS", false, true},
    };
    for (size_t index = 0U; index < sizeof(cases) / sizeof(cases[0]); ++index)
    {
        const Case &item = cases[index];
        const std::string name = std::string("setup code, ") + item.name;
        bool results[2] = {false, false};
        int errors[2] = {0, 0};
        std::string codes[2];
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
            if (item.lookupFails) nvs().lookupErrors["nivalo-fact/setupCode"] = ESP_FAIL;
            if (item.readFails) nvs().unreadable.insert("nivalo-fact/setupCode");
            char code[17] = {0};
            results[side] = side == 0 ? oracle::loadSetupCode(code, &errors[side]) : device::loadSetupCode(code, &errors[side]);
            codes[side] = results[side] ? code : "";
        }
        require(results[0] == results[1] && codes[0] == codes[1], name + ": differs from main");
        require(errors[1] <= errors[0], name + ": more errors logged");
        if (item.code == NULL) require(errors[1] == 0, name + ": an absent code was logged");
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
}
} // namespace

int main()
{
    sameAsMain();
    setupCodeSameAsMain();
    consoleUrls();
    std::cout << "provisioning store: same as main on every state\n";
    return 0;
}

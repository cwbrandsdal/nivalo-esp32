// The provisioning store's records on a map-backed native NVS API: what a unit decides at boot and
// in a credential commit when a record cannot be read. The decision is NivaloProvisioningBoot (as
// NivaloProvisioning::begin() runs it) over the real NivaloProvisioningRecords reads.
//
// A claimed unit (slot B active) whose selector or active slot cannot be read, or reads damaged,
// must never look unclaimed (which admits a replacement claim) and must never have its active slot
// written; a commit is refused before it writes when the selector does not read. Absent and
// superseded optional records read as MISSING without an error, a read never writes, and a record
// that failed to read is still there for a later boot. Console URLs keep only their host.

#include <nvs.h>

#include "NivaloNvsText.h"
#include "NivaloProvisioningBoot.h"
#include "NivaloProvisioningRecords.h"
#include "NivaloUrlHost.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <string>

namespace
{
const char Space[] = "nivalo-prov";
const char Factory[] = "nivalo-fact";
const char Tombstone[] = "superseded";
const char OldIdentity[] = "{\"deviceId\":\"11111111-1111-4111-8111-111111111111\"}";
const char Identity[] = "{\"deviceId\":\"22222222-2222-4222-8222-222222222222\"}";
const char NewIdentity[] = "{\"deviceId\":\"33333333-3333-4333-8333-333333333333\"}";
const char Pending[] = "{\"wifiSsid\":\"lab\",\"claimCode\":\"ABCD2345\"}";

FakeNvs &nvs() { return FakeNvs::instance(); }

void require(bool condition, const char *message)
{
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

void store(const char *space, const char *key, const char *value)
{
    nvs_handle_t handle = 0;
    require(nvs_open(space, NVS_READWRITE, &handle) == ESP_OK && nvs_set_str(handle, key, value) == ESP_OK,
            "test setup could not store a value");
    nvs_close(handle);
}

// A namespace that exists (Preferences opened it for writing) with no keys yet.
void createNamespace(const char *space)
{
    nvs_handle_t handle = 0;
    require(nvs_open(space, NVS_READWRITE, &handle) == ESP_OK, "test setup could not open a namespace");
    nvs_close(handle);
}

std::string stored(const char *key)
{
    const std::map<std::string, FakeNvs::Entry>::const_iterator entry = nvs().entries.find(std::string(Space) + "/" + key);
    if (entry == nvs().entries.end() || entry->second.bytes.empty()) return std::string();
    return std::string(entry->second.bytes.begin(), entry->second.bytes.end() - 1);
}

struct Parsed
{
    int calls = 0;
    std::string text;
};

// The store's records are JSON objects.
bool parse(const char *text, size_t length, void *context)
{
    Parsed &parsed = *static_cast<Parsed *>(context);
    parsed.calls++;
    parsed.text.assign(text, length);
    return length > 0U && text[0] == '{';
}

// The same judgement as a complete identity (NivaloProvisioningStore parses the credentials).
bool validIdentity(const char *text, size_t length) { return length > 0U && text[0] == '{'; }

bool keep(const char *text, size_t length, void *context)
{
    static_cast<std::string *>(context)->assign(text, length);
    return true;
}

bool outOfMemory(const char *, size_t, void *) { return false; }

typedef std::map<std::string, FakeNvs::Entry> Storage;

bool same(const Storage &left, const Storage &right)
{
    if (left.size() != right.size()) return false;
    for (Storage::const_iterator a = left.begin(), b = right.begin(); a != left.end(); ++a, ++b)
    {
        if (a->first != b->first || a->second.isBlob != b->second.isBlob || a->second.isText != b->second.isText ||
            a->second.number != b->second.number || a->second.bytes != b->second.bytes)
            return false;
    }
    return true;
}

// A claimed unit: its second commit made slot B active; slot A holds the identity before it.
void claimedWithSlotBActive()
{
    nvs().reset();
    createNamespace(Space);
    store(Space, "slotA", OldIdentity);
    store(Space, "slotB", Identity);
    store(Space, "active", "B");
    store(Space, "pending", Tombstone);
}

// NivaloProvisioning::begin()'s operations over the real record reads; the protocol state and the
// claim-commit match are fixed by the test.
struct Boot
{
    NivaloProvisioningRecords &records;
    Parsed credentials;
    Parsed pending;
    NivaloStoreRead credentialRead = NIVALO_STORE_UNREADABLE;
    int pendingReads = 0;
    int prepares = 0;
    int clears = 0;
    bool protocolReady = true;
    bool committed = false;

    explicit Boot(NivaloProvisioningRecords &source) : records(source) {}
    NivaloStoreRead loadCredentials()
    {
        credentialRead = records.loadActive(parse, &credentials);
        return credentialRead;
    }
    NivaloStoreRead loadPending()
    {
        pendingReads++;
        return records.loadRecord("pending", Tombstone, parse, &pending);
    }
    bool protocolStateReady() { return protocolReady; }
    bool pendingWasCommitted() { return committed; }
    bool prepareClaimedState()
    {
        prepares++;
        return true;
    }
    bool clearPending()
    {
        clears++;
        return true;
    }
};

// A read failure (or damage) of the saved identity at boot: storage unavailable. Not unclaimed,
// no claim admitted, the pending record not even read, no slot taken for the active one, nothing
// written.
void requireUnavailable(Boot &boot, NivaloProvisioningBoot::Start start, const Storage &before, const char *message)
{
    require(start == NivaloProvisioningBoot::STORAGE_UNAVAILABLE, message);
    require(!NivaloProvisioningBoot::admitsFactoryClaim(boot.credentialRead), "a claim is admitted");
    require(boot.pendingReads == 0 && boot.prepares == 0 && boot.clears == 0, "boot went on past the identity");
    require(boot.credentials.text != OldIdentity, "slot A was read as the active identity");
    require(same(nvs().entries, before), "a boot read changed NVS");
}

void bootWithSlotBActive()
{
    {
        claimedWithSlotBActive();
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        Boot boot(records);
        require(NivaloProvisioningBoot::decide(boot) == NivaloProvisioningBoot::SAVED_CREDENTIALS &&
                    boot.credentials.text == Identity,
                "slot B not read as the saved identity");
        require(!NivaloProvisioningBoot::admitsFactoryClaim(boot.credentialRead), "a claimed unit admits a claim");
    }

    struct Failure
    {
        const char *key;
        bool lookup;
        const char *message;
    } failures[] = {
        {"nivalo-prov/active", true, "selector lookup failure"},
        {"nivalo-prov/active", false, "selector read failure"},
        {"nivalo-prov/slotB", true, "active slot lookup failure"},
        {"nivalo-prov/slotB", false, "active slot read failure"},
    };
    for (size_t index = 0U; index < sizeof(failures) / sizeof(failures[0]); ++index)
    {
        claimedWithSlotBActive();
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        if (failures[index].lookup)
            nvs().lookupErrors[failures[index].key] = ESP_FAIL;
        else
            nvs().unreadable.insert(failures[index].key);
        const Storage before = nvs().entries;
        Boot boot(records);
        requireUnavailable(boot, NivaloProvisioningBoot::decide(boot), before, failures[index].message);

        // Once the storage reads again, the same identity carries on.
        nvs().lookupErrors.clear();
        nvs().unreadable.clear();
        Boot later(records);
        require(NivaloProvisioningBoot::decide(later) == NivaloProvisioningBoot::SAVED_CREDENTIALS &&
                    later.credentials.text == Identity,
                "identity not recovered after a failed read");
    }

    // Damage: a selector this firmware never writes, and the slot it names gone or unparsable.
    const char *selectors[] = {"C", "AB", ""};
    for (size_t index = 0U; index < sizeof(selectors) / sizeof(selectors[0]); ++index)
    {
        claimedWithSlotBActive();
        store(Space, "active", selectors[index]);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        const Storage before = nvs().entries;
        Boot boot(records);
        requireUnavailable(boot, NivaloProvisioningBoot::decide(boot), before, "damaged selector");
    }
    {
        claimedWithSlotBActive();
        nvs().entries.erase("nivalo-prov/slotB");
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        const Storage before = nvs().entries;
        Boot boot(records);
        requireUnavailable(boot, NivaloProvisioningBoot::decide(boot), before, "missing active slot read as unclaimed");
    }
    {
        claimedWithSlotBActive();
        store(Space, "slotB", "not json");
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        const Storage before = nvs().entries;
        Boot boot(records);
        requireUnavailable(boot, NivaloProvisioningBoot::decide(boot), before, "damaged active slot");
    }

    // The inactive slot failing changes nothing: B is read.
    {
        claimedWithSlotBActive();
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        nvs().lookupErrors["nivalo-prov/slotA"] = ESP_FAIL;
        Boot boot(records);
        require(NivaloProvisioningBoot::decide(boot) == NivaloProvisioningBoot::SAVED_CREDENTIALS &&
                    boot.credentials.text == Identity,
                "inactive slot failure changed the boot");
    }
}

void bootOfUnclaimedUnits()
{
    {
        nvs().reset();
        createNamespace(Space);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        Boot boot(records);
        require(NivaloProvisioningBoot::decide(boot) == NivaloProvisioningBoot::UNCLAIMED &&
                    NivaloProvisioningBoot::admitsFactoryClaim(boot.credentialRead),
                "an erased unit is not unclaimed");
        require(nvs().writes.empty(), "a boot read wrote to NVS");
    }
    {
        nvs().reset();
        store(Space, "pending", Pending);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        Boot boot(records);
        require(NivaloProvisioningBoot::decide(boot) == NivaloProvisioningBoot::RESUME_CLAIM && boot.pending.text == Pending,
                "a pending first claim is not resumed");
    }
    {
        // A pending record that cannot be read, on a unit without credentials, waits for a restart.
        nvs().reset();
        store(Space, "pending", Pending);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        nvs().unreadable.insert("nivalo-prov/pending");
        Boot boot(records);
        require(NivaloProvisioningBoot::decide(boot) == NivaloProvisioningBoot::PENDING_UNREADABLE,
                "an unreadable pending claim was taken as absent");
    }
    {
        // No selector yet (a first commit interrupted before it, or a unit from before slot B was
        // first): slot A, as before.
        nvs().reset();
        store(Space, "slotA", OldIdentity);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        Boot boot(records);
        require(NivaloProvisioningBoot::decide(boot) == NivaloProvisioningBoot::SAVED_CREDENTIALS &&
                    boot.credentials.text == OldIdentity,
                "slot A without a selector not read");
    }
}

void commitWithSlotBActive()
{
    {
        claimedWithSlotBActive();
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        require(records.commit(NewIdentity) == NIVALO_SLOT_COMMITTED && stored("active") == "A" &&
                    stored("slotA") == NewIdentity && stored("slotB") == Identity,
                "commit did not write the inactive slot and switch to it");
    }

    // The selector does not read: nothing at all is written.
    struct SelectorFailure
    {
        const char *value;
        bool lookup;
        bool read;
    } selectorFailures[] = {{"B", true, false}, {"B", false, true}, {"C", false, false}, {"AB", false, false}};
    for (size_t index = 0U; index < sizeof(selectorFailures) / sizeof(selectorFailures[0]); ++index)
    {
        claimedWithSlotBActive();
        store(Space, "active", selectorFailures[index].value);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        if (selectorFailures[index].lookup) nvs().lookupErrors["nivalo-prov/active"] = ESP_FAIL;
        if (selectorFailures[index].read) nvs().unreadable.insert("nivalo-prov/active");
        const Storage before = nvs().entries;
        const size_t writes = nvs().writes.size();
        require(records.commit(NewIdentity) == NIVALO_SLOT_STORAGE_UNAVAILABLE, "commit not refused");
        require(same(nvs().entries, before) && nvs().writes.size() == writes, "a refused commit wrote");
    }

    // Writing or reading back the inactive slot, or writing the selector, fails: B stays active.
    {
        claimedWithSlotBActive();
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        nvs().writeErrors["nivalo-prov/slotA"] = ESP_FAIL;
        require(records.commit(NewIdentity) == NIVALO_SLOT_WRITE_FAILED && stored("active") == "B" &&
                    stored("slotB") == Identity,
                "failed slot write switched or touched the active slot");
    }
    {
        claimedWithSlotBActive();
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        nvs().unreadable.insert("nivalo-prov/slotA");
        require(records.commit(NewIdentity) == NIVALO_SLOT_WRITE_FAILED && stored("active") == "B" &&
                    stored("slotB") == Identity,
                "failed slot read-back switched or touched the active slot");
        nvs().unreadable.clear();
        Boot boot(records);
        require(NivaloProvisioningBoot::decide(boot) == NivaloProvisioningBoot::SAVED_CREDENTIALS &&
                    boot.credentials.text == Identity,
                "identity lost after a failed commit");
    }
    {
        claimedWithSlotBActive();
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        nvs().writeErrors["nivalo-prov/active"] = ESP_FAIL;
        require(records.commit(NewIdentity) == NIVALO_SLOT_WRITE_FAILED && stored("active") == "B" &&
                    stored("slotB") == Identity,
                "failed selector write lost the active slot");
    }

    // The active slot is never read or written by a commit: failing to read it does not matter.
    {
        claimedWithSlotBActive();
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        nvs().unreadable.insert("nivalo-prov/slotB");
        require(records.commit(NewIdentity) == NIVALO_SLOT_COMMITTED && stored("active") == "A" &&
                    stored("slotA") == NewIdentity && stored("slotB") == Identity,
                "commit depended on the active slot");
    }

    // A first commit: no selector, so slot B is written and selected.
    {
        nvs().reset();
        createNamespace(Space);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        require(records.commit(NewIdentity) == NIVALO_SLOT_COMMITTED && stored("active") == "B" &&
                    stored("slotB") == NewIdentity && stored("slotA").empty(),
                "first commit not to slot B");
    }

    // Without an open handle nothing is read or written.
    {
        nvs().reset();
        NivaloProvisioningRecords records;
        char slot = 0;
        require(records.readSelector(&slot) == NIVALO_STORE_UNREADABLE &&
                    records.commit(NewIdentity) == NIVALO_SLOT_STORAGE_UNAVAILABLE && nvs().writes.empty(),
                "unopened records read or wrote");
    }
}

// NVS erases a string entry whose CRC check fails, so a lost selector reads as not found. "Never
// claimed" is then only right when neither slot holds an identity; the only one that does is the
// identity; two (or a damaged or unreadable one) cannot be decided: no setup, no claim, no write.
void withoutSelector()
{
    struct Case
    {
        const char *slotA;
        const char *slotB;
        NivaloProvisioningBoot::Start start;
        const char *identity;
        char committedTo;
        const char *message;
    } cases[] = {
        {NULL, Identity, NivaloProvisioningBoot::SAVED_CREDENTIALS, Identity, 'A', "selector lost, only slot B"},
        {OldIdentity, NULL, NivaloProvisioningBoot::SAVED_CREDENTIALS, OldIdentity, 'B', "selector lost, only slot A"},
        {OldIdentity, Identity, NivaloProvisioningBoot::STORAGE_UNAVAILABLE, NULL, 0, "selector lost, both slots"},
        {NULL, NULL, NivaloProvisioningBoot::UNCLAIMED, NULL, 'B', "selector lost, neither slot"},
        {"not json", Identity, NivaloProvisioningBoot::STORAGE_UNAVAILABLE, NULL, 0, "selector lost, A damaged"},
        {Identity, "", NivaloProvisioningBoot::STORAGE_UNAVAILABLE, NULL, 0, "selector lost, B empty"},
    };
    for (size_t index = 0U; index < sizeof(cases) / sizeof(cases[0]); ++index)
    {
        const Case &item = cases[index];
        nvs().reset();
        createNamespace(Space);
        if (item.slotA != NULL) store(Space, "slotA", item.slotA);
        if (item.slotB != NULL) store(Space, "slotB", item.slotB);
        store(Space, "pending", Tombstone);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        const Storage before = nvs().entries;
        Boot boot(records);
        const NivaloProvisioningBoot::Start start = NivaloProvisioningBoot::decide(boot);
        if (item.start == NivaloProvisioningBoot::STORAGE_UNAVAILABLE)
        {
            requireUnavailable(boot, start, before, item.message);
            const size_t writes = nvs().writes.size();
            require(records.commit(NewIdentity) == NIVALO_SLOT_STORAGE_UNAVAILABLE &&
                        same(nvs().entries, before) && nvs().writes.size() == writes,
                    "an undecidable commit wrote");
            continue;
        }
        require(start == item.start, item.message);
        require(NivaloProvisioningBoot::admitsFactoryClaim(boot.credentialRead) == (item.identity == NULL),
                "claim admission does not follow the slots");
        if (item.identity != NULL)
            require(boot.credentials.text == item.identity, "the identity in use was not read");
        // A commit writes the slot not in use and selects it; the identity in use stays.
        require(records.commit(NewIdentity) == NIVALO_SLOT_COMMITTED, "commit failed");
        const char written[2] = {item.committedTo, '\0'};
        require(stored("active") == written && stored(item.committedTo == 'A' ? "slotA" : "slotB") == NewIdentity,
                "commit did not select the slot not in use");
        if (item.identity != NULL)
            require(stored(item.committedTo == 'A' ? "slotB" : "slotA") == item.identity,
                    "commit overwrote the identity in use");
    }
    {
        nvs().reset();
        store(Space, "slotA", OldIdentity);
        store(Space, "slotB", Identity);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        nvs().unreadable.insert("nivalo-prov/slotA");
        const Storage before = nvs().entries;
        Boot boot(records);
        requireUnavailable(boot, NivaloProvisioningBoot::decide(boot), before, "selector lost, A unreadable");
        require(records.commit(NewIdentity) == NIVALO_SLOT_STORAGE_UNAVAILABLE && same(nvs().entries, before),
                "a commit wrote next to an unreadable slot");
    }
}

// A first claim whose selector write lands but whose read-back fails: the unit may now be claimed,
// so what NivaloProvisioning keeps (afterCommit) admits neither the claim setup page nor a factory
// claim until a read or a commit says otherwise.
void commitOutcomeUnknown()
{
    nvs().reset();
    createNamespace(Space);
    NivaloProvisioningRecords records;
    require(records.open(Space, validIdentity), "records did not open");
    Boot boot(records);
    require(NivaloProvisioningBoot::decide(boot) == NivaloProvisioningBoot::UNCLAIMED &&
                NivaloProvisioningBoot::admitsFactoryClaim(boot.credentialRead),
            "fresh unit not unclaimed");
    // The selector does not exist yet (reads as not found); once written it fails to read.
    nvs().unreadable.insert("nivalo-prov/active");
    const NivaloSlotCommit result = records.commit(Identity);
    require(result == NIVALO_SLOT_WRITE_FAILED && stored("active") == "B" && stored("slotB") == Identity,
            "the scenario did not leave a durable selector behind a failed commit");
    const NivaloStoreRead state = NivaloProvisioningBoot::afterCommit(result == NIVALO_SLOT_COMMITTED);
    require(state != NIVALO_STORE_MISSING && !NivaloProvisioningBoot::admitsFactoryClaim(state),
            "a failed commit left the unit admitting a factory claim");
    // The next read finds the identity the failed commit wrote.
    nvs().unreadable.clear();
    Boot later(records);
    require(NivaloProvisioningBoot::decide(later) == NivaloProvisioningBoot::SAVED_CREDENTIALS &&
                later.credentials.text == Identity && !NivaloProvisioningBoot::admitsFactoryClaim(later.credentialRead),
            "identity written by a failed commit not found");
    require(NivaloProvisioningBoot::afterCommit(true) == NIVALO_STORE_OK, "a commit that succeeded is not known");
}

NivaloStoreRead loadStage(NivaloProvisioningRecords &records, Parsed *parsed)
{
    return records.loadRecord("cliStage", Tombstone, parse, parsed);
}

void optionalRecords()
{
    {
        // An erased unit: the setup code's namespace was never created.
        nvs().reset();
        std::string code;
        require(nivaloReadNvsTextIn(Factory, "setupCode", keep, &code) == NIVALO_STORE_MISSING && code.empty(),
                "erased unit: setup code not absent");
        createNamespace(Space);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        Parsed parsed;
        require(loadStage(records, &parsed) == NIVALO_STORE_MISSING && parsed.calls == 0, "erased unit: stage not absent");
        char slot = 0;
        require(records.readSelector(&slot) == NIVALO_STORE_MISSING && slot == 'A', "erased unit: selector");
        require(nvs().writes.empty(), "a read wrote to NVS");
    }
    {
        claimedWithSlotBActive();
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        Parsed stage;
        require(loadStage(records, &stage) == NIVALO_STORE_MISSING && stage.calls == 0, "claimed unit: stage not absent");
        Parsed pending;
        require(records.loadRecord("pending", Tombstone, parse, &pending) == NIVALO_STORE_MISSING && pending.calls == 0,
                "superseded pending claim not absent");
        store(Space, "cliStage", Tombstone);
        Parsed finished;
        require(loadStage(records, &finished) == NIVALO_STORE_MISSING && finished.calls == 0, "finished stage not absent");
        store(Space, "cliStage", Identity);
        Parsed valid;
        require(loadStage(records, &valid) == NIVALO_STORE_OK && valid.text == Identity, "valid stage not read exactly");
        store(Space, "cliStage", "superseded-but-not-quite");
        Parsed damaged;
        require(loadStage(records, &damaged) == NIVALO_STORE_CORRUPT, "damaged stage not reported as damaged");
    }
    {
        // An unreadable stage is a failure, never absence; the pending claim next to it still reads
        // and nothing changes.
        nvs().reset();
        store(Space, "cliStage", Identity);
        store(Space, "pending", Pending);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        const Storage before = nvs().entries;
        const size_t writes = nvs().writes.size();
        nvs().lookupErrors["nivalo-prov/cliStage"] = ESP_FAIL;
        Parsed lookup;
        require(loadStage(records, &lookup) == NIVALO_STORE_UNREADABLE && lookup.calls == 0, "failed lookup read as absent");
        nvs().lookupErrors.clear();
        nvs().unreadable.insert("nivalo-prov/cliStage");
        Parsed read;
        require(loadStage(records, &read) == NIVALO_STORE_UNREADABLE && read.calls == 0, "failed read read as absent");
        Parsed pending;
        require(records.loadRecord("pending", Tombstone, parse, &pending) == NIVALO_STORE_OK && pending.text == Pending,
                "pending claim lost next to an unreadable stage");
        require(same(nvs().entries, before) && nvs().writes.size() == writes, "an unreadable stage was changed");
        nvs().unreadable.clear();
        Parsed later;
        require(loadStage(records, &later) == NIVALO_STORE_OK && later.text == Identity,
                "stage not recoverable after a failed read");
        // A handle that is not open is a failed read, not an absent key.
        require(nivaloReadNvsText(0U, "cliStage", keep, NULL) == NIVALO_STORE_UNREADABLE, "invalid handle read");
    }
    {
        nvs().reset();
        store(Space, "cliStage", Identity);
        NivaloProvisioningRecords records;
        require(records.open(Space, validIdentity), "records did not open");
        // A value that could not be kept (no memory) is a failed read too.
        nvs_handle_t handle = 0;
        require(nvs_open(Space, NVS_READONLY, &handle) == ESP_OK, "test could not open the namespace");
        require(nivaloReadNvsText(handle, "cliStage", outOfMemory, NULL) == NIVALO_STORE_UNREADABLE,
                "allocation failure read as success or absence");
        nvs_close(handle);
        nvs().openErrors[Factory] = ESP_ERR_NVS_NOT_INITIALIZED;
        std::string code;
        require(nivaloReadNvsTextIn(Factory, "setupCode", keep, &code) == NIVALO_STORE_UNREADABLE,
                "failed open read as absent");
        nvs().openErrors.clear();
        store(Factory, "setupCode", "ABCDEFGHJKMNPQRS");
        require(nivaloReadNvsTextIn(Factory, "setupCode", keep, &code) == NIVALO_STORE_OK && code == "ABCDEFGHJKMNPQRS",
                "setup code not read");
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
        require(nivaloIsPlainHost(plain[index]), "plain host refused");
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
    bootWithSlotBActive();
    bootOfUnclaimedUnits();
    commitWithSlotBActive();
    withoutSelector();
    commitOutcomeUnknown();
    optionalRecords();
    consoleUrls();
    std::cout << "provisioning records: ok\n";
    return 0;
}

// Durable protocol state through the real NivaloDeviceStore (on a map-backed native NVS API): what
// a credential change may do to the journal and the boot counter (section 15), and how unreadable
// records read (OTA floor, catalog). The executor is booted from the store as the device does. Also the virtual
// device's store seed: the floors a run starts from (virtual/sdk/NivaloVirtualSeed.h).

#include <ArduinoJson.h>
#include <nvs.h>

#include "NivaloArguments.h"
#include "NivaloDeviceStore.h"
#include "NivaloDownlink.h"
#include "NivaloExecutor.h"
#include "NivaloUplink.h"
#include "NivaloVirtualSeed.h"
#include "v11_test_support.h"
#include "v200_catalog.h"

#include <algorithm>
#include <cstring>
#include <vector>

using namespace v11test;

namespace
{
const char DeviceId[] = "22222222-2222-4222-8222-222222222222";
const char OtherDeviceId[] = "77777777-7777-4777-8777-777777777777";
const char ProductId[] = "11111111-1111-4111-8111-111111111111";

FakeNvs &nvs() { return FakeNvs::instance(); }

size_t protocolWrites();

// #48: the device ID USB identification reports is exactly the one admitManualCredentials() keeps
// (expected, or none), and reading it writes nothing.
bool reportsWhatProvisionKeeps(NivaloDeviceStore &store, const char *expected)
{
    const size_t before = protocolWrites();
    char reported[sizeof(NivaloJournal::deviceId)];
    std::memset(reported, 'x', sizeof(reported));
    const bool present = store.provisionableDeviceId(reported);
    if (present != (expected != NULL) || (present ? std::strcmp(reported, expected) != 0 : reported[0] != '\0'))
        return false;
    for (const char *id : {DeviceId, OtherDeviceId, "00000000-0000-0000-0000-000000000000"})
        if ((store.admitManualCredentials(id) == NIVALO_IDENTITY_KEEP) != (present && std::strcmp(reported, id) == 0))
            return false;
    return protocolWrites() == before;
}

// The executor's platform on the real store; everything else is recorded.
class StorePlatform : public NivaloExecutorPlatform
{
public:
    explicit StorePlatform(NivaloDeviceStore &store) : _store(store) {}
    std::vector<NivaloAck> acks;
    int handlerCalls = 0;

    bool writeJournal(const NivaloJournal &journal) override { return _store.writeJournal(journal); }
    bool writePending(const NivaloPendingRecord &pending) override { return _store.writePending(pending); }
    bool clearPending() override { return _store.clearPending(); }
    bool writeFloor(uint32_t floor) override { return _store.writeFloor(ProductId, floor); }
    NivaloStoreRead readPending(NivaloPendingRecord *pending) override { return _store.loadPending(pending); }
    NivaloStoreRead readFloor(uint32_t *floor) override { return _store.loadFloor(ProductId, floor); }
    NivaloClockReading readClock() override
    {
        NivaloClockReading reading;
        reading.valid = true;
        nivaloParseUtc("2026-11-24T12:00:30Z", &reading.utcMs);
        reading.utcUs = reading.utcMs * 1000LL;
        reading.monotonicUs = 5000000000LL;
        return reading;
    }
    void publishAck(const NivaloAck &ack) override { acks.push_back(ack); }
    bool hasFunction(const char *) override { return true; }
    bool prepareFunction(const NivaloOperation &operation) override
    {
        return _arguments.prepare(operation.arguments, operation.argumentsLength);
    }
    bool armPrepared(uint32_t) override { return _arguments.ready(); }
    NivaloFunctionOutcome invokePrepared() override
    {
        handlerCalls++;
        return NIVALO_FUNCTION_SUCCEEDED;
    }
    void disarmPrepared() override {}
    void releasePrepared() override { _arguments.release(); }
    NivaloRefreshOutcome refreshCatalog() override { return NIVALO_REFRESH_COMPLETE; }
    NivaloDownloadOutcome downloadImage(const NivaloOperation &, uint32_t) override { return NIVALO_DOWNLOAD_REJECTED; }
    NivaloActivationOutcome activateImage() override { return NIVALO_ACTIVATION_REJECTED; }
    bool hashRunningSlot(uint32_t, char *) override { return false; }
    void restart() override {}

private:
    NivaloDeviceStore &_store;
    NivaloPreparedArguments _arguments;
};

NivaloOperation command(const char *deviceId, uint32_t seq)
{
    char id[37];
    std::snprintf(id, sizeof(id), "44444444-4444-4444-8444-4444%08lx", (unsigned long)seq);
    const std::string payload = "{\"commandSeq\":" + std::to_string(seq) +
                                ",\"issuedAt\":\"2026-11-24T12:00:00Z\",\"expiresAt\":\"2026-11-24T12:05:00Z\","
                                "\"command\":\"setLed\",\"arguments\":{\"state\":true}}";
    const std::string envelope = std::string("{\"schema\":\"nivalo.iot.v1.1\",\"messageId\":\"33333333-3333-4333-8333-3333000000ee\",") +
                                 "\"deviceId\":\"" + deviceId + "\",\"sentAt\":\"2026-11-24T12:00:05Z\",\"correlationId\":\"" + id +
                                 "\",\"payload\":" + payload + "}";
    const std::string topic = std::string("nivalo/v1.1/devices/") + deviceId + "/commands/" + id;
    NivaloTopics topics;
    topics.configure(deviceId);
    NivaloOperation operation;
    V11_CHECK(nivaloParseDownlink(topics, topic.c_str(), reinterpret_cast<const uint8_t *>(envelope.data()),
                                  envelope.size(), &operation) == NIVALO_DOWNLINK_IDENTIFIED &&
                  operation.valid,
              "command did not parse");
    return operation;
}

// A boot as NivaloDevice::beginMqtt performs it: the stored journal (NULL when unusable) into a
// fresh executor. Returns whether the boot counter is readable (the device starts no session
// otherwise).
bool boot(NivaloDeviceStore &store, StorePlatform &platform, NivaloExecutor &executor, const char *deviceId)
{
    store.end();
    store.begin();
    NivaloJournal journal;
    const NivaloStoreRead read = store.loadJournal(&journal);
    uint32_t counter = 0U;
    const bool bootReadable = store.loadBoot(&counter) == NIVALO_STORE_OK;
    static NivaloOtaDevice ota;
    static NivaloImageIdentity image;
    executor.begin(deviceId, read == NIVALO_STORE_OK ? &journal : NULL, &ota, image);
    platform.acks.clear();
    platform.handlerCalls = 0;
    return bootReadable;
}

size_t protocolWrites()
{
    size_t count = 0U;
    for (const std::string &key : nvs().writes)
    {
        count += key.compare(0, 11, "nivalo-dev/") == 0 ? 1U : 0U;
    }
    return count;
}

int identityCases()
{
    int checked = 0;
    nvs().reset();
    NivaloDeviceStore store;
    StorePlatform platform(store);

    context() = "B1: USB credentials on a unit without protocol state are refused, writing nothing";
    {
        // A replacement board with empty NVS cannot show that a supplied, previously used device ID
        // never executed anything; only a claim (or the developer fixture) starts fresh state.
        const size_t before = protocolWrites();
        V11_CHECK(store.admitManualCredentials(DeviceId) == NIVALO_IDENTITY_REFUSED, "an empty unit admitted");
        V11_CHECK(protocolWrites() == before && !store.identityReady(DeviceId), "protocol state written");
        V11_CHECK(reportsWhatProvisionKeeps(store, NULL), "an empty unit reported a device ID");
    }
    checked++;

    context() = "the developer fixture (or a claim) initializes the protocol state";
    V11_CHECK(store.admitDeveloperFixture(DeviceId) == NIVALO_IDENTITY_FIRST_ENROLLMENT, "admission");
    V11_CHECK(store.initializeIdentity(DeviceId) && store.identityReady(DeviceId), "initialized");
    V11_CHECK(reportsWhatProvisionKeeps(store, DeviceId), "the journal's device ID isn't reported");
    checked++;

    context() = "an executed operation whose terminal ACK was lost";
    {
        NivaloExecutor executor(platform);
        V11_CHECK(boot(store, platform, executor, DeviceId), "boot counter readable");
        executor.deliver(command(DeviceId, 41U));
        V11_CHECK(platform.handlerCalls == 1 && executor.journal().highWater == 41U, "operation 41 executed");
        // The ACKs never reach the server; the operation stays live there.
    }
    uint32_t counter = 0U;
    V11_CHECK(store.writeBoot(5U) && store.loadBoot(&counter) == NIVALO_STORE_OK && counter == 5U, "boot counter");
    checked++;

    context() = "a same-ID credential update keeps the high-water mark and the boot counter";
    {
        const size_t before = protocolWrites();
        V11_CHECK(store.admitManualCredentials(DeviceId) == NIVALO_IDENTITY_KEEP, "same device ID is kept");
        V11_CHECK(protocolWrites() == before, "the admission wrote protocol state");
        NivaloExecutor executor(platform);
        V11_CHECK(boot(store, platform, executor, DeviceId), "boot counter readable");
        executor.deliver(command(DeviceId, 41U));
        V11_CHECK(platform.handlerCalls == 0, "a redelivery of 41 ran the handler again");
        V11_CHECK(platform.acks.size() == 1U && platform.acks[0].result.status == NIVALO_ACK_SUCCEEDED,
                  "the redelivery is answered from the journal");
        V11_CHECK(store.loadBoot(&counter) == NIVALO_STORE_OK && counter == 5U, "boot counter reseeded");
    }
    checked++;

    context() = "a missing journal of an ID that has credentials blocks instead of reseeding";
    {
        const FakeNvs::Entry journal = nvs().entries["nivalo-dev/journal"];
        nvs().entries.erase("nivalo-dev/journal");
        const size_t before = protocolWrites();
        V11_CHECK(store.admitManualCredentials(DeviceId) == NIVALO_IDENTITY_REFUSED, "credentials admitted");
        V11_CHECK(store.admitDeveloperFixture(DeviceId) == NIVALO_IDENTITY_REFUSED, "fixture admitted");
        V11_CHECK(protocolWrites() == before && nvs().entries.count("nivalo-dev/journal") == 0U, "journal reseeded");
        V11_CHECK(reportsWhatProvisionKeeps(store, NULL), "a device ID reported without its journal");
        NivaloExecutor executor(platform);
        boot(store, platform, executor, DeviceId);
        executor.deliver(command(DeviceId, 41U));
        V11_CHECK(executor.blocked() && platform.handlerCalls == 0 && platform.acks.empty(),
                  "a device without its journal executed or answered");
        nvs().entries["nivalo-dev/journal"] = journal;
    }
    checked++;

    context() = "an unreadable journal or boot counter is not reseeded either";
    {
        nvs().unreadable.insert("nivalo-dev/journal");
        V11_CHECK(store.admitManualCredentials(DeviceId) == NIVALO_IDENTITY_REFUSED, "unreadable journal admitted");
        V11_CHECK(reportsWhatProvisionKeeps(store, NULL), "a device ID reported from an unreadable journal");
        nvs().unreadable.clear();
        nvs().lookupErrors["nivalo-dev/journal"] = ESP_FAIL;
        nvs().lookupErrors["nivalo-dev/boot"] = ESP_FAIL;
        V11_CHECK(store.admitDeveloperFixture(DeviceId) == NIVALO_IDENTITY_REFUSED,
                  "failed lookups taken as a unit without protocol state");
        V11_CHECK(reportsWhatProvisionKeeps(store, NULL), "a device ID reported after failed lookups");
        const size_t beforeInitialization = protocolWrites();
        V11_CHECK(!store.initializeIdentity(DeviceId) && protocolWrites() == beforeInitialization,
                  "initialization wrote over records that did not read");
        nvs().lookupErrors.clear();
        const FakeNvs::Entry bootEntry = nvs().entries["nivalo-dev/boot"];
        nvs().entries.erase("nivalo-dev/boot");
        const size_t before = protocolWrites();
        V11_CHECK(store.admitManualCredentials(DeviceId) == NIVALO_IDENTITY_REFUSED, "missing boot counter admitted");
        V11_CHECK(protocolWrites() == before && nvs().entries.count("nivalo-dev/boot") == 0U, "boot counter reseeded");
        V11_CHECK(reportsWhatProvisionKeeps(store, NULL), "a device ID reported without its boot counter");
        nvs().entries["nivalo-dev/boot"] = bootEntry;
        V11_CHECK(reportsWhatProvisionKeeps(store, DeviceId), "the journal's device ID isn't reported again");
    }
    checked++;

    context() = "#48: a journal whose device ID isn't a UUID doesn't decode: no USB credentials are admitted, and no ID is reported";
    {
        const FakeNvs::Entry journalEntry = nvs().entries["nivalo-dev/journal"];
        NivaloJournal nil;
        std::strcpy(nil.deviceId, "00000000-0000-0000-0000-000000000000");
        V11_CHECK(store.writeJournal(nil), "test setup: the journal wasn't written");
        V11_CHECK(reportsWhatProvisionKeeps(store, NULL), "a journal's device ID that isn't a UUID was reported");
        nvs().entries["nivalo-dev/journal"] = journalEntry;
    }
    checked++;

    context() = "manual credentials of another device ID never take over the history";
    V11_CHECK(store.admitManualCredentials(OtherDeviceId) == NIVALO_IDENTITY_REFUSED, "USB switch");
    V11_CHECK(store.admitDeveloperFixture(OtherDeviceId) == NIVALO_IDENTITY_REFUSED, "fixture switch");
    checked++;

    context() = "a claim of a new device ID starts its journal and keeps the boot counter";
    {
        V11_CHECK(store.initializeIdentity(OtherDeviceId), "claim initialization");
        V11_CHECK(reportsWhatProvisionKeeps(store, OtherDeviceId), "the claimed device ID isn't reported");
        NivaloJournal journal;
        V11_CHECK(store.loadJournal(&journal) == NIVALO_STORE_OK && std::strcmp(journal.deviceId, OtherDeviceId) == 0 &&
                      journal.highWater == 0U && !journal.hasLast,
                  "fresh journal");
        V11_CHECK(store.loadBoot(&counter) == NIVALO_STORE_OK && counter == 5U, "boot counter changed");
        NivaloExecutor executor(platform);
        boot(store, platform, executor, OtherDeviceId);
        executor.deliver(command(OtherDeviceId, 1U));
        V11_CHECK(platform.handlerCalls == 1, "first operation of the new identity");
        // An interrupted commit repeats the initialization: it keeps that history.
        V11_CHECK(store.initializeIdentity(OtherDeviceId) && store.loadJournal(&journal) == NIVALO_STORE_OK &&
                      journal.highWater == 1U,
                  "repeated initialization reset the journal");
    }
    checked++;
    return checked;
}

int floorCases()
{
    int checked = 0;
    nvs().reset();
    NivaloDeviceStore store;
    store.begin();
    uint32_t floor = 99U;

    context() = "floor: missing, valid, another product";
    V11_CHECK(store.loadFloor(ProductId, &floor) == NIVALO_STORE_MISSING && floor == 0U, "missing");
    V11_CHECK(store.writeFloor(ProductId, 9U) && store.loadFloor(ProductId, &floor) == NIVALO_STORE_OK && floor == 9U,
              "valid");
    V11_CHECK(store.loadFloor("99999999-9999-4999-8999-999999999999", &floor) == NIVALO_STORE_MISSING && floor == 0U,
              "another product's floor");
    checked++;

    context() = "an unreadable floor is reported as such and left in place";
    const std::vector<uint8_t> intact = nvs().entries["nivalo-dev/otaFloor"].bytes;
    nvs().entries["nivalo-dev/otaFloor"].bytes[20] ^= 0x01U;
    const std::vector<uint8_t> damaged = nvs().entries["nivalo-dev/otaFloor"].bytes;
    const size_t before = protocolWrites();
    V11_CHECK(store.loadFloor(ProductId, &floor) == NIVALO_STORE_CORRUPT && floor == 0U, "damaged floor read as zero");
    V11_CHECK(protocolWrites() == before && nvs().entries["nivalo-dev/otaFloor"].bytes == damaged, "record changed");
    nvs().entries["nivalo-dev/otaFloor"].bytes = intact;
    nvs().unreadable.insert("nivalo-dev/otaFloor");
    V11_CHECK(store.loadFloor(ProductId, &floor) == NIVALO_STORE_UNREADABLE, "failed read taken as no floor");
    nvs().unreadable.clear();
    checked++;

    context() = "H4: only \"not found\" is a missing record; a failed lookup is unreadable";
    {
        // A committed floor of 9 whose lookup fails (Preferences::isKey() reported this as an
        // absent key): it must not read as "no floor", or a running version 5 would accept 7.
        const esp_err_t errors[] = {ESP_FAIL, ESP_ERR_NVS_INVALID_HANDLE, ESP_ERR_NVS_NOT_INITIALIZED};
        for (const esp_err_t error : errors)
        {
            nvs().lookupErrors["nivalo-dev/otaFloor"] = error;
            V11_CHECK(store.loadFloor(ProductId, &floor) == NIVALO_STORE_UNREADABLE, "floor lookup error " << error);
        }
        NivaloDeviceStore bootStore;
        StorePlatform platform(bootStore);
        NivaloExecutor executor(platform);
        NivaloOtaDevice ota;
        ota.runningSecurityVersion = 5U;
        NivaloImageIdentity image;
        V11_CHECK(bootStore.begin(), "store");
        executor.begin(DeviceId, NULL, &ota, image);
        V11_CHECK(!ota.floorReadable, "an unreadable floor left OTA enabled");
        nvs().lookupErrors.clear();
        executor.begin(DeviceId, NULL, &ota, image);
        V11_CHECK(ota.floorReadable && ota.committedFloor == 9U, "floor " << ota.committedFloor);

        uint32_t counter = 0U;
        NivaloJournal journal;
        NivaloPendingRecord pending;
        pending.commandSeq = 43U;
        std::strcpy(pending.productId, ProductId);
        pending.securityVersion = 7U;
        pending.sizeBytes = 100U;
        std::strcpy(pending.sha256, "b729e6df1dcaa6ad607e4cef49f8975483f944794e73dc385c2aa16c747fda0b");
        V11_CHECK(store.writeBoot(3U) && store.writePending(pending), "records");
        nvs().lookupErrors["nivalo-dev/boot"] = ESP_FAIL;
        nvs().lookupErrors["nivalo-dev/journal"] = ESP_FAIL;
        nvs().lookupErrors["nivalo-dev/otaPending"] = ESP_FAIL;
        V11_CHECK(store.loadBoot(&counter) == NIVALO_STORE_UNREADABLE, "boot counter lookup error");
        V11_CHECK(store.loadJournal(&journal) == NIVALO_STORE_UNREADABLE, "journal lookup error");
        V11_CHECK(store.loadPending(&pending) == NIVALO_STORE_UNREADABLE, "pending lookup error");
        nvs().lookupErrors.clear();
        V11_CHECK(store.loadJournal(&journal) == NIVALO_STORE_MISSING && store.loadBoot(&counter) == NIVALO_STORE_OK,
                  "genuinely missing journal");
    }
    checked++;

    context() = "an unreadable catalog is not a first enrollment";
    NivaloCatalogState catalog;
    V11_CHECK(store.loadCatalog(&catalog) == NIVALO_STORE_MISSING, "missing catalog");
    catalog.revision = 8U;
    V11_CHECK(store.writeCatalog(catalog), "catalog write");
    nvs().unreadable.insert("nivalo-dev/catalog");
    V11_CHECK(store.loadCatalog(&catalog) == NIVALO_STORE_UNREADABLE, "unreadable catalog read as missing");
    nvs().unreadable.clear();
    checked++;
    return checked;
}

// --- The virtual device's store seed (virtual/sdk/NivaloVirtualSeed.h; nivalo-platform#487) ---------------------

bool parseSeed(const char *json, NivaloVirtualSeed *seed)
{
    StaticJsonDocument<1024> document;
    if (deserializeJson(document, json) != DeserializationError::Ok) return false;
    return nivaloVirtualParseSeed(document["seed"], seed);
}

// One function, as a sketch registers it: its catalog's digest is never the seed's zeros.
class OneFunction : public NivaloCatalogSource
{
public:
    size_t capabilityCount() const override { return 1U; }
    NivaloCapabilityKind capabilityKind(size_t) const override { return NIVALO_KIND_FUNCTION; }
    const char *capabilityName(size_t) const override { return "setLight"; }
    void writeDefinition(size_t, NivaloJsonWriter &writer) const override
    {
        static const char Definition[] = "{\"argumentExample\":\"{\\\"on\\\":true}\",\"sortOrder\":0,\"timeoutSeconds\":30}";
        writer.raw(Definition, sizeof(Definition) - 1U);
    }
};

int seedCases()
{
    int checked = 0;
    // Operation 41's ID as command() builds it (41 = 0x29).
    const char Floor41[] = "44444444-4444-4444-8444-444400000029";

    context() = "the seed's contract: what the platform writes is read, anything else refuses the identity";
    {
        NivaloVirtualSeed seed;
        V11_CHECK(parseSeed("{}", &seed) && seed.bootBase == 0U && seed.catalogBase == 0U && seed.floorSequence == 0U,
                  "a missing seed is all zeros");
        V11_CHECK(parseSeed("{\"seed\":null}", &seed) && seed.bootBase == 0U, "a null seed is all zeros");
        V11_CHECK(parseSeed("{\"seed\":{\"bootBase\":2048,\"catalogBase\":1024,\"floor\":{\"sequence\":41,"
                            "\"operationId\":\"44444444-4444-4444-8444-444400000029\",\"class\":\"command\"}}}",
                            &seed) &&
                      seed.bootBase == 2048U && seed.catalogBase == 1024U && seed.floorSequence == 41U &&
                      std::strcmp(seed.floorOperationId, Floor41) == 0 && seed.floorClass == NIVALO_OPERATION_COMMAND,
                  "a full seed");
        V11_CHECK(parseSeed("{\"seed\":{\"bootBase\":4294966271,\"catalogBase\":2147482623,\"floor\":null}}", &seed) &&
                      seed.bootBase == 4294966271U && seed.catalogBase == 2147482623U && seed.floorSequence == 0U,
                  "the largest bases, and a null floor");
        V11_CHECK(parseSeed("{\"seed\":{\"bootBase\":0,\"catalogBase\":0,\"floor\":{\"sequence\":1,"
                            "\"operationId\":\"44444444-4444-4444-8444-444400000001\",\"class\":\"ota\"}}}",
                            &seed) &&
                      seed.floorClass == NIVALO_OPERATION_OTA,
                  "an OTA floor");
        const char *const Refused[] = {
            "{\"seed\":{\"bootBase\":4294966272,\"catalogBase\":0}}",
            "{\"seed\":{\"bootBase\":0,\"catalogBase\":2147482624}}",
            "{\"seed\":{\"bootBase\":-1,\"catalogBase\":0}}",
            "{\"seed\":{\"bootBase\":1.5,\"catalogBase\":0}}",
            "{\"seed\":{\"bootBase\":\"1\",\"catalogBase\":0}}",
            "{\"seed\":{\"catalogBase\":0}}",
            "{\"seed\":{\"bootBase\":0}}",
            "{\"seed\":{\"bootBase\":0,\"catalogBase\":0,\"extra\":1}}",
            "{\"seed\":[]}",
            "{\"seed\":{\"bootBase\":0,\"catalogBase\":0,\"floor\":5}}",
            "{\"seed\":{\"bootBase\":0,\"catalogBase\":0,\"floor\":{\"sequence\":0,"
            "\"operationId\":\"44444444-4444-4444-8444-444400000000\",\"class\":\"command\"}}}",
            "{\"seed\":{\"bootBase\":0,\"catalogBase\":0,\"floor\":{\"sequence\":41,"
            "\"operationId\":\"44444444-4444-4444-8444-44440000002a\",\"class\":\"command\"}}}",
            "{\"seed\":{\"bootBase\":0,\"catalogBase\":0,\"floor\":{\"sequence\":41,"
            "\"operationId\":\"44444444-4444-4444-8444-444400000029\",\"class\":\"job\"}}}",
            "{\"seed\":{\"bootBase\":0,\"catalogBase\":0,\"floor\":{\"sequence\":41,"
            "\"operationId\":\"44444444-4444-4444-8444-444400000029\",\"class\":\"command\",\"extra\":1}}}",
            "{\"seed\":{\"bootBase\":0,\"catalogBase\":0,\"floor\":{\"sequence\":41,\"class\":\"command\"}}}",
        };
        for (const char *json : Refused)
        {
            V11_CHECK(!parseSeed(json, &seed), "a malformed seed was read: " << json);
        }
    }
    checked++;

    // Run 1: a fresh sandbox; the sketch executes operation 41, whose ACK never reaches the platform.
    nvs().reset();
    {
        NivaloDeviceStore store;
        StorePlatform platform(store);
        NivaloVirtualSeed none;
        V11_CHECK(store.admitDeveloperFixture(DeviceId) == NIVALO_IDENTITY_FIRST_ENROLLMENT &&
                      nivaloVirtualSeedStore(store, DeviceId, none),
                  "run 1 enrols");
        NivaloExecutor executor(platform);
        V11_CHECK(boot(store, platform, executor, DeviceId), "boot counter readable");
        executor.deliver(command(DeviceId, 41U));
        V11_CHECK(platform.handlerCalls == 1 && executor.journal().highWater == 41U, "operation 41 executed in run 1");
        NivaloCatalogState stored;
        V11_CHECK(store.loadCatalog(&stored) == NIVALO_STORE_MISSING, "catalog base 0 wrote a catalog record");
        NivaloCatalogState next;
        V11_CHECK(nivaloPlanCatalog(OneFunction(), NULL, &next) == NIVALO_CATALOG_CHANGED && next.revision == 1U,
                  "with catalog base 0 the first revision isn't 1");
    }

    context() = "run 2 starts from the platform's floors: boot range, catalog range, journal at the floor";
    nvs().reset();
    NivaloDeviceStore store;
    StorePlatform platform(store);
    NivaloVirtualSeed seed;
    V11_CHECK(parseSeed("{\"seed\":{\"bootBase\":1024,\"catalogBase\":1024,\"floor\":{\"sequence\":41,"
                        "\"operationId\":\"44444444-4444-4444-8444-444400000029\",\"class\":\"command\"}}}",
                        &seed),
              "run 2's seed");
    V11_CHECK(store.admitDeveloperFixture(DeviceId) == NIVALO_IDENTITY_FIRST_ENROLLMENT, "run 2 may enrol");
    nvs().writes.clear();
    V11_CHECK(nivaloVirtualSeedStore(store, DeviceId, seed), "run 2's seed written");
    V11_CHECK(!nvs().writes.empty() && nvs().writes.back() == "nivalo-dev/boot",
              "the boot counter isn't the last write (a start that died midway could be admitted)");
    V11_CHECK(store.admitManualCredentials(DeviceId) == NIVALO_IDENTITY_KEEP, "the seeded store isn't this device's");
    uint32_t counter = 0U;
    V11_CHECK(store.loadBoot(&counter) == NIVALO_STORE_OK && counter == 1024U, "boot counter " << counter);
    NivaloJournal journal;
    V11_CHECK(store.loadJournal(&journal) == NIVALO_STORE_OK && journal.highWater == 41U && journal.hasLast &&
                  journal.seq == 41U && std::strcmp(journal.commandId, Floor41) == 0 &&
                  journal.operationClass == NIVALO_OPERATION_COMMAND && journal.phase == NIVALO_PHASE_DONE &&
                  journal.result.status == NIVALO_ACK_INDETERMINATE &&
                  journal.result.code == NIVALO_CODE_EXECUTION_UNKNOWN,
              "the seeded journal");
    for (uint8_t byte : journal.fingerprint) V11_CHECK(byte == 0U, "the seeded fingerprint isn't zeros");
    checked++;

    context() = "run 2: the catalog's first revision is the base + 1";
    {
        NivaloCatalogState stored;
        NivaloCatalogState next;
        V11_CHECK(store.loadCatalog(&stored) == NIVALO_STORE_OK && stored.revision == 1024U, "the seeded catalog");
        V11_CHECK(nivaloPlanCatalog(OneFunction(), &stored, &next) == NIVALO_CATALOG_CHANGED && next.revision == 1025U,
                  "the first revision isn't 1025: " << next.revision);
    }
    checked++;

    context() = "run 2: deliveries below, at and above the floor";
    {
        NivaloExecutor executor(platform);
        V11_CHECK(boot(store, platform, executor, DeviceId), "boot counter readable");
        executor.deliver(command(DeviceId, 40U));
        V11_CHECK(platform.handlerCalls == 0 && platform.acks.size() == 1U &&
                      platform.acks[0].result.status == NIVALO_ACK_INDETERMINATE &&
                      platform.acks[0].result.code == NIVALO_CODE_REPLAY_SUPPRESSED,
                  "below the floor isn't replay_suppressed");
        platform.acks.clear();
        // Run 1's operation 41 again (same ID, class and payload): the seed's record never matches its fingerprint.
        executor.deliver(command(DeviceId, 41U));
        V11_CHECK(platform.handlerCalls == 0 && platform.acks.size() == 1U &&
                      platform.acks[0].result.status == NIVALO_ACK_FAILED &&
                      platform.acks[0].result.code == NIVALO_CODE_ID_CONFLICT,
                  "the floor isn't id_conflict");
        platform.acks.clear();
        executor.deliver(command(DeviceId, 42U));
        V11_CHECK(platform.handlerCalls == 1 && executor.journal().highWater == 42U, "above the floor didn't execute");
    }
    checked++;

    context() = "a kept store must still carry the attempt's floors";
    {
        // The check only reads: whatever it decides, every record stays as it was (a refusal that rewrote a counter
        // would let the next start reuse an epoch).
        const auto holds = [&](const NivaloVirtualSeed &against) {
            const size_t writes = nvs().writes.size();
            const size_t entries = nvs().entries.size();
            const bool held = nivaloVirtualSeedHolds(store, against);
            V11_CHECK(nvs().writes.size() == writes && nvs().entries.size() == entries, "the floors check wrote to the store");
            return held;
        };
        V11_CHECK(holds(seed), "run 2's intact store doesn't hold its seed");
        const std::map<std::string, FakeNvs::Entry> intact = nvs().entries;
        nvs().entries.erase("nivalo-dev/catalog");
        V11_CHECK(store.admitManualCredentials(DeviceId) == NIVALO_IDENTITY_KEEP && !holds(seed),
                  "a store without its catalog record holds catalog base 1024 (the next catalog would be revision 1)");
        nvs().entries = intact;
        // The boot counter from B to B + 1023 (the next boot at most B + 1024), nothing outside.
        V11_CHECK(store.writeBoot(1023U) && !holds(seed), "a boot counter below the base holds");
        V11_CHECK(store.writeBoot(2047U) && holds(seed), "boot counter B + 1023 doesn't hold");
        V11_CHECK(store.writeBoot(2048U) && !holds(seed), "boot counter B + 1024 holds (the next boot, B + 1025, is outside the range)");
        uint32_t kept = 0U;
        V11_CHECK(store.loadBoot(&kept) == NIVALO_STORE_OK && kept == 2048U, "the refusal changed the boot counter: " << kept);
        nvs().entries = intact;
        NivaloJournal behind = nivaloVirtualSeedJournal(DeviceId, NivaloVirtualSeed());
        V11_CHECK(store.writeJournal(behind) && !holds(seed), "a journal below the floor holds");
        nvs().entries = intact;
        // A readable catalog record from C to C + 1023, nothing outside.
        NivaloCatalogState catalog;
        catalog.revision = 1023U;
        V11_CHECK(store.writeCatalog(catalog) && !holds(seed), "catalog revision C - 1 holds (the next could be C, outside the range)");
        catalog.revision = 2047U;
        V11_CHECK(store.writeCatalog(catalog) && holds(seed), "catalog revision C + 1023 doesn't hold");
        catalog.revision = 2048U;
        V11_CHECK(store.writeCatalog(catalog) && !holds(seed), "catalog revision C + 1024 holds");
        NivaloCatalogState keptCatalog;
        V11_CHECK(store.loadCatalog(&keptCatalog) == NIVALO_STORE_OK && keptCatalog.revision == 2048U,
                  "the refusal changed the catalog record");
        nvs().entries = intact;
        NivaloVirtualSeed noCatalog = seed;
        noCatalog.catalogBase = 0U;
        nvs().entries.erase("nivalo-dev/catalog");
        V11_CHECK(holds(noCatalog), "catalog base 0 needs no catalog record");
        catalog.revision = 1023U;
        V11_CHECK(store.writeCatalog(catalog) && holds(noCatalog), "catalog base 0, revision 1023");
        catalog.revision = 1024U;
        V11_CHECK(store.writeCatalog(catalog) && !holds(noCatalog), "catalog base 0, revision 1024 holds");
        // Only a missing record passes for no catalog: one that exists and can't be read, or doesn't decode, doesn't.
        catalog.revision = 5U;
        V11_CHECK(store.writeCatalog(catalog), "catalog");
        nvs().unreadable.insert("nivalo-dev/catalog");
        V11_CHECK(!holds(noCatalog), "an unreadable catalog record holds catalog base 0");
        nvs().unreadable.clear();
        nvs().entries["nivalo-dev/catalog"].bytes.assign(3U, 0xffU);
        V11_CHECK(!holds(noCatalog), "a catalog record that doesn't decode holds catalog base 0");
        nvs().entries = intact;
    }
    checked++;

    context() = "a seed whose catalog write fails leaves a store no start admits";
    {
        nvs().reset();
        NivaloDeviceStore failing;
        V11_CHECK(failing.admitDeveloperFixture(DeviceId) == NIVALO_IDENTITY_FIRST_ENROLLMENT, "a fresh store may enrol");
        nvs().writeErrors["nivalo-dev/catalog"] = ESP_FAIL;
        V11_CHECK(!nivaloVirtualSeedStore(failing, DeviceId, seed), "the seed was written without its catalog record");
        uint32_t boot = 0U;
        V11_CHECK(failing.loadBoot(&boot) == NIVALO_STORE_MISSING, "a failed seed left a boot counter");
        nvs().writeErrors.clear();
        V11_CHECK(failing.admitManualCredentials(DeviceId) != NIVALO_IDENTITY_KEEP, "a restart kept a half-seeded store");
    }
    checked++;
    return checked;
}
} // namespace

// --- The catalog record and the crash belong to the identity (protocol v1.2 sections 12.1, 15) --------------

// A catalog as a vector writes it ("kind name": definition), in the reference model's order: by kind name, then
// name (its refresh sends them so).
class VectorCatalog : public NivaloCatalogSource
{
public:
    struct Entry
    {
        NivaloCapabilityKind kind;
        std::string name;
        std::string definition;
        std::string key;
    };
    std::vector<Entry> entries;
    explicit VectorCatalog(JsonObjectConst catalog)
    {
        for (JsonPairConst member : catalog)
        {
            const std::string key = member.key().c_str();
            const size_t space = key.find(' ');
            const std::string kind = key.substr(0, space);
            std::string definition;
            serializeJson(member.value(), definition);
            entries.push_back(Entry{kind == "function"  ? NIVALO_KIND_FUNCTION
                                    : kind == "setting" ? NIVALO_KIND_SETTING
                                                        : NIVALO_KIND_VARIABLE,
                                    key.substr(space + 1U), definition, key});
        }
        std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) { return a.key < b.key; });
    }
    size_t capabilityCount() const override { return entries.size(); }
    NivaloCapabilityKind capabilityKind(size_t index) const override { return entries[index].kind; }
    const char *capabilityName(size_t index) const override { return entries[index].name.c_str(); }
    void writeDefinition(size_t index, NivaloJsonWriter &writer) const override
    {
        writer.raw(entries[index].definition.c_str(), entries[index].definition.size());
    }
};

class Packets : public NivaloCatalogSink
{
public:
    std::vector<std::string> packets;
    bool emitPacket(const char *payload, size_t length) override
    {
        packets.push_back(std::string(payload, length));
        return true;
    }
};

// The retired names of the record and of its settings' names beside it.
std::string retiredNames(const NivaloCatalogState &state, const NivaloCatalogSettings *settings)
{
    std::vector<std::string> names;
    for (size_t i = 0U; i < state.retiredCount; i++)
        names.push_back(std::string(state.retired[i].kind == NIVALO_KIND_FUNCTION ? "function " : "variable ") +
                        state.retired[i].name);
    for (size_t i = 0U; settings != NULL && i < settings->retiredCount; i++)
        names.push_back(std::string("setting ") + settings->retired[i].name);
    std::sort(names.begin(), names.end());
    std::string text;
    for (const std::string &name : names) text += (text.empty() ? "" : ",") + name;
    return text;
}

std::string expectedNames(JsonVariantConst names)
{
    std::vector<std::string> kept;
    for (JsonVariantConst name : names.as<JsonArrayConst>()) kept.push_back(str(name));
    std::sort(kept.begin(), kept.end());
    std::string text;
    for (const std::string &name : kept) text += (text.empty() ? "" : ",") + name;
    return text;
}

// The packets a vector expects, compact as the device writes them.
std::vector<std::string> expectedPackets(JsonVariantConst packets)
{
    std::vector<std::string> result;
    for (JsonObjectConst packet : packets.as<JsonArrayConst>())
    {
        std::string text;
        serializeJson(packet, text);
        result.push_back(text);
    }
    return result;
}

// A record as a release before v1.2 wrote it: format 1, which names no identity. Such a release had no settings:
// from v1.2 on their names are kept beside the record, under an identity, so a vector's setting there is left out.
void writeRecordBeforeV12(JsonObjectConst record)
{
    VectorCatalog catalog(record["catalog"].as<JsonObjectConst>());
    catalog.entries.erase(std::remove_if(catalog.entries.begin(), catalog.entries.end(),
                                         [](const VectorCatalog::Entry &entry) { return entry.kind == NIVALO_KIND_SETTING; }),
                          catalog.entries.end());
    NivaloCatalogState state;
    V11_CHECK(nivaloPlanCatalog(catalog, NULL, &state) == NIVALO_CATALOG_CHANGED, "the record's catalog");
    state.revision = record["revision"].as<uint32_t>();
    std::vector<uint8_t> blob(NivaloCatalogBlobBytes);
    const size_t length = nivaloEncodeCatalog(state, blob.data(), blob.size());
    // Format 2 with no owner, less the 36 owner bytes, is format 1.
    std::vector<uint8_t> old(blob.begin(), blob.begin() + 3);
    old[2] = 1U;
    old.insert(old.end(), blob.begin() + 3 + 36, blob.begin() + (long)length - 4);
    const uint32_t crc = nivaloCrc32(old.data(), old.size());
    for (int i = 0; i < 4; i++) old.push_back((uint8_t)(crc >> (8 * i)));
    FakeNvs::Entry entry;
    entry.isBlob = true;
    entry.bytes = old;
    nvs().entries["nivalo-dev/catalog"] = entry;
}

int catalogRecordCases()
{
    std::unique_ptr<DynamicJsonDocument> document = loadFixture("fixtures/v1.2/vectors/catalog.json");
    int checked = 0;
    for (JsonObjectConst testCase : (*document)["device"].as<JsonArrayConst>())
    {
        context() = std::string("catalog.json ") + str(testCase["id"]) + ": " + str(testCase["description"]);
        nvs().reset();
        NivaloDeviceStore store;
        std::string identity = str(testCase["identity"]);
        V11_CHECK(store.initializeIdentity(identity.c_str()), "claim");
        if (testCase.containsKey("record")) writeRecordBeforeV12(testCase["record"]);
        std::unique_ptr<VectorCatalog> running;
        NivaloCatalogState state;
        NivaloCatalogSettings settings;
        int stepIndex = 0;
        bool ran = false;
        bool refused = false;
        for (JsonObjectConst step : testCase["steps"].as<JsonArrayConst>())
        {
            const std::string action = str(step["do"]);
            JsonObjectConst expect = step["expect"];
            if (action == "boot")
            {
                running.reset(new VectorCatalog(step["catalog"].as<JsonObjectConst>()));
                ran = true;
                // As NivaloDevice::sealCatalog(): the settings' names beside the record count only with it.
                NivaloCatalogState stored;
                NivaloCatalogSettings storedSettings;
                const NivaloStoreRead read = store.loadCatalog(identity.c_str(), &stored);
                const bool settingsStored = read == NIVALO_STORE_OK &&
                                            store.loadCatalogSettings(identity.c_str(), &storedSettings) == NIVALO_STORE_OK;
                bool storeFailed = false;
                const NivaloCatalogDecision decision =
                    store.commitCatalog(identity.c_str(), *running, read == NIVALO_STORE_OK ? &stored : NULL, &state,
                                        &storeFailed, settingsStored ? &storedSettings : NULL, &settings);
                const std::string result = str(expect["result"]);
                refused = decision == NIVALO_CATALOG_REFUSED;
                V11_CHECK(!storeFailed && (decision == NIVALO_CATALOG_CHANGED) == (result == "changed") &&
                              refused == (result == "refused"),
                          "step " << stepIndex << ": decision " << decision);
            }
            else if (action == "refresh" && running)
            {
                // A refused catalog is never sent (NivaloDevice::publishCatalog()).
                Packets packets;
                V11_CHECK(refused || nivaloRefreshCatalog(*running, state, NivaloTelemetryBatch::PayloadCapacity, packets,
                                                          &settings),
                          "refresh");
                const std::vector<std::string> expected = expectedPackets(expect["packets"]);
                V11_CHECK(packets.packets == expected, "step " << stepIndex << ": " << packets.packets.size() << " packets, first "
                                                                << (packets.packets.empty() ? "" : packets.packets[0]));
            }
            else if (action == "claim")
            {
                identity = str(step["identity"]);
                if (std::string(str(step["interrupt"])) == "beforeErase")
                {
                    // Power is cut right after the new identity's journal is written.
                    nvs().eraseErrors["nivalo-dev/catalog"] = ESP_FAIL;
                    V11_CHECK(!store.initializeIdentity(identity.c_str()), "an interrupted claim finished");
                    nvs().eraseErrors.clear();
                }
                else
                {
                    V11_CHECK(store.initializeIdentity(identity.c_str()), "claim");
                }
            }
            NivaloCatalogState raw;
            const NivaloStoreRead read = store.loadCatalog(&raw);
            if (expect.containsKey("revision") && expect["revision"].isNull())
                V11_CHECK(read == NIVALO_STORE_MISSING, "step " << stepIndex << ": a record outlived the claim");
            else if (expect.containsKey("revision"))
            {
                V11_CHECK(read == NIVALO_STORE_OK && raw.revision == expect["revision"].as<uint32_t>(),
                          "step " << stepIndex << ": revision " << raw.revision);
                V11_CHECK(std::string(raw.owner) == str(expect["owner"]), "step " << stepIndex << ": owner " << raw.owner);
                NivaloCatalogSettings rawSettings;
                const bool besides = store.loadCatalogSettings(raw.owner, &rawSettings) == NIVALO_STORE_OK;
                if (expect.containsKey("retired"))
                    V11_CHECK(retiredNames(raw, besides ? &rawSettings : NULL) == expectedNames(expect["retired"]),
                              "step " << stepIndex << ": retired " << retiredNames(raw, besides ? &rawSettings : NULL));
            }
            stepIndex++;
        }
        checked += ran ? 1 : 0;
    }

    context() = "a record from before v1.2 survives a claim cut short only as the earlier identity's";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        StaticJsonDocument<512> record;
        deserializeJson(record, "{\"revision\":5,\"catalog\":{\"function feedCat\":{\"dangerLevel\":\"operational\"}}}");
        writeRecordBeforeV12(record.as<JsonObjectConst>());
        NivaloCatalogState read;
        V11_CHECK(store.loadCatalog(DeviceId, &read) == NIVALO_STORE_OK && read.owner[0] == '\0', "counts as the present identity's");
        nvs().eraseErrors["nivalo-dev/catalog"] = ESP_FAIL;
        V11_CHECK(!store.initializeIdentity(OtherDeviceId), "an interrupted claim finished");
        nvs().eraseErrors.clear();
        V11_CHECK(store.loadCatalog(OtherDeviceId, &read) == NIVALO_STORE_MISSING,
                  "the earlier sketch's names would be retired under the new identity");
        V11_CHECK(store.loadCatalog(DeviceId, &read) == NIVALO_STORE_OK && read.revision == 5U, "the earlier identity's record");
        checked++;
    }

    context() = "on trial the catalog isn't stored; once the image is kept it is (protocol 11.5 steps 4 and 5)";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        // The previous version's catalog, from before v1.2 (it names no identity).
        StaticJsonDocument<512> record;
        deserializeJson(record, "{\"revision\":5,\"catalog\":{\"function feedCat\":{\"dangerLevel\":\"operational\"}}}");
        writeRecordBeforeV12(record.as<JsonObjectConst>());
        const std::vector<uint8_t> before = nvs().entries["nivalo-dev/catalog"].bytes;
        store.holdCatalog(true);
        StaticJsonDocument<512> changed;
        deserializeJson(changed, "{\"function feedCat\":{\"dangerLevel\":\"operational\"},\"variable level\":{\"dataType\":\"number\"}}");
        VectorCatalog grown(changed.as<JsonObjectConst>());
        VectorCatalog same(record["catalog"].as<JsonObjectConst>());
        NivaloCatalogState stored;
        NivaloCatalogState next;
        bool storeFailed = false;
        // A new revision, and the same catalog that would be stored only to name its identity: neither is.
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK &&
                      store.commitCatalog(DeviceId, grown, &stored, &next, &storeFailed) == NIVALO_CATALOG_HELD &&
                      !storeFailed,
                  "a new revision on trial");
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK &&
                      store.commitCatalog(DeviceId, same, &stored, &next, &storeFailed) == NIVALO_CATALOG_HELD &&
                      !storeFailed,
                  "the same catalog on trial");
        V11_CHECK(nvs().entries["nivalo-dev/catalog"].bytes == before, "the catalog was written while on trial");
        // Kept: stored as at any start, naming its identity.
        store.holdCatalog(false);
        NivaloCatalogState raw;
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK &&
                      store.commitCatalog(DeviceId, grown, &stored, &next, &storeFailed) == NIVALO_CATALOG_CHANGED &&
                      store.loadCatalog(&raw) == NIVALO_STORE_OK && raw.revision == 6U && std::string(raw.owner) == DeviceId,
                  "stored once kept");
        checked++;
    }

    context() = "the kept crash belongs to its identity: another reads as none, a claim erases it";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        NivaloCrashRecord crash;
        std::memcpy(crash.owner, DeviceId, sizeof(crash.owner));
        std::memcpy(crash.id, "88888888-8888-4888-8888-888888888888", sizeof(crash.id));
        crash.boot = 6U;
        crash.cause = NIVALO_CRASH_PANIC;
        std::memcpy(crash.task, "loop", 5U);
        crash.pcCount = 2U;
        crash.pc[0] = 0x40081234U;
        crash.pc[1] = 0x400d1a2bU;
        V11_CHECK(store.writeCrash(crash), "write");
        NivaloCrashRecord read;
        V11_CHECK(store.loadCrash(DeviceId, &read) == NIVALO_STORE_OK && read.boot == 6U && read.pcCount == 2U &&
                      read.pc[1] == 0x400d1a2bU && std::string(read.task) == "loop",
                  "read back");
        V11_CHECK(store.loadCrash(OtherDeviceId, &read) == NIVALO_STORE_MISSING, "another identity's crash was read");
        NivaloPendingRecord pending;
        pending.commandSeq = 43U;
        std::memcpy(pending.productId, ProductId, sizeof(pending.productId));
        pending.securityVersion = 8U;
        pending.sizeBytes = 3U;
        std::memcpy(pending.sha256, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 65U);
        V11_CHECK(store.writePending(pending), "pending");
        // A claim cut short: the new identity is written, the crash isn't erased yet. It still counts as none.
        nvs().eraseErrors["nivalo-dev/crash"] = ESP_FAIL;
        V11_CHECK(!store.initializeIdentity(OtherDeviceId), "an interrupted claim finished");
        nvs().eraseErrors.clear();
        V11_CHECK(store.loadCrash(OtherDeviceId, &read) == NIVALO_STORE_MISSING, "the earlier identity's crash counts");
        // Claimed again by the same new identity, the claim finishes: nothing of the earlier one is left.
        V11_CHECK(store.initializeIdentity(OtherDeviceId), "the claim repeated");
        nvs().reset();
        NivaloDeviceStore fresh;
        V11_CHECK(fresh.initializeIdentity(DeviceId) && fresh.writeCrash(crash) && fresh.writePending(pending), "again");
        V11_CHECK(fresh.initializeIdentity(OtherDeviceId), "claim");
        V11_CHECK(fresh.loadCrash(DeviceId, &read) == NIVALO_STORE_MISSING && fresh.loadPending(&pending) == NIVALO_STORE_MISSING,
                  "a claim left the earlier identity's crash or pending update");
        checked++;
    }
    return checked;
}

// --- The way back (#186): room for 20 retired names, in a record 2.0.0 still reads ---------------------------------

// count variables named prefix1, prefix2, ...
class Named : public NivaloCatalogSource
{
public:
    Named(const std::string &prefix, int count)
    {
        for (int i = 1; i <= count; i++) names.push_back(prefix + std::to_string(i));
    }
    std::vector<std::string> names;
    size_t capabilityCount() const override { return names.size(); }
    NivaloCapabilityKind capabilityKind(size_t) const override { return NIVALO_KIND_VARIABLE; }
    const char *capabilityName(size_t index) const override { return names[index].c_str(); }
    void writeDefinition(size_t, NivaloJsonWriter &writer) const override
    {
        static const char Definition[] = "{\"dataType\":\"number\",\"historyEnabled\":true,\"sortOrder\":0}";
        writer.raw(Definition, sizeof(Definition) - 1U);
    }
};

template <typename State> std::string retiredOf(const State &state)
{
    std::string text;
    for (size_t i = 0U; i < state.retiredCount; i++) text += std::string(text.empty() ? "" : ",") + state.retired[i].name;
    return text;
}

// prefix<first>,...,prefix<last>
std::string run(const std::string &prefix, int first, int last)
{
    std::string text;
    for (int i = first; i <= last; i++) text += std::string(text.empty() ? "" : ",") + prefix + std::to_string(i);
    return text;
}

// The store's catalog for source, planned against what it reads, as sealCatalog() does.
NivaloCatalogDecision commitNamed(NivaloDeviceStore &store, const NivaloCatalogSource &source, uint32_t *revision)
{
    NivaloCatalogState stored;
    NivaloCatalogState next;
    bool storeFailed = false;
    const NivaloStoreRead read = store.loadCatalog(DeviceId, &stored);
    if (read != NIVALO_STORE_OK && read != NIVALO_STORE_MISSING) return NIVALO_CATALOG_NO_MEMORY;
    const NivaloCatalogDecision decision =
        store.commitCatalog(DeviceId, source, read == NIVALO_STORE_OK ? &stored : NULL, &next, &storeFailed);
    *revision = next.revision;
    return storeFailed ? NIVALO_CATALOG_INVALID : decision;
}

// What library 2.0.0 reads on the same board (v200_catalog.h): OK with revision and retired names, or what went wrong.
std::string readBy200(uint32_t *revision = NULL, uint8_t *live = NULL)
{
    v200::NivaloDeviceStore old;
    v200::NivaloCatalogState state;
    if (!old.begin()) return "not opened";
    const NivaloStoreRead read = old.loadCatalog(&state);
    if (read != NIVALO_STORE_OK) return "read " + std::to_string((int)read);
    if (revision != NULL) *revision = state.revision;
    if (live != NULL) *live = state.liveCount;
    return retiredOf(state);
}

int wayBackCases()
{
    int checked = 0;
    const Named a("a", 20), b("b", 20), c("c", 20);

    context() = "a wholly different sketch, twice: 20 retired names, of which 2.0.0 reads the newest 16";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        uint32_t revision = 0U;
        V11_CHECK(commitNamed(store, a, &revision) == NIVALO_CATALOG_CHANGED && revision == 1U, "a");
        V11_CHECK(commitNamed(store, b, &revision) == NIVALO_CATALOG_CHANGED && revision == 2U, "b");
        NivaloCatalogState stored;
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && retiredOf(stored) == run("a", 1, 20),
                  retiredOf(stored));
        uint32_t seenRevision = 0U;
        uint8_t seenLive = 0U;
        std::string seen = readBy200(&seenRevision, &seenLive);
        V11_CHECK(seen == run("a", 5, 20) && seenRevision == 2U && seenLive == 20U, "2.0.0 read " << seen);
        V11_CHECK(nvs().entries["nivalo-dev/catalog"].bytes.size() <= v200::NivaloCatalogBlobBytes, "the record outgrew 2.0.0's");
        V11_CHECK(commitNamed(store, c, &revision) == NIVALO_CATALOG_CHANGED && revision == 3U, "c");
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && retiredOf(stored) == run("b", 1, 20),
                  retiredOf(stored));
        seen = readBy200(&seenRevision);
        V11_CHECK(seen == run("b", 5, 20) && seenRevision == 3U, "2.0.0 read " << seen);
        // Started again with the same sketch: the same revision, nothing written.
        nvs().writes.clear();
        V11_CHECK(commitNamed(store, c, &revision) == NIVALO_CATALOG_UNCHANGED && revision == 3U && nvs().writes.empty(),
                  "an unchanged sketch wrote");
        checked++;
    }

    context() = "a record 2.0.0 stored, with 16 retired names, reads as it is and costs no write";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        // 2.0.0's own record: x1-x16 and keep, then keep alone (16 retired), written by its encoder.
        Named before("x", 16);
        before.names.push_back("keep");
        Named kept("keep", 0);
        kept.names.push_back("keep");
        NivaloCatalogState first, second;
        V11_CHECK(nivaloPlanCatalog(before, NULL, &first) == NIVALO_CATALOG_CHANGED &&
                      nivaloPlanCatalog(kept, &first, &second) == NIVALO_CATALOG_CHANGED && second.retiredCount == 16U,
                  "planned");
        v200::NivaloCatalogState old;
        std::memcpy(old.owner, DeviceId, 36U);
        old.revision = second.revision;
        std::memcpy(old.digest, second.digest, sizeof(old.digest));
        old.liveCount = second.liveCount;
        for (size_t i = 0U; i < second.liveCount; i++)
        {
            old.live[i].kind = second.live[i].kind;
            std::memcpy(old.live[i].name, second.live[i].name, sizeof(old.live[i].name));
        }
        old.retiredCount = second.retiredCount;
        for (size_t i = 0U; i < second.retiredCount; i++)
        {
            old.retired[i].kind = second.retired[i].kind;
            std::memcpy(old.retired[i].name, second.retired[i].name, sizeof(old.retired[i].name));
        }
        std::vector<uint8_t> blob(v200::NivaloCatalogBlobBytes);
        const size_t length = v200::nivaloEncodeCatalog(old, blob.data(), blob.size());
        blob.resize(length);
        FakeNvs::Entry entry;
        entry.isBlob = true;
        entry.bytes = blob;
        nvs().entries["nivalo-dev/catalog"] = entry;
        nvs().writes.clear();
        uint32_t revision = 0U;
        NivaloCatalogState stored;
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && retiredOf(stored) == run("x", 1, 16),
                  retiredOf(stored));
        V11_CHECK(commitNamed(store, kept, &revision) == NIVALO_CATALOG_UNCHANGED && revision == 2U && nvs().writes.empty() &&
                      nvs().entries["nivalo-dev/catalog"].bytes == blob,
                  "2.0.0's record was written over");
        // The next change that retires one more keeps all 17: x1 beside the record, the rest in it.
        Named other("other", 1);
        V11_CHECK(commitNamed(store, other, &revision) == NIVALO_CATALOG_CHANGED && revision == 3U, "other");
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && retiredOf(stored) == run("x", 1, 16) + ",keep",
                  retiredOf(stored));
        V11_CHECK(readBy200() == run("x", 2, 16) + ",keep", "2.0.0 read " << readBy200());
        checked++;
    }

    context() = "a cut between the names beside and the record leaves the stored record whole";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        uint32_t revision = 0U;
        V11_CHECK(commitNamed(store, a, &revision) == NIVALO_CATALOG_CHANGED &&
                      commitNamed(store, b, &revision) == NIVALO_CATALOG_CHANGED && revision == 2U,
                  "a, b");
        // c's names beside are written, its record isn't.
        nvs().writeErrors["nivalo-dev/catalog"] = ESP_FAIL;
        V11_CHECK(commitNamed(store, c, &revision) == NIVALO_CATALOG_INVALID, "a record that wasn't written was taken");
        nvs().writeErrors.clear();
        NivaloCatalogState stored;
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && stored.revision == 2U &&
                      retiredOf(stored) == run("a", 1, 20),
                  "revision " << stored.revision << ": " << retiredOf(stored));
        V11_CHECK(readBy200() == run("a", 5, 20), "2.0.0 read " << readBy200());
        // c's names beside can't be written: nor is its record, which would have lost four names of its own change.
        nvs().writeErrors["nivalo-dev/catalogOld1"] = ESP_FAIL;
        V11_CHECK(commitNamed(store, c, &revision) == NIVALO_CATALOG_INVALID, "a record without its names beside was taken");
        nvs().writeErrors.clear();
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && stored.revision == 2U &&
                      retiredOf(stored) == run("a", 1, 20),
                  "revision " << stored.revision << ": " << retiredOf(stored));
        V11_CHECK(commitNamed(store, c, &revision) == NIVALO_CATALOG_CHANGED && revision == 3U &&
                      store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && retiredOf(stored) == run("b", 1, 20),
                  retiredOf(stored));
        checked++;
    }

    context() = "names beside that don't belong to the record count as none; ones that can't be read now are read again";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        uint32_t revision = 0U;
        V11_CHECK(commitNamed(store, a, &revision) == NIVALO_CATALOG_CHANGED &&
                      commitNamed(store, b, &revision) == NIVALO_CATALOG_CHANGED &&
                      commitNamed(store, c, &revision) == NIVALO_CATALOG_CHANGED && revision == 3U,
                  "a, b, c");
        const std::string Odd = "nivalo-dev/catalogOld1";
        const FakeNvs::Entry beside = nvs().entries[Odd];
        V11_CHECK(beside.isBlob && beside.bytes.size() > 10U && nvs().entries.count("nivalo-dev/catalogOld0") == 1U,
                  "no names beside the record");
        if (beside.bytes.size() <= 10U) return checked;
        NivaloCatalogState stored;
        nvs().unreadable.insert(Odd);
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_UNREADABLE, "names that can't be read taken as none");
        nvs().unreadable.clear();
        nvs().entries[Odd].bytes[10] ^= 0x01U;
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && retiredOf(stored) == run("b", 5, 20),
                  "damaged: " << retiredOf(stored));
        // Another revision's (b's, under the other key).
        nvs().entries[Odd] = nvs().entries["nivalo-dev/catalogOld0"];
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && retiredOf(stored) == run("b", 5, 20),
                  "another revision's: " << retiredOf(stored));
        // Another record at this revision, as an earlier version that doesn't know them writes it.
        nvs().entries[Odd] = beside;
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && retiredOf(stored) == run("b", 1, 20), "restored");
        stored.retiredCount = 16U;
        std::memmove(static_cast<void *>(stored.retired), stored.retired + 4, 16U * sizeof(stored.retired[0]));
        stored.digest[0] ^= 0x01U;
        V11_CHECK(store.writeCatalog(stored) && nvs().entries[Odd].bytes == beside.bytes, "rewritten");
        V11_CHECK(store.loadCatalog(DeviceId, &stored) == NIVALO_STORE_OK && retiredOf(stored) == run("b", 5, 20),
                  "another record's: " << retiredOf(stored));
        checked++;
    }

    context() = "a claim erases the names beside the record";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "claim");
        uint32_t revision = 0U;
        V11_CHECK(commitNamed(store, a, &revision) == NIVALO_CATALOG_CHANGED &&
                      commitNamed(store, b, &revision) == NIVALO_CATALOG_CHANGED &&
                      commitNamed(store, c, &revision) == NIVALO_CATALOG_CHANGED,
                  "a, b, c");
        V11_CHECK(nvs().entries.count("nivalo-dev/catalogOld0") == 1U && nvs().entries.count("nivalo-dev/catalogOld1") == 1U,
                  "both keys");
        V11_CHECK(store.initializeIdentity(OtherDeviceId), "claim for another identity");
        V11_CHECK(nvs().entries.count("nivalo-dev/catalog") == 0U && nvs().entries.count("nivalo-dev/catalogOld0") == 0U &&
                      nvs().entries.count("nivalo-dev/catalogOld1") == 0U,
                  "the earlier identity's names beside the record outlived the claim");
        checked++;
    }
    return checked;
}

// The core's crash dump, as the claim sees it: whether one is there, and when it was erased.
bool rawDump = false;
size_t rawDumpErasedAt = 0U;
bool rawDumpErasable = true;
bool eraseRawDump()
{
    if (!rawDumpErasable) return false;
    rawDump = false;
    rawDumpErasedAt = nvs().writes.size();
    return true;
}

// Review of PR 143: what a claim must take away before the new identity, and what an untagged catalog needs.
int claimOrderCases()
{
    int checked = 0;
    nivaloTestEraseRawCrashDump = eraseRawDump;
    NivaloPendingRecord pending;
    pending.commandSeq = 43U;
    std::memcpy(pending.productId, ProductId, sizeof(pending.productId));
    pending.securityVersion = 8U;
    pending.sizeBytes = 3U;
    std::memcpy(pending.sha256, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 65U);

    context() = "a claim erases the raw crash dump and the pending update before it writes the new identity";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId) && store.writePending(pending), "A's state");
        rawDump = true;
        nvs().writes.clear();
        V11_CHECK(store.initializeIdentity(OtherDeviceId), "claim for B");
        size_t journalAt = 0U, pendingAt = 0U;
        for (size_t i = 0U; i < nvs().writes.size(); i++)
        {
            if (nvs().writes[i] == "nivalo-dev/journal" && journalAt == 0U) journalAt = i + 1U;
            if (nvs().writes[i] == "nivalo-dev/otaPending" && pendingAt == 0U) pendingAt = i + 1U;
        }
        V11_CHECK(!rawDump && journalAt > 0U && rawDumpErasedAt < journalAt, "the dump outlived B's journal");
        V11_CHECK(pendingAt > 0U && pendingAt < journalAt, "the pending update outlived B's journal");
        checked++;
    }

    context() = "a claim cut short and done again erases a dump left meanwhile";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "A");
        nvs().eraseErrors["nivalo-dev/catalog"] = ESP_FAIL;
        V11_CHECK(!store.initializeIdentity(OtherDeviceId), "the cut claim finished");
        nvs().eraseErrors.clear();
        rawDump = true;
        V11_CHECK(store.initializeIdentity(OtherDeviceId) && !rawDump, "the repeated claim left the dump");
        checked++;
    }

    context() = "a claim that can't erase the dump or the pending update fails before the new identity";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId) && store.writePending(pending), "A");
        rawDump = true;
        rawDumpErasable = false;
        V11_CHECK(!store.initializeIdentity(OtherDeviceId), "a claim over a dump it couldn't erase");
        rawDumpErasable = true;
        nvs().eraseErrors["nivalo-dev/otaPending"] = ESP_FAIL;
        V11_CHECK(!store.initializeIdentity(OtherDeviceId), "a claim over a pending update it couldn't erase");
        nvs().eraseErrors.clear();
        NivaloJournal journal;
        V11_CHECK(store.loadJournal(&journal) == NIVALO_STORE_OK && std::strcmp(journal.deviceId, DeviceId) == 0,
                  "the new identity was written all the same");
        checked++;
    }

    context() = "an untagged catalog is adopted only with the present identity's journal";
    {
        nvs().reset();
        NivaloDeviceStore store;
        V11_CHECK(store.initializeIdentity(DeviceId), "A");
        StaticJsonDocument<512> record;
        deserializeJson(record, "{\"revision\":5,\"catalog\":{\"function feedCat\":{\"dangerLevel\":\"operational\"}}}");
        writeRecordBeforeV12(record.as<JsonObjectConst>());
        NivaloCatalogState read;
        V11_CHECK(store.loadCatalog(DeviceId, &read) == NIVALO_STORE_OK, "A's own record from before v1.2");
        // B's configuration on A's board: the journal stays A's.
        V11_CHECK(store.loadCatalog(OtherDeviceId, &read) == NIVALO_STORE_MISSING, "adopted under another identity");
        // A journal that can't be read now: the record is unreadable too (round 2), so the refresh reads again
        // instead of writing a first revision over it, and the next read finds revision 5.
        nvs().unreadable.insert("nivalo-dev/journal");
        V11_CHECK(store.loadCatalog(DeviceId, &read) == NIVALO_STORE_UNREADABLE, "adopted or dropped without a journal that reads");
        nvs().unreadable.clear();
        V11_CHECK(store.loadCatalog(DeviceId, &read) == NIVALO_STORE_OK && read.revision == 5U,
                  "the record before v1.2 after the journal reads again");
        checked++;
    }
    nivaloTestEraseRawCrashDump = NULL;
    return checked;
}

int main()
{
    int checked = identityCases();
    checked += floorCases();
    checked += seedCases();
    checked += catalogRecordCases();
    checked += claimOrderCases();
    checked += wayBackCases();
    return finish("protocol state store", checked);
}

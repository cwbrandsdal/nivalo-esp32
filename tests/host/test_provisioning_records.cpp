// Optional provisioning records read through NivaloNvsText (on a map-backed native NVS API): the USB
// provisioning stage, the pending claim, the active-slot selector and the setup code. Absent and
// superseded records read as MISSING without an error; a damaged or unreadable record is never taken
// for an absent one, and no read changes what is stored, so a record that failed to read is still
// there, unchanged, for a later boot.

#include <nvs.h>

#include "NivaloNvsText.h"

#include <cstdlib>
#include <iostream>
#include <map>
#include <string>

namespace
{
const char Space[] = "nivalo-prov";
const char Factory[] = "nivalo-fact";
const char Tombstone[] = "superseded";
const char Stage[] = "{\"wifiSsid\":\"lab\",\"deviceId\":\"22222222-2222-4222-8222-222222222222\"}";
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

// A namespace that exists (Preferences opened it for writing) but holds only the given keys.
void createNamespace(const char *space)
{
    nvs_handle_t handle = 0;
    require(nvs_open(space, NVS_READWRITE, &handle) == ESP_OK, "test setup could not open a namespace");
    nvs_close(handle);
}

struct Parsed
{
    int calls = 0;
    std::string text;
};

// The provisioning store's records are JSON objects.
bool parse(const char *text, size_t length, void *context)
{
    Parsed &parsed = *static_cast<Parsed *>(context);
    parsed.calls++;
    parsed.text.assign(text, length);
    return length > 0U && text[0] == '{';
}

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

NivaloStoreRead loadStage(Parsed *parsed)
{
    return nivaloLoadNvsRecord(Space, "cliStage", Tombstone, parse, parsed);
}

void erasedBoard()
{
    nvs().reset();
    Parsed parsed;
    require(loadStage(&parsed) == NIVALO_STORE_MISSING && parsed.calls == 0, "erased board: stage not absent");
    std::string code;
    require(nivaloReadNvsText(Factory, "setupCode", keep, &code) == NIVALO_STORE_MISSING && code.empty(),
            "erased board: setup code not absent");
    std::string selector;
    require(nivaloReadNvsText(Space, "active", keep, &selector) == NIVALO_STORE_MISSING, "erased board: selector");
    require(nvs().writes.empty(), "a read wrote to NVS");
}

void claimedBoardWithoutStage()
{
    nvs().reset();
    createNamespace(Space);
    store(Space, "active", "B");
    store(Space, "slotB", Stage);
    store(Space, "pending", Tombstone);
    const Storage before = nvs().entries;
    const size_t writes = nvs().writes.size();
    Parsed parsed;
    require(loadStage(&parsed) == NIVALO_STORE_MISSING && parsed.calls == 0, "claimed board: stage not absent");
    Parsed pending;
    require(nivaloLoadNvsRecord(Space, "pending", Tombstone, parse, &pending) == NIVALO_STORE_MISSING &&
                pending.calls == 0,
            "superseded pending claim not absent");
    std::string selector;
    require(nivaloReadNvsText(Space, "active", keep, &selector) == NIVALO_STORE_OK && selector == "B",
            "selector not read");
    Parsed slot;
    require(nivaloLoadNvsRecord(Space, "slotB", NULL, parse, &slot) == NIVALO_STORE_OK && slot.text == Stage,
            "active slot not read");
    require(same(nvs().entries, before) && nvs().writes.size() == writes, "a read changed NVS");
}

void validStage()
{
    nvs().reset();
    store(Space, "cliStage", Stage);
    Parsed parsed;
    require(loadStage(&parsed) == NIVALO_STORE_OK && parsed.calls == 1 && parsed.text == Stage,
            "valid stage not read exactly");
}

void tombstonedStage()
{
    nvs().reset();
    store(Space, "cliStage", Tombstone);
    Parsed parsed;
    require(loadStage(&parsed) == NIVALO_STORE_MISSING && parsed.calls == 0, "finished stage not absent");
}

void damagedStage()
{
    nvs().reset();
    store(Space, "cliStage", "superseded-but-not-quite");
    const Storage before = nvs().entries;
    Parsed parsed;
    require(loadStage(&parsed) == NIVALO_STORE_CORRUPT, "damaged stage not reported as damaged");
    store(Space, "slotA", "");
    Parsed empty;
    require(nivaloLoadNvsRecord(Space, "slotA", NULL, parse, &empty) == NIVALO_STORE_CORRUPT && empty.calls == 1,
            "an empty stored value read as absent");
    // A record without a tombstone is never taken for absent because of its content.
    store(Space, "slotB", Tombstone);
    Parsed slot;
    require(nivaloLoadNvsRecord(Space, "slotB", NULL, parse, &slot) == NIVALO_STORE_CORRUPT,
            "tombstone text accepted as absence of a slot");
    require(nvs().entries["nivalo-prov/cliStage"].bytes == before.at("nivalo-prov/cliStage").bytes,
            "damaged stage was changed");
}

void unreadableStageIsKept()
{
    nvs().reset();
    store(Space, "cliStage", Stage);
    store(Space, "pending", Pending);
    const Storage before = nvs().entries;
    const size_t writes = nvs().writes.size();

    // A failed lookup and a failed data read are both failures, never absence.
    nvs().lookupErrors["nivalo-prov/cliStage"] = ESP_FAIL;
    Parsed lookup;
    require(loadStage(&lookup) == NIVALO_STORE_UNREADABLE && lookup.calls == 0, "failed lookup read as absent");
    nvs().lookupErrors.clear();
    nvs().unreadable.insert("nivalo-prov/cliStage");
    Parsed read;
    require(loadStage(&read) == NIVALO_STORE_UNREADABLE && read.calls == 0, "failed read read as absent");

    // The pending claim next to it still reads, and nothing was written or changed.
    Parsed pending;
    require(nivaloLoadNvsRecord(Space, "pending", Tombstone, parse, &pending) == NIVALO_STORE_OK &&
                pending.text == Pending,
            "pending claim lost next to an unreadable stage");
    require(same(nvs().entries, before) && nvs().writes.size() == writes, "an unreadable stage was changed");

    // Once the storage reads again, the same stage is there to finish.
    nvs().unreadable.clear();
    Parsed later;
    require(loadStage(&later) == NIVALO_STORE_OK && later.text == Stage, "stage not recoverable after a failed read");
}

void failedOpenAndAllocation()
{
    nvs().reset();
    store(Space, "cliStage", Stage);
    nvs().openErrors[Space] = ESP_ERR_NVS_NOT_INITIALIZED;
    Parsed parsed;
    require(loadStage(&parsed) == NIVALO_STORE_UNREADABLE && parsed.calls == 0, "failed open read as absent");
    nvs().openErrors.clear();
    // A value that could not be kept (no memory) is a failed read too.
    require(nivaloReadNvsText(Space, "cliStage", outOfMemory, NULL) == NIVALO_STORE_UNREADABLE,
            "allocation failure read as success or absence");
    // The setup code namespace: a missing key in an existing namespace is absent.
    createNamespace(Factory);
    std::string code;
    require(nivaloReadNvsText(Factory, "setupCode", keep, &code) == NIVALO_STORE_MISSING, "setup code not absent");
    store(Factory, "setupCode", "ABCDEFGHJKMNPQRS");
    require(nivaloReadNvsText(Factory, "setupCode", keep, &code) == NIVALO_STORE_OK && code == "ABCDEFGHJKMNPQRS",
            "setup code not read");
}
} // namespace

int main()
{
    erasedBoard();
    claimedBoardWithoutStage();
    validStage();
    tombstonedStage();
    damagedStage();
    unreadableStageIsKept();
    failedOpenAndAllocation();
    std::cout << "provisioning record reads: ok\n";
    return 0;
}

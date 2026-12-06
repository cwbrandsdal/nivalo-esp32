// The store seed of a virtual device's attempt (NivaloVirtualSeed.h).
#include "NivaloVirtualSeed.h"

#include <string.h>

#include "NivaloCatalog.h"
#include "NivaloWire.h"

namespace
{
const uint32_t BootBaseMax = 4294967295UL - 1024UL;
const uint32_t CatalogBaseMax = NivaloCatalogMaxRevision - 1024UL;

// A JSON integer in [minimum, maximum].
bool readCount(JsonVariantConst value, uint32_t minimum, uint32_t maximum, uint32_t *out)
{
    if (!value.is<uint32_t>()) return false;
    const uint32_t number = value.as<uint32_t>();
    if (number < minimum || number > maximum) return false;
    *out = number;
    return true;
}

bool onlyMembers(JsonObjectConst object, const char *const *names, size_t count)
{
    for (JsonPairConst member : object)
    {
        bool known = false;
        for (size_t i = 0U; i < count; ++i) known = known || strcmp(member.key().c_str(), names[i]) == 0;
        if (!known) return false;
    }
    return true;
}
} // namespace

bool nivaloVirtualParseSeed(JsonVariantConst seed, NivaloVirtualSeed *out)
{
    if (out == NULL) return false;
    NivaloVirtualSeed parsed;
    if (seed.isNull())
    {
        *out = parsed;
        return true;
    }
    if (!seed.is<JsonObjectConst>()) return false;
    const JsonObjectConst object = seed.as<JsonObjectConst>();
    static const char *const SeedMembers[] = {"bootBase", "catalogBase", "floor"};
    if (!onlyMembers(object, SeedMembers, 3U) || !readCount(object["bootBase"], 0U, BootBaseMax, &parsed.bootBase) ||
        !readCount(object["catalogBase"], 0U, CatalogBaseMax, &parsed.catalogBase))
    {
        return false;
    }
    const JsonVariantConst floor = object["floor"];
    if (!floor.isNull())
    {
        if (!floor.is<JsonObjectConst>()) return false;
        const JsonObjectConst floorObject = floor.as<JsonObjectConst>();
        static const char *const FloorMembers[] = {"sequence", "operationId", "class"};
        const char *operationId = floorObject["operationId"].as<const char *>();
        const char *kind = floorObject["class"].as<const char *>();
        if (!onlyMembers(floorObject, FloorMembers, 3U) ||
            !readCount(floorObject["sequence"], 1U, 4294967295UL, &parsed.floorSequence) || operationId == NULL ||
            !nivaloSeqMatchesId(parsed.floorSequence, operationId) || kind == NULL)
        {
            return false;
        }
        if (strcmp(kind, "command") == 0) parsed.floorClass = NIVALO_OPERATION_COMMAND;
        else if (strcmp(kind, "ota") == 0) parsed.floorClass = NIVALO_OPERATION_OTA;
        else return false;
        memcpy(parsed.floorOperationId, operationId, sizeof(parsed.floorOperationId) - 1U);
    }
    *out = parsed;
    return true;
}

NivaloJournal nivaloVirtualSeedJournal(const char *deviceId, const NivaloVirtualSeed &seed)
{
    NivaloJournal journal = nivaloFreshJournal(deviceId);
    if (seed.floorSequence == 0U) return journal;
    journal.highWater = seed.floorSequence;
    journal.hasLast = true;
    journal.seq = seed.floorSequence;
    memcpy(journal.commandId, seed.floorOperationId, sizeof(journal.commandId));
    journal.operationClass = seed.floorClass;
    memset(journal.fingerprint, 0, sizeof(journal.fingerprint));
    journal.phase = NIVALO_PHASE_DONE;
    journal.result = nivaloResult(NIVALO_ACK_INDETERMINATE, NIVALO_CODE_EXECUTION_UNKNOWN);
    return journal;
}

bool nivaloVirtualSeedStore(NivaloDeviceStore &store, const char *deviceId, const NivaloVirtualSeed &seed)
{
    if (seed.catalogBase > 0U)
    {
        // A revision with a digest no catalog has: the sketch's first catalog always advances it, to C + 1.
        NivaloCatalogState catalog;
        catalog.revision = seed.catalogBase;
        if (!store.writeCatalog(catalog)) return false;
    }
    return store.writeJournal(nivaloVirtualSeedJournal(deviceId, seed)) && store.writeBoot(seed.bootBase) &&
           store.identityReady(deviceId);
}

bool nivaloVirtualSeedHolds(NivaloDeviceStore &store, const NivaloVirtualSeed &seed)
{
    // Each counter's next value must stay in the attempt's range of 1024: a boot counter at B to B + 1023 (the next
    // boot is at most B + 1024), a catalog revision at C to C + 1023. The bases' maxima keep these sums in range.
    uint32_t boot = 0U;
    NivaloJournal journal;
    if (store.loadBoot(&boot) != NIVALO_STORE_OK || boot < seed.bootBase || boot - seed.bootBase > 1023U ||
        store.loadJournal(&journal) != NIVALO_STORE_OK || journal.highWater < seed.floorSequence)
    {
        return false;
    }
    NivaloCatalogState catalog;
    const NivaloStoreRead read = store.loadCatalog(&catalog);
    // No record: only a catalog base of 0, as on a fresh board (the first revision is then 1).
    if (read == NIVALO_STORE_MISSING) return seed.catalogBase == 0U;
    return read == NIVALO_STORE_OK && catalog.revision >= seed.catalogBase && catalog.revision - seed.catalogBase <= 1023U;
}

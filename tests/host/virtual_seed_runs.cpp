// A virtual device's starts within one run, through the real virtual provisioning (nivalo-platform#487, row E2):
// - an identity whose seed only a lenient reader would take (a NUL inside a string, a repeated member) is refused,
//   and nothing is written;
// - the sandbox's first start enrols from the identity's seed (boot counter, journal at the floor);
// - a restart keeps the store as it is: a claim made before it, the boot counter the device advanced and the catalog it
//   published are still there;
// - a restart that finds the catalog record lost, or the whole store removed, ends the run as state lost.
// Each start is a fresh program (a forked child whose store nobody has opened yet), sharing the state file.
#include <Arduino.h>
#include <NivaloCatalog.h>
#include <NivaloDeviceStore.h>
#include <NivaloProvisioning.h>
#include <NivaloVirtualBoard.h>
#include <nvs.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace
{
const char DeviceId[] = "0d3c1d2e-1111-4222-8333-444455556666";
// Operation 42 (0x2a), claimed in the first start.
const char Claimed[] = "44444444-4444-4444-8444-44440000002a";
const char Seed[] = "{\"bootBase\":2048,\"catalogBase\":1024,\"floor\":{\"sequence\":41,"
                    "\"operationId\":\"44444444-4444-4444-8444-444400000029\",\"class\":\"command\"}}";

int fail(const char *what)
{
    fprintf(stderr, "FAILED: %s\n", what);
    return 1;
}

bool writeIdentity(const char *seedMember)
{
    FILE *file = fopen(getenv("NIVALO_VIRTUAL_IDENTITY"), "w");
    if (file == NULL) return false;
    fprintf(file,
            "{\"deviceId\":\"%s\",\"mqttHost\":\"mqtt.nivalo.io\",\"mqttPort\":8883,"
            "\"mqttClientId\":\"device-0d3c1d2e111142228333444455556666\","
            "\"mqttUsername\":\"device-0d3c1d2e111142228333444455556666\",%s}",
            DeviceId, seedMember);
    return fclose(file) == 0;
}

// A refused identity: begin() fails before admission and writes nothing, so the removed state file stays absent.
int refusedStart()
{
    NivaloProvisioningConfig config;
    NivaloProvisioning provisioning;
    if (provisioning.begin(config)) return fail("an identity with a lenient-only seed was taken");
    struct stat status;
    if (stat(getenv("NIVALO_VIRTUAL_STATE_FILE"), &status) == 0 || errno != ENOENT)
        return fail("a refused identity wrote to the store");
    return 0;
}

// The catalog the first start publishes (revision C + 1, with a retired name), which a restart must keep as it is.
NivaloCatalogState advancedCatalog()
{
    NivaloCatalogState catalog;
    catalog.revision = 1025U;
    memset(catalog.digest, 0x5a, sizeof(catalog.digest));
    catalog.liveCount = 1U;
    catalog.live[0].kind = NIVALO_KIND_FUNCTION;
    strcpy(catalog.live[0].name, "setLight");
    catalog.retiredCount = 1U;
    catalog.retired[0].kind = NIVALO_KIND_FUNCTION;
    strcpy(catalog.retired[0].name, "setLed");
    return catalog;
}

bool sameCatalog(const NivaloCatalogState &a, const NivaloCatalogState &b)
{
    return a.revision == b.revision && memcmp(a.digest, b.digest, sizeof(a.digest)) == 0 && a.liveCount == b.liveCount &&
           a.retiredCount == b.retiredCount && a.live[0].kind == b.live[0].kind &&
           strcmp(a.live[0].name, b.live[0].name) == 0 && a.retired[0].kind == b.retired[0].kind &&
           strcmp(a.retired[0].name, b.retired[0].name) == 0;
}

// The first start: enrols from the seed, then the device advances its boot counter (its first boot, 2049) and
// claims operation 42 (its effect may have begun).
int firstStart()
{
    NivaloProvisioningConfig config;
    NivaloProvisioning provisioning;
    if (!provisioning.begin(config)) return fail("the first start didn't enrol");
    NivaloDeviceStore store;
    if (!store.begin()) return fail("store");
    uint32_t boot = 0U;
    NivaloJournal journal;
    if (store.loadBoot(&boot) != NIVALO_STORE_OK || boot != 2048U) return fail("the boot counter isn't the seed's base");
    if (store.loadJournal(&journal) != NIVALO_STORE_OK || journal.highWater != 41U || !journal.hasLast)
        return fail("the journal isn't at the seed's floor");
    if (!store.writeBoot(2049U)) return fail("couldn't advance the boot counter");
    if (!store.writeCatalog(advancedCatalog())) return fail("couldn't publish a catalog");
    journal.highWater = 42U;
    journal.seq = 42U;
    memcpy(journal.commandId, Claimed, sizeof(journal.commandId));
    journal.phase = NIVALO_PHASE_CLAIMED;
    journal.result = NivaloResult();
    if (!store.writeJournal(journal)) return fail("couldn't claim operation 42");
    return 0;
}

// A restart: the store as it was, the advanced boot counter and the claim included (never the seed again).
int restart()
{
    NivaloProvisioningConfig config;
    NivaloProvisioning provisioning;
    if (!provisioning.begin(config)) return fail("the restart wasn't admitted");
    NivaloDeviceStore store;
    if (!store.begin()) return fail("store");
    uint32_t boot = 0U;
    NivaloJournal journal;
    if (store.loadBoot(&boot) != NIVALO_STORE_OK || boot != 2049U)
        return fail("the restart changed the boot counter (re-seeded?)");
    if (store.loadJournal(&journal) != NIVALO_STORE_OK || journal.highWater != 42U ||
        journal.phase != NIVALO_PHASE_CLAIMED || strcmp(journal.commandId, Claimed) != 0)
        return fail("the restart lost the claim (re-seeded?)");
    NivaloCatalogState catalog;
    if (store.loadCatalog(&catalog) != NIVALO_STORE_OK || !sameCatalog(catalog, advancedCatalog()))
        return fail("the restart changed the published catalog (re-seeded?)");
    return 0;
}

// What a sketch could do between starts: erase the catalog record alone.
int eraseCatalog()
{
    nvs_handle_t handle;
    if (nvs_open("nivalo-dev", NVS_READWRITE, &handle) != ESP_OK) return fail("open");
    const bool erased = nvs_erase_key(handle, "catalog") == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return erased ? 0 : fail("couldn't erase the catalog record");
}

int lostRestart()
{
    NivaloProvisioningConfig config;
    NivaloProvisioning provisioning;
    provisioning.begin(config);
    return fail("a restart without its store was admitted");
}

// One start in a fresh program; firstStart tells it which start of the sandbox this is.
int start(bool firstStartOfSandbox, int (*body)())
{
    const pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0)
    {
        setenv("NIVALO_VIRTUAL_FIRST_START", firstStartOfSandbox ? "1" : "0", 1);
        _exit(body());
    }
    int status = 0;
    pid_t reaped;
    do
    {
        reaped = waitpid(child, &status, 0);
    } while (reaped < 0 && errno == EINTR);
    if (reaped != child || !WIFEXITED(status)) return -1;
    return WEXITSTATUS(status);
}
} // namespace

void setup()
{
    const char *state = getenv("NIVALO_VIRTUAL_STATE_FILE");
    if (state == NULL || getenv("NIVALO_VIRTUAL_IDENTITY") == NULL)
        exit(fail("the test needs NIVALO_VIRTUAL_STATE_FILE and NIVALO_VIRTUAL_IDENTITY"));

    // Seeds only a lenient JSON reader takes: a NUL inside the class ("command" to a C string), a repeated member.
    const char *const Lenient[] = {
        "\"seed\":{\"bootBase\":2048,\"catalogBase\":1024,\"floor\":{\"sequence\":41,"
        "\"operationId\":\"44444444-4444-4444-8444-444400000029\",\"class\":\"command\\u0000old\"}}",
        "\"seed\":{\"bootBase\":0,\"bootBase\":2048,\"catalogBase\":1024,\"floor\":null}",
    };
    for (const char *member : Lenient)
    {
        (void)unlink(state);
        if (!writeIdentity(member)) exit(fail("identity"));
        if (start(true, refusedStart) != 0) exit(fail("a lenient-only seed"));
    }

    (void)unlink(state);
    char member[512];
    snprintf(member, sizeof(member), "\"seed\":%s", Seed);
    if (!writeIdentity(member)) exit(fail("identity"));
    if (start(true, firstStart) != 0) exit(fail("first start"));
    if (start(false, restart) != 0) exit(fail("restart"));
    // nivaloVirtualExit's code for a lost store: the catalog record alone, then the whole store.
    if (start(false, eraseCatalog) != 0) exit(fail("erase the catalog"));
    if (start(false, lostRestart) != NIVALO_VIRTUAL_EXIT_STATE_LOST) exit(fail("a lost catalog record didn't end the run"));
    (void)unlink(state);
    if (start(false, lostRestart) != NIVALO_VIRTUAL_EXIT_STATE_LOST) exit(fail("a lost store didn't end the run"));
    fputs("seed runs: ok\n", stderr);
    exit(0);
}

void loop() {}

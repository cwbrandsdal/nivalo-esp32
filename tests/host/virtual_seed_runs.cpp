// A virtual device's starts within one run, through the real virtual provisioning (nivalo-platform#487, row E2):
// - the sandbox's first start enrols from the identity's seed (boot counter, journal at the floor);
// - a restart keeps the store as it is: a claim made before it, and the boot counter, are still there;
// - a restart that finds the store removed ends the run as state lost, and never seeds again.
// Each start is a fresh program (a forked child whose store nobody has opened yet), sharing the state file.
#include <Arduino.h>
#include <NivaloDeviceStore.h>
#include <NivaloProvisioning.h>
#include <NivaloVirtualBoard.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

namespace
{
const char DeviceId[] = "0d3c1d2e-1111-4222-8333-444455556666";
// Operation 42 (0x2a), claimed in the first start.
const char Claimed[] = "44444444-4444-4444-8444-44440000002a";

int fail(const char *what)
{
    fprintf(stderr, "FAILED: %s\n", what);
    return 1;
}

// The first start: enrols from the seed, then claims operation 42 (its effect may have begun).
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
    journal.highWater = 42U;
    journal.seq = 42U;
    memcpy(journal.commandId, Claimed, sizeof(journal.commandId));
    journal.phase = NIVALO_PHASE_CLAIMED;
    journal.result = NivaloResult();
    if (!store.writeJournal(journal)) return fail("couldn't claim operation 42");
    return 0;
}

// A restart: the store as it was, claim and boot counter included (the SDK advances the counter itself later).
int restart()
{
    NivaloProvisioningConfig config;
    NivaloProvisioning provisioning;
    if (!provisioning.begin(config)) return fail("the restart wasn't admitted");
    NivaloDeviceStore store;
    if (!store.begin()) return fail("store");
    uint32_t boot = 0U;
    NivaloJournal journal;
    if (store.loadBoot(&boot) != NIVALO_STORE_OK || boot != 2048U) return fail("the restart changed the boot counter");
    if (store.loadJournal(&journal) != NIVALO_STORE_OK || journal.highWater != 42U ||
        journal.phase != NIVALO_PHASE_CLAIMED || strcmp(journal.commandId, Claimed) != 0)
        return fail("the restart lost the claim (re-seeded?)");
    return 0;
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

int lostRestart()
{
    NivaloProvisioningConfig config;
    NivaloProvisioning provisioning;
    provisioning.begin(config);
    return fail("a restart without a store was admitted");
}
} // namespace

void setup()
{
    const char *state = getenv("NIVALO_VIRTUAL_STATE_FILE");
    const char *identity = getenv("NIVALO_VIRTUAL_IDENTITY");
    if (state == NULL || identity == NULL) exit(fail("the test needs NIVALO_VIRTUAL_STATE_FILE and NIVALO_VIRTUAL_IDENTITY"));
    (void)unlink(state);
    FILE *file = fopen(identity, "w");
    if (file == NULL) exit(fail("identity"));
    fprintf(file,
            "{\"deviceId\":\"%s\",\"mqttHost\":\"mqtt.nivalo.io\",\"mqttPort\":8883,"
            "\"mqttClientId\":\"device-0d3c1d2e111142228333444455556666\","
            "\"mqttUsername\":\"device-0d3c1d2e111142228333444455556666\","
            "\"seed\":{\"bootBase\":2048,\"catalogBase\":1024,\"floor\":{\"sequence\":41,"
            "\"operationId\":\"44444444-4444-4444-8444-444400000029\",\"class\":\"command\"}}}",
            DeviceId);
    fclose(file);

    if (start(true, firstStart) != 0) exit(fail("first start"));
    if (start(false, restart) != 0) exit(fail("restart"));
    (void)unlink(state);
    // nivaloVirtualExit's code for a lost store.
    if (start(false, lostRestart) != NIVALO_VIRTUAL_EXIT_STATE_LOST) exit(fail("a lost store didn't end the run"));
    fputs("seed runs: ok\n", stderr);
    exit(0);
}

void loop() {}

// Settings without a network (README, "Settings"; protocol v1.2 section 20.4 step 4): a claimed board that restarts
// with no Wi-Fi or no network time has the values it kept in its variables on the line after Nivalo.begin(). The
// first start (a forked child, as in virtual_seed_runs.cpp) enrols the device and stores a set; the second, this
// program's own sketch, runs the starter API with no MQTT relay, so nothing reaches a network. Built on the v1.2
// virtual library (the v1.1 one has no settings).
#include <Arduino.h>
#include <Nivalo.h>
#include <NivaloDeviceStore.h>
#include <NivaloProvisioning.h>
#include <NivaloSettings.h>

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

namespace
{
const char DeviceId[] = "0d3c1d2e-1111-4222-8333-444455557777";

float interval = 60;
String mode = "eco";

int fail(const char *what)
{
    fprintf(stderr, "FAILED: %s\n", what);
    fflush(stderr);
    return 1;
}

bool writeIdentity()
{
    FILE *file = fopen(getenv("NIVALO_VIRTUAL_IDENTITY"), "w");
    if (file == NULL) return false;
    fprintf(file,
            "{\"deviceId\":\"%s\",\"mqttHost\":\"mqtt.nivalo.io\",\"mqttPort\":8883,"
            "\"mqttClientId\":\"device-0d3c1d2e111142228333444455557777\","
            "\"mqttUsername\":\"device-0d3c1d2e111142228333444455557777\"}",
            DeviceId);
    return fclose(file) == 0;
}

// The first start: enrolled, the device takes a set (interval 120.5, mode "fast") and writes it.
int storeSet()
{
    NivaloProvisioningConfig config;
    NivaloProvisioning provisioning;
    if (!provisioning.begin(config)) return fail("the first start didn't enrol");
    NivaloDeviceStore store;
    if (!store.begin()) return fail("store");
    float sketchInterval = 60;
    String sketchMode = "eco";
    NivaloSettings settings;
    if (settings.declare("interval", NIVALO_SETTING_IS_FLOAT, &sketchInterval, NAN, NAN, NULL, NULL) !=
            NIVALO_SETTING_DECLARED ||
        settings.declare("mode", NIVALO_SETTING_IS_STRING, &sketchMode, NAN, NAN, NULL, NULL) != NIVALO_SETTING_DECLARED ||
        !settings.prepare())
        return fail("declarations");
    settings.start(store, DeviceId);
    settings.catalog(1U);
    NivaloSettingsSet set;
    set.cat = 1U;
    set.rev = 7U;
    set.count = 2U;
    set.entries[0].name = "interval";
    set.entries[0].type = NIVALO_SETTING_NUMBER;
    set.entries[0].number = 120500000;
    set.entries[1].name = "mode";
    set.entries[1].type = NIVALO_SETTING_TEXT;
    set.entries[1].text = "fast";
    set.entries[1].textLength = 4U;
    if (settings.check(set) != NIVALO_SETTINGS_WRITE || settings.write() != NIVALO_SETTINGS_WRITTEN)
        return fail("the set wasn't stored");
    return 0;
}

int startChild(int (*body)())
{
    const pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0)
    {
        setenv("NIVALO_VIRTUAL_FIRST_START", "1", 1);
        _exit(body());
    }
    int status = 0;
    pid_t reaped;
    do
    {
        reaped = waitpid(child, &status, 0);
    } while (reaped < 0 && errno == EINTR);
    return reaped == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
} // namespace

void setup()
{
    const char *state = getenv("NIVALO_VIRTUAL_STATE_FILE");
    if (state == NULL || getenv("NIVALO_VIRTUAL_IDENTITY") == NULL)
        _exit(fail("the test needs NIVALO_VIRTUAL_STATE_FILE and NIVALO_VIRTUAL_IDENTITY"));
    (void)unlink(state);
    if (!writeIdentity()) _exit(fail("identity"));
    if (startChild(storeSet) != 0) _exit(fail("the first start"));

    // The restart: the starter API, its variables at their defaults, and no network to reach.
    setenv("NIVALO_VIRTUAL_FIRST_START", "0", 1);
    if (!Nivalo.setting("interval", interval) || !Nivalo.setting("mode", mode)) _exit(fail("declared"));
    if (!Nivalo.begin()) _exit(fail("begin"));
    if (interval != 120.5f || mode != "fast")
    {
        fprintf(stderr, "after begin(): interval %g, mode %s\n", (double)interval, mode.c_str());
        _exit(fail("the variables held the defaults after begin()"));
    }
    fputs("settings offline: ok\n", stderr);
    fflush(stderr);
    _exit(0);
}

void loop() {}

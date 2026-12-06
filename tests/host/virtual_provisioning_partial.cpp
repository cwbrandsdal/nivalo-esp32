// The virtual provisioning never re-seeds a store that has held this device's history (review of #131): the device
// enrols on a fresh first start, then loses records (NIVALO_TEST_LOSE: "boot", its boot counter; "both", the boot
// counter and the journal), and a second begin() in the same program must end the run as state lost instead of
// writing boot 0 (which could repeat an epoch and lose the replay history). The test passes when the program says the
// stored state is gone after it enrolled; "re-seeded" means the defect is back.
#include <Arduino.h>
#include <NivaloProvisioning.h>
#include <nvs.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <thread>

void setup()
{
    const char *state = getenv("NIVALO_VIRTUAL_STATE_FILE");
    const char *identity = getenv("NIVALO_VIRTUAL_IDENTITY");
    if (state == NULL || identity == NULL)
    {
        fputs("the test needs NIVALO_VIRTUAL_STATE_FILE and NIVALO_VIRTUAL_IDENTITY\n", stderr);
        exit(1);
    }
    // A fresh store (nothing has opened it yet in this program) and the identity the platform would write.
    (void)unlink(state);
    FILE *file = fopen(identity, "w");
    if (file == NULL) exit(1);
    fputs("{\"deviceId\":\"0d3c1d2e-1111-4222-8333-444455556666\",\"mqttHost\":\"mqtt.nivalo.io\",\"mqttPort\":8883,"
          "\"mqttClientId\":\"device-0d3c1d2e111142228333444455556666\","
          "\"mqttUsername\":\"device-0d3c1d2e111142228333444455556666\"}",
          file);
    fclose(file);

    NivaloProvisioningConfig config;
    const char *mode = getenv("NIVALO_TEST_LOSE");
    if (mode != NULL && strcmp(mode, "none-concurrent") == 0)
    {
        // Two begin() calls at once on a fresh store: one enrols, the other finds the device's history; both are ready.
        NivaloProvisioning one;
        NivaloProvisioning two;
        bool twoReady = false;
        std::thread other([&]() { twoReady = two.begin(config); });
        const bool oneReady = one.begin(config);
        other.join();
        fputs(oneReady && twoReady ? "both ready\n" : "a concurrent begin() failed\n", stderr);
        exit(oneReady && twoReady ? 0 : 1);
    }
    NivaloProvisioning first;
    if (!first.begin(config))
    {
        fputs("the fresh enrolment failed\n", stderr);
        exit(1);
    }
    // The test passes only after this line: a failed first enrolment can't pass for the refusal below.
    fputs("enrolled\n", stderr);
    fflush(stderr);
    // Records are lost.
    const char *lose = getenv("NIVALO_TEST_LOSE");
    const bool both = lose != NULL && strcmp(lose, "both") == 0;
    nvs_handle_t handle;
    if (nvs_open("nivalo-dev", NVS_READWRITE, &handle) != ESP_OK || nvs_erase_key(handle, "boot") != ESP_OK ||
        (both && nvs_erase_key(handle, "journal") != ESP_OK))
    {
        fputs("couldn't remove the records\n", stderr);
        exit(1);
    }
    nvs_close(handle);
    NivaloProvisioning second;
    second.begin(config);
    fputs("re-seeded: a partial store was admitted\n", stderr);
    exit(1);
}

void loop() {}

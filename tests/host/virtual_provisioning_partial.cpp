// The virtual provisioning never re-seeds a partial protocol store (review of #131): the device enrols on a fresh
// first start, its boot counter is then lost, and a second begin() in the same program must end the run as state
// lost instead of writing boot 0 beside the surviving journal (which could repeat an epoch). The test passes when
// the program says the stored state is gone; "re-seeded" means the defect is back.
#include <Arduino.h>
#include <NivaloProvisioning.h>
#include <nvs.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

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
    NivaloProvisioning first;
    if (!first.begin(config))
    {
        fputs("the fresh enrolment failed\n", stderr);
        exit(1);
    }
    // The boot counter is lost; the journal survives.
    nvs_handle_t handle;
    if (nvs_open("nivalo-dev", NVS_READWRITE, &handle) != ESP_OK || nvs_erase_key(handle, "boot") != ESP_OK)
    {
        fputs("couldn't remove the boot counter\n", stderr);
        exit(1);
    }
    nvs_close(handle);
    NivaloProvisioning second;
    second.begin(config);
    fputs("re-seeded: a partial store was admitted\n", stderr);
    exit(1);
}

void loop() {}

// Starter sketch of the Nivalo PlatformIO template: claims the board, brings it online and keeps it
// connected. The environment, firmware trust, firmware identity and board pins come from the build
// profile (platformio.ini), never from this file.
#include <Arduino.h>
#include <NivaloBuildProfile.h>

// Claiming and TLS run on the loop task here and need more than its default 8 KB of stack (the same
// 24 KB the Esp32Only example sets with ARDUINO_LOOP_STACK_SIZE).
SET_LOOP_TASK_STACK_SIZE(24 * 1024);

NivaloProvisioning provisioning;
NivaloDevice device;

// A start that failed for a temporary reason (out of memory) is retried after 30 s. A permanent
// failure is retried only after provisioning changed something. The library prints the reason.
static const unsigned long DeviceStartRetryMs = 30000UL;
unsigned long deviceStartAttemptAt = 0;
bool deviceStartAttempted = false;
bool deviceStarted = false;
bool deviceStartAbandoned = false;

void setup()
{
    Serial.begin(115200);
    NivaloProvisioningConfig config;
    nivaloApplyBuildProfile(config);
    provisioning.begin(config);
}

void loop()
{
    provisioning.loop();
    if (!provisioning.ready()) deviceStartAbandoned = false;
    if (provisioning.ready() && !deviceStarted && !deviceStartAbandoned &&
        (!deviceStartAttempted || millis() - deviceStartAttemptAt >= DeviceStartRetryMs))
    {
        deviceStartAttempted = true;
        deviceStartAttemptAt = millis();
        NivaloDeviceConfig config;
        nivaloApplyBuildProfile(config.mqtt, provisioning.credentials());
        deviceStarted = device.begin(config);
        deviceStartAbandoned = !deviceStarted && device.startResult() == NIVALO_START_PERMANENT;
    }
    if (!deviceStarted)
    {
        delay(2);
        return;
    }
    device.loop();
}

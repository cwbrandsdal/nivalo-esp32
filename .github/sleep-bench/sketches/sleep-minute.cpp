// Bench, sleep (TEMPORARY, #157): one reading per wake, and a minute's sleep asked on every pass. Before each sleep
// the console's "sleep: awake ..." line gives the marks of the path from wake to sleep.
#include <Nivalo.h>

RTC_DATA_ATTR static uint32_t wakes = 0;

void setup()
{
    wakes++;
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    static bool reported = false;
    if (!reported && Nivalo.connected()) reported = Nivalo.telemetry("wakes", (double)wakes);
    Nivalo.sleepFor(60);
}

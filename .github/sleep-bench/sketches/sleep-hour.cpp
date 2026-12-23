// Bench, sleep (TEMPORARY, #157): an hour's sleep, for the slow clock's error. Once online after each wake it says
// when the wake was in UTC; the console's sleep line before gave the sleep's start and its timer.
#include <Nivalo.h>
#include <sys/time.h>

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    static bool told = false;
    if (!told && Nivalo.connected())
    {
        told = true;
        struct timeval now;
        gettimeofday(&now, NULL);
        const long long utcMs = (long long)now.tv_sec * 1000LL + (long long)(now.tv_usec / 1000);
        const unsigned long sinceStart = millis();
        char line[120];
        snprintf(line, sizeof(line), "bench: woke at %lld ms UTC (%lu ms before this line)", utcMs - (long long)sinceStart,
                 sinceStart);
        Nivalo.log(line);
        (void)Nivalo.telemetry("awake_ms", (double)sinceStart, "ms");
    }
    Nivalo.sleepFor(3600);
}

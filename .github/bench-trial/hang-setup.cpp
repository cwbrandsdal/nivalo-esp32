// Bench, updates on trial: a version that hangs in setup() and never starts the SDK, feeding nothing. Only the RTC
// watchdog armed at program start ends it. Expected: after about 360 s the board restarts, the boot loader goes
// back, and the job ends failed / went_back with reason watchdog.
#include <Nivalo.h>

void setup()
{
    for (;;)
    {
        delay(1000);
    }
}

void loop() { Nivalo.loop(); }

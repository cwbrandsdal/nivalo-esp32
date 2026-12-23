// Bench, updates on trial: a version whose loop() hangs after 5 s, without yielding. The SDK's own task still
// runs and is welcomed, but loop() never shows 10 s of progress. Expected: after 300 s the board goes back, and the
// job ends failed / went_back with reason self_check.
#include <Nivalo.h>

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.begin();
}

void loop()
{
    if (millis() > 5000UL)
    {
        for (;;)
        {
        }
    }
    Nivalo.loop();
}

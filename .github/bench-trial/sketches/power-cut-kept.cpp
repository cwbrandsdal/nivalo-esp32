// Bench, updates on trial: Hello again, for a power cut by hand right after the console says the new version is
// kept. Expected: the job ends succeeded with confirmed (after the restart, if the cut came before the result went
// out), and the board keeps this version.
#include <Nivalo.h>

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }

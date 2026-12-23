// Bench, updates on trial: a version that is fine. Hello: kept once Nivalo has welcomed it and loop() has run for
// 10 s of that connection.
#include <Nivalo.h>

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }

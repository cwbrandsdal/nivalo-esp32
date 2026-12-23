// Bench, updates on trial: a version that crashes in setup(), right after it starts the SDK. Expected: the panic
// restarts the board, the boot loader goes back, and the job ends failed / went_back with reason reset.
#include <Nivalo.h>

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.begin();
    delay(2000);
    volatile int *nowhere = nullptr;
    *nowhere = 42;
}

void loop() { Nivalo.loop(); }

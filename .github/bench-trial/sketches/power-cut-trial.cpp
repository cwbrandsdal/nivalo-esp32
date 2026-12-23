// Bench, updates on trial: a version whose own check says yes only 120 s after its start, so that the power can be
// cut by hand while it is on trial. Expected after the cut: the boot loader goes back, and the job ends failed /
// went_back with reason reset.
#include <Nivalo.h>

static NivaloTrial checkAfterTwoMinutes()
{
    return millis() > 120000UL ? NivaloTrial::Good : NivaloTrial::Wait;
}

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.onTrial(checkAfterTwoMinutes);
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }

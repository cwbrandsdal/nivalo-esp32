// Bench, updates on trial: a version whose own check says yes, 20 s after its start.
#include <Nivalo.h>

static NivaloTrial checkAfterAWhile()
{
    return millis() > 20000UL ? NivaloTrial::Good : NivaloTrial::Wait;
}

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.onTrial(checkAfterAWhile);
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }

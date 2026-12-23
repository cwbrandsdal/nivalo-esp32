// Bench, updates on trial: a version whose own check says no. Expected: the board goes back at once, and the job
// ends failed / went_back with reason self_check.
#include <Nivalo.h>

static NivaloTrial sayNo()
{
    Nivalo.log("bench: the trial's check says no");
    return NivaloTrial::GoBack;
}

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.onTrial(sayNo);
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }

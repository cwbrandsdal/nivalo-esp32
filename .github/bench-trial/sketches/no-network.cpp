// Bench, updates on trial: a version that can't connect. It drops the station whenever it joins, so the device
// never gets to Nivalo. Expected: after 300 s the board goes back, and the job ends failed / went_back with reason
// no_server.
#include <Nivalo.h>
#include <WiFi.h>

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.begin();
}

void loop()
{
    if (WiFi.status() == WL_CONNECTED) WiFi.disconnect(false, false);
    Nivalo.loop();
}

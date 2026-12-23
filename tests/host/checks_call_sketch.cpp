// A function called as Nivalo calls it (checks_call.txt), through the SDK's own dispatcher and checks: setFan
// {"on": true or false} drives GPIO4 and answers ok; a call without "on" fails with the sketch's words.
#include <Nivalo.h>

NivaloReply setFan(NivaloArgs args)
{
    bool on = false;
    if (!args.getBool("on", on)) return NivaloReply::fail("on must be true or false");
    digitalWrite(4, on ? HIGH : LOW);
    return NivaloReply::ok();
}

void setup()
{
    pinMode(4, OUTPUT);
    digitalWrite(4, LOW);
    Nivalo.function("setFan", setFan, NivaloFunctionOptions("Fan", NivaloDanger::Operational));
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }

// A setting of a type Nivalo.setting() doesn't take: the build must fail, in the SDK's own words.
#include <Nivalo.h>

unsigned int count = 3;

void setup()
{
    Nivalo.setting("count", count);
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }

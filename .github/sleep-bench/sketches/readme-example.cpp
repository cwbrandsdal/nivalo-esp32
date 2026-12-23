// Bench, sleep (TEMPORARY, #157): the SDK README's example ("Sleep"), word for word below the two lines it leaves
// to the sketch: the include and readTemperature() (the chip's own sensor).
#include <Nivalo.h>

static float readTemperature() { return temperatureRead(); }

void setup() {
    Nivalo.begin();
    Nivalo.telemetry("temperature", readTemperature(), "C");  // once per wake
    Nivalo.sleepFor(15 * 60);                                 // back in 15 minutes
}

void loop() { Nivalo.loop(); }

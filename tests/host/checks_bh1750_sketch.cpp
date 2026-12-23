// The BH1750 model through BH1750, unchanged (checks_bh1750*.txt): the library's BH1750test example, each reading
// reported to Nivalo once the device is online. BH1750_ONETIME=1 builds its BH1750onetime example instead, as it is: it
// waits with yield() until measurementReady(true), the longest time, says the measurement is ready. With
// BH1750_TYPICAL=1 it waits for measurementReady() at its default, the typical time.
#include <BH1750.h>
#include <Nivalo.h>
#include <Wire.h>

#if !defined(BH1750_ONETIME)
#define BH1750_ONETIME 0
#endif

BH1750 lightMeter;

#if BH1750_ONETIME
#if defined(BH1750_TYPICAL)
#define MAX_WAIT false
#else
#define MAX_WAIT true
#endif

void setup()
{
    Serial.begin(9600);
    Wire.begin();
    lightMeter.begin(BH1750::ONE_TIME_HIGH_RES_MODE);
    Serial.println(F("BH1750 One-Time Test"));
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    while (!lightMeter.measurementReady(MAX_WAIT))
    {
        yield();
    }
    float lux = lightMeter.readLightLevel();
    if (Nivalo.connected()) Nivalo.telemetry("light", lux, "lx");
    lightMeter.configure(BH1750::ONE_TIME_HIGH_RES_MODE);
}
#else
void setup()
{
    Serial.begin(9600);
    Wire.begin();
    lightMeter.begin();
    Serial.println(F("BH1750 Test begin"));
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    float lux = lightMeter.readLightLevel();
    if (Nivalo.connected()) Nivalo.telemetry("light", lux, "lx");
    delay(1000);
}
#endif

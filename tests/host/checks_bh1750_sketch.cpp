// The BH1750 model through BH1750, unchanged (checks_bh1750*.txt): the library's BH1750test example, each reading
// reported to Nivalo once the device is online.
#include <BH1750.h>
#include <Nivalo.h>
#include <Wire.h>

BH1750 lightMeter;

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

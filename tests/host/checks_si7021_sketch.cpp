// The Si7021 model through Adafruit Si7021, unchanged (checks_si7021*.txt): the library's si7021 example, heater
// toggle included, each reading reported to Nivalo once the device is online.
#include "Adafruit_Si7021.h"
#include <Nivalo.h>

bool enableHeater = false;
uint8_t loopCnt = 0;

Adafruit_Si7021 sensor = Adafruit_Si7021();

void setup()
{
    Serial.begin(115200);
    while (!Serial)
    {
        delay(10);
    }
    Serial.println("Si7021 test!");
    if (!sensor.begin())
    {
        Serial.println("Did not find Si7021 sensor!");
        while (true)
            ;
    }
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    const float humidity = sensor.readHumidity();
    const float temperature = sensor.readTemperature();
    if (Nivalo.connected())
    {
        Nivalo.telemetry("humidity", humidity, "%RH");
        Nivalo.telemetry("temperature", temperature, "C");
        Nivalo.telemetry("model", sensor.getModel() == SI_7021 && sensor.getRevision() == 2 ? 1 : 0);
    }
    delay(1000);

    // Toggle heater enabled state every 30 seconds
    // An ~1.8 degC temperature increase can be noted when heater is enabled
    if (++loopCnt == 30)
    {
        enableHeater = !enableHeater;
        sensor.heater(enableHeater);
        loopCnt = 0;
    }
}

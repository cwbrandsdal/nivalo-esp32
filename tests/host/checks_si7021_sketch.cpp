// The Si7021 model through Adafruit Si7021, unchanged (checks_si7021*.txt): the library's si7021 example, heater
// toggle included, each reading reported to Nivalo once the device is online. Also the type bits of the raw words,
// which a driver of one's own may check.
#include "Adafruit_Si7021.h"
#include <Nivalo.h>

bool enableHeater = false;
uint8_t loopCnt = 0;

Adafruit_Si7021 sensor = Adafruit_Si7021();

// A measurement's low two bits: binary 10 for humidity (0xF5), 00 for temperature (0xF3).
int typeBits(uint8_t command, uint32_t waitMs)
{
    Wire.beginTransmission(0x40);
    Wire.write(command);
    if (Wire.endTransmission() != 0) return -1;
    delay(waitMs);
    if (Wire.requestFrom(0x40, 3) != 3) return -1;
    (void)Wire.read();
    return Wire.read() & 3;
}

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
        Nivalo.telemetry("humidity_bits", typeBits(0xF5, 25));
        Nivalo.telemetry("temperature_bits", typeBits(0xF3, 12));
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

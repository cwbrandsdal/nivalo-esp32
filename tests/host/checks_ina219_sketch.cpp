// The INA219 model through Adafruit INA219, unchanged (checks_ina219*.txt): the library's getcurrent example, each
// reading reported to Nivalo once the device is online.
#include <Adafruit_INA219.h>
#include <Nivalo.h>
#include <Wire.h>

Adafruit_INA219 ina219;

void setup(void)
{
    Serial.begin(115200);
    while (!Serial)
    {
        delay(1);
    }
    Serial.println("Hello!");
    if (!ina219.begin())
    {
        Serial.println("Failed to find INA219 chip");
        while (1)
        {
            delay(10);
        }
    }
    Serial.println("Measuring voltage and current with INA219 ...");
    Nivalo.begin();
}

void loop(void)
{
    Nivalo.loop();
    float shuntvoltage = 0;
    float busvoltage = 0;
    float current_mA = 0;
    float loadvoltage = 0;
    float power_mW = 0;

    shuntvoltage = ina219.getShuntVoltage_mV();
    busvoltage = ina219.getBusVoltage_V();
    current_mA = ina219.getCurrent_mA();
    power_mW = ina219.getPower_mW();
    loadvoltage = busvoltage + (shuntvoltage / 1000);

    if (Nivalo.connected())
    {
        Nivalo.telemetry("shunt", shuntvoltage, "mV");
        Nivalo.telemetry("bus", busvoltage, "V");
        Nivalo.telemetry("load", loadvoltage, "V");
        Nivalo.telemetry("current", current_mA, "mA");
        Nivalo.telemetry("power", power_mW, "mW");
    }

    delay(2000);
}

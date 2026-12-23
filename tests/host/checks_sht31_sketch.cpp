// The SHT31 model through Adafruit SHT31, unchanged (checks_sht31*.txt): the library's SHT31test example, heater
// toggle included, each reading reported to Nivalo once the device is online.
#include <Arduino.h>
#include <Nivalo.h>
#include <Wire.h>

#include "Adafruit_SHT31.h"

bool enableHeater = false;
uint8_t loopCnt = 0;

Adafruit_SHT31 sht31 = Adafruit_SHT31();

void setup()
{
    Serial.begin(9600);
    while (!Serial)
        delay(10); // will pause Zero, Leonardo, etc until serial console opens
    Serial.println("SHT31 test");
    if (!sht31.begin(0x44))
    { // Set to 0x45 for alternate i2c addr
        Serial.println("Couldn't find SHT31");
        while (1) delay(1);
    }
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    float t = sht31.readTemperature();
    float h = sht31.readHumidity();

    if (Nivalo.connected())
    {
        if (!isnan(t)) Nivalo.telemetry("temperature", t, "C");
        if (!isnan(h)) Nivalo.telemetry("humidity", h, "%RH");
        Nivalo.telemetry("heater", sht31.isHeaterEnabled() ? 1 : 0);
    }
    delay(1000);

    // Toggle heater enabled state every 30 seconds
    // An ~3.0 degC temperature increase can be noted when heater is enabled
    if (loopCnt >= 30)
    {
        enableHeater = !enableHeater;
        sht31.heater(enableHeater);
        loopCnt = 0;
    }
    loopCnt++;
}

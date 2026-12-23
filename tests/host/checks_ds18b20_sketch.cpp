// The DS18B20 model through DallasTemperature, unchanged, on the virtual board's OneWire (checks_ds18b20*.txt): the
// library's Simple example, each reading reported to Nivalo once the device is online. DS18B20_EARLY=1 builds it wrong
// on purpose, as a check must notice: 9 bits, and each reading taken at once after asking for a conversion.
#include <DallasTemperature.h>
#include <Nivalo.h>
#include <OneWire.h>

#if !defined(DS18B20_EARLY)
#define DS18B20_EARLY 0
#endif

// Data wire is plugged into port 2 on the Arduino
#define ONE_WIRE_BUS 2

// Setup a oneWire instance to communicate with any OneWire devices (not just Maxim/Dallas temperature ICs)
OneWire oneWire(ONE_WIRE_BUS);

// Pass our oneWire reference to Dallas Temperature.
DallasTemperature sensors(&oneWire);

void setup(void)
{
    Serial.begin(9600);
    Serial.println("Dallas Temperature IC Control Library Demo");
    sensors.begin();
#if DS18B20_EARLY
    sensors.setResolution(9);
    sensors.setWaitForConversion(false);
#endif
    Nivalo.begin();
}

void loop(void)
{
    Nivalo.loop();
#if DS18B20_EARLY
    if (!Nivalo.connected()) return;
#endif
    sensors.requestTemperatures(); // Send the command to get temperatures
#if !DS18B20_EARLY
    delay(1500);
#endif
    float tempC = sensors.getTempCByIndex(0);
    if (tempC != DEVICE_DISCONNECTED_C && Nivalo.connected()) Nivalo.telemetry("temperature", tempC, "C");
#if DS18B20_EARLY
    delay(1000);
#endif
}

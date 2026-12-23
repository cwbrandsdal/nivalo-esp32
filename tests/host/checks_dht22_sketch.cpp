// The DHT22 model through DHT sensor library, unchanged (checks_dht22*.txt): the library's DHTtester example, each
// reading reported to Nivalo once the device is online.
#include "DHT.h"
#include <Nivalo.h>

#define DHTPIN 2 // Digital pin connected to the DHT sensor

#define DHTTYPE DHT22 // DHT 22  (AM2302), AM2321

DHT dht(DHTPIN, DHTTYPE);

void setup()
{
    Serial.begin(9600);
    Serial.println(F("DHTxx test!"));
    dht.begin();
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    // Wait a few seconds between measurements.
    delay(2000);

    // Reading temperature or humidity takes about 250 milliseconds!
    // Sensor readings may also be up to 2 seconds 'old' (its a very slow sensor)
    float h = dht.readHumidity();
    // Read temperature as Celsius (the default)
    float t = dht.readTemperature();
    // Read temperature as Fahrenheit (isFahrenheit = true)
    float f = dht.readTemperature(true);

    // Check if any reads failed and exit early (to try again).
    if (isnan(h) || isnan(t) || isnan(f))
    {
        Serial.println(F("Failed to read from DHT sensor!"));
        return;
    }

    if (Nivalo.connected())
    {
        Nivalo.telemetry("humidity", h, "%RH");
        Nivalo.telemetry("temperature", t, "C");
        Nivalo.telemetry("heat_index", dht.computeHeatIndex(t, h, false), "C");
    }
}

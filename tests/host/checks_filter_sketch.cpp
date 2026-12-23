// A BME280 in normal mode with the IIR filter at 16 (checks_filter.txt): GPIO4 goes high above 35 C. A step from 20
// to 40 C reaches the driver over many conversions, so the pin stays low for a while after the step.
#include <Adafruit_BME280.h>
#include <Nivalo.h>

Adafruit_BME280 bme;

void setup()
{
    pinMode(4, OUTPUT);
    digitalWrite(4, LOW);
    bme.begin(0x76);
    bme.setSampling(Adafruit_BME280::MODE_NORMAL, Adafruit_BME280::SAMPLING_X1, Adafruit_BME280::SAMPLING_X1,
                    Adafruit_BME280::SAMPLING_X1, Adafruit_BME280::FILTER_X16, Adafruit_BME280::STANDBY_MS_0_5);
}

void loop()
{
    digitalWrite(4, bme.readTemperature() > 35.0f ? HIGH : LOW);
    delay(10);
}

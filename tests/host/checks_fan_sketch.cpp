// The fan example of checks (README, "Checks"; checks_fan.txt): a BME280 read once at the start and then every
// minute, a fan on GPIO4 that runs above 26 °C, and the fan's state reported on every change. The Adafruit library is
// the real one, unchanged, on the virtual board's Wire. FAN_BROKEN builds it wrong on purpose, as a check must
// notice: 1 the threshold (28 °C), 2 the pin (GPIO5), 3 the sensor never read.
#include <Adafruit_BME280.h>
#include <Nivalo.h>

#if !defined(FAN_BROKEN)
#define FAN_BROKEN 0
#endif

constexpr int fanPin = FAN_BROKEN == 2 ? 5 : 4;
constexpr float fanAboveC = FAN_BROKEN == 1 ? 28.0f : 26.0f;
constexpr uint32_t readEveryMs = 60UL * 1000UL;

Adafruit_BME280 bme;
bool sensorFound = false;
uint32_t sampledAtMs = 0;
bool fanOn = false;
bool fanReported = false;
bool fanReportedOn = false;

// A reading, and the fan as it says.
void sample()
{
    sampledAtMs = millis();
    if (!sensorFound) return;
#if FAN_BROKEN == 3
    const float celsius = 20.0f;
#else
    const float celsius = bme.readTemperature();
#endif
    fanOn = celsius > fanAboveC;
    digitalWrite(fanPin, fanOn ? HIGH : LOW);
}

void setup()
{
    sensorFound = bme.begin(0x76);
    pinMode(fanPin, OUTPUT);
    sample();  // the first reading sets the fan from the start
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    // The state goes out once Nivalo is there, and again after every change.
    if (!fanReported || fanReportedOn != fanOn)
    {
        if (Nivalo.state("fan", fanOn ? "true" : "false"))
        {
            fanReported = true;
            fanReportedOn = fanOn;
        }
    }
    if (millis() - sampledAtMs >= readEveryMs) sample();
}

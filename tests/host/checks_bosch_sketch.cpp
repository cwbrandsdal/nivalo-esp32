// The BME280 and BMP280 models through the real Adafruit drivers (checks_bosch.txt): a BME280 at 0x76 in normal mode
// (the driver's default) and a BMP280 at 0x77 in forced mode, read every second, each value reported as a state
// when it changes. The checks set both chips to the ends of every range and between, and expect what the drivers
// compute to the file's value within the chips' resolution.
#include <Adafruit_BME280.h>
#include <Adafruit_BMP280.h>
#include <Nivalo.h>

#include <map>
#include <string>

Adafruit_BME280 room;
Adafruit_BMP280 box;
bool found = false;
bool first = true;
uint32_t readAtMs = 0;
std::map<std::string, std::string> sent;

void report(const char *name, float value)
{
    char text[32];
    snprintf(text, sizeof(text), "%.3f", value);
    if (sent[name] == text) return;
    if (Nivalo.state(name, text)) sent[name] = text;
}

void setup()
{
    found = room.begin(0x76) && box.begin(0x77);
    box.setSampling(Adafruit_BMP280::MODE_FORCED, Adafruit_BMP280::SAMPLING_X2, Adafruit_BMP280::SAMPLING_X16,
                    Adafruit_BMP280::FILTER_OFF, Adafruit_BMP280::STANDBY_MS_1);
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    if (!Nivalo.connected() || (!first && millis() - readAtMs < 1000)) return;
    first = false;
    readAtMs = millis();
    if (!found)
    {
        (void)Nivalo.state("found", "false");
        return;
    }
    report("room_t", room.readTemperature());
    report("room_h", room.readHumidity());
    report("room_p", room.readPressure() / 100.0f);
    if (!box.takeForcedMeasurement()) return;
    report("box_t", box.readTemperature());
    report("box_p", box.readPressure() / 100.0f);
}

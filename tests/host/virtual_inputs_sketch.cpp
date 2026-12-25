// Inputs while a virtual board runs (README, "Inputs"; verify_inputs.py drives it over the board channel, wired by
// inputs_wiring.txt): a BME280 at 0x76, a button on GPIO 5 (INPUT_PULLUP), a fan on GPIO 4 that runs above 26 C or
// while the button is held (low), and GPIO 3's voltage. setup() prints what the board starts with; loop() prints a line
// on every change. A new voltage on GPIO 2 restarts the board (ESP.restart()), so the test sees what the next start
// begins with. Its own sketch, without the SDK: the inputs are the board's.
#include <Adafruit_BME280.h>
#include <Arduino.h>

#include <math.h>

namespace
{
const int FanPin = 4;
const int ButtonPin = 5;
const int SoilPin = 3;
const int RestartPin = 2;

Adafruit_BME280 bme;
float room = NAN;
int button = -1;
uint32_t soil = 0U;
uint32_t restartAt = 0U;
} // namespace

void setup()
{
    Serial.begin(115200);
    pinMode(ButtonPin, INPUT_PULLUP);
    pinMode(FanPin, OUTPUT);
    const bool found = bme.begin(0x76);
    // The first conversion in normal mode (113 ms at the library's oversampling).
    delay(150);
    room = found ? bme.readTemperature() : NAN;
    button = digitalRead(ButtonPin);
    soil = analogReadMilliVolts(SoilPin);
    restartAt = analogReadMilliVolts(RestartPin);
    Serial.printf("start room %.2f C button %d soil %u mV\n", room, button, (unsigned)soil);
}

void loop()
{
    delay(10);
    const float now = bme.readTemperature();
    if (!(fabsf(now - room) < 0.005f))
    {
        room = now;
        Serial.printf("room %.2f C\n", room);
    }
    const int pressed = digitalRead(ButtonPin);
    if (pressed != button)
    {
        button = pressed;
        Serial.printf("button %d\n", button);
    }
    const uint32_t millivolts = analogReadMilliVolts(SoilPin);
    if (millivolts != soil)
    {
        soil = millivolts;
        Serial.printf("soil %u mV\n", (unsigned)soil);
    }
    digitalWrite(FanPin, room > 26.0f || button == 0 ? HIGH : LOW);
    if (analogReadMilliVolts(RestartPin) != restartAt)
    {
        Serial.printf("restart\n");
        ESP.restart();
    }
}

// When things happen in a check (checks/grammar.md), one sketch per TIMING:
// 1 setup() pulses GPIO4 and reads a BME280's data at 0, before any wait (checks_setup.txt): both count.
// 2 GPIO4 copies GPIO3 once, after delay(100) (checks_advance.txt): it reads the input the file set at 100 ms.
// 3 The same after a busy wait on millis() up to 100 ms (checks_spin.txt): the file's input at 50 ms arrives in time.
// 4 GPIO4 is the sketch's output, high from 10 ms, while the file drives it (checks_driven.txt, checks_released.txt).
// 5 A fade with a callback, which is an interrupt on the board (checks_fade.txt).
// 6 Reports clock = 1767225601 once connected (checks_exact.txt): no tolerance means exactly equal.
// 7 GPIO5 is an open-drain output with its pull-up, released (HIGH), and GPIO4 copies what it reads every 10 ms
//   (checks_open_drain.txt): the file's level on the released pad wins over the pull until it is released.
#include <Nivalo.h>
#include <Wire.h>
#include <driver/gpio.h>

#if !defined(TIMING)
#error "Select TIMING"
#endif

#if TIMING == 5
bool faded = false;
void onFade() { faded = true; }
#endif

void setup()
{
#if TIMING == 1
    Wire.begin();
    Wire.beginTransmission(0x76);
    Wire.write(0xF7);
    Wire.endTransmission();
    Wire.requestFrom(0x76, 8);
    pinMode(4, OUTPUT);
    digitalWrite(4, HIGH);
    digitalWrite(4, LOW);
#elif TIMING == 2 || TIMING == 3
    pinMode(3, INPUT);
    pinMode(4, OUTPUT);
    digitalWrite(4, LOW);
#if TIMING == 2
    delay(100);
#else
    delay(1);
    while (millis() < 100)
    {
    }
#endif
    digitalWrite(4, digitalRead(3));
#elif TIMING == 4
    pinMode(4, OUTPUT);
    digitalWrite(4, LOW);
    delay(10);
    digitalWrite(4, HIGH);
#elif TIMING == 5
    pinMode(5, OUTPUT);
    digitalWrite(5, LOW);
    delay(10);
    ledcAttach(4, 1000, 8);
    ledcFadeWithInterrupt(4, 0, 255, 1000, onFade);
    if (faded) digitalWrite(5, HIGH);
#elif TIMING == 6
    Nivalo.begin();
#elif TIMING == 7
    // Each latch is set first, so each pin starts as it should (the latch applies when the pin becomes an output). Before
    // pinMode(), digitalWrite() changes nothing, as on the board; gpio_set_level() sets the latch.
    gpio_set_level((gpio_num_t)5, 1);
    pinMode(5, OUTPUT_OPEN_DRAIN | PULLUP);
    gpio_set_level((gpio_num_t)4, 1);
    pinMode(4, OUTPUT);
    delay(10);
#endif
}

void loop()
{
#if TIMING == 6
    static bool sent = false;
    Nivalo.loop();
    if (!sent && Nivalo.connected()) sent = Nivalo.telemetry("clock", 1767225601.0);
#elif TIMING == 7
    digitalWrite(4, digitalRead(5));
    delay(10);
#else
    delay(1000);
#endif
}

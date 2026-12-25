// The core's pin owners, as since Arduino-ESP32 3 (checks_write_before_mode.txt):
// - digitalWrite does nothing to a pin pinMode hasn't made a GPIO: GPIO4 stays low until the sketch writes it again a
//   second later. ESP-IDF's gpio_set_level needs no mode: GPIO5 is high from the start.
// - pinMode gives a pin's LEDC channel back: GPIO6's second ledcAttach works, which GPIO7 shows.
// - A pin analogRead (GPIO3) or analogReadMilliVolts (GPIO2) has sampled is the ADC's: a write before its next pinMode
//   changes nothing, so it starts low.
// - rgbLedWrite with a colour that isn't 0 lights the kit's LED (GPIO8); rgbLedWriteOrdered with none turns it off a
//   second later; so does neopixelWrite, the old name.
#include <Nivalo.h>

#include <driver/gpio.h>

bool written = false;

void setup()
{
    digitalWrite(4, HIGH);
    pinMode(4, OUTPUT);
    gpio_set_level((gpio_num_t)5, 1);
    pinMode(5, OUTPUT);

    pinMode(7, OUTPUT);
    ledcAttach(6, 1000, 8);
    pinMode(6, OUTPUT);
    digitalWrite(6, LOW);
    digitalWrite(7, ledcAttach(6, 1000, 8) ? HIGH : LOW);

    pinMode(3, INPUT);
    (void)analogRead(3);
    digitalWrite(3, HIGH);
    pinMode(3, OUTPUT);
    pinMode(2, INPUT);
    (void)analogReadMilliVolts(2);
    digitalWrite(2, HIGH);
    pinMode(2, OUTPUT);

    rgbLedWrite(RGB_BUILTIN, 0, 16, 0);
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    if (written || millis() < 1000) return;
    written = true;
    digitalWrite(4, HIGH);
    rgbLedWriteOrdered(RGB_BUILTIN, LED_COLOR_ORDER_RGB, 0, 0, 0);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    neopixelWrite(RGB_BUILTIN, 0, 0, 0);
#pragma GCC diagnostic pop
}

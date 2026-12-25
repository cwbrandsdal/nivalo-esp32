// An output's level set before its mode (checks_write_before_mode.txt). As the core since Arduino-ESP32 3,
// digitalWrite does nothing to a pin pinMode hasn't made a GPIO: GPIO4 stays low until the sketch writes it again a
// second later. ESP-IDF's gpio_set_level needs no mode: GPIO5 is high from the start.
#include <Nivalo.h>

#include <driver/gpio.h>

bool written = false;

void setup()
{
    digitalWrite(4, HIGH);
    pinMode(4, OUTPUT);
    gpio_set_level((gpio_num_t)5, 1);
    pinMode(5, OUTPUT);
    Nivalo.begin();
}

void loop()
{
    Nivalo.loop();
    if (written || millis() < 1000) return;
    written = true;
    digitalWrite(4, HIGH);
}

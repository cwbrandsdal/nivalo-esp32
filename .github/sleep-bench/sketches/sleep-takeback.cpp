// Bench, sleep (TEMPORARY, #157): a request taken back while the sleep poll is out, and a pin that wakes the board
// before the timer. BOOT held while awake takes the request back (sleepFor(0)); a wake pin pulled low wakes it
// (ESP32 and S3: BOOT, GPIO0; C3 and C6: GPIO2, as their BOOT, GPIO9, is outside the low-power domain that wakes them:
// GPIO wake on the C3, EXT1 on the C6's LP GPIOs 0-7).
#include <Nivalo.h>
#include <esp_sleep.h>

RTC_DATA_ATTR static uint32_t wakes = 0;

#if CONFIG_IDF_TARGET_ESP32C3 || CONFIG_IDF_TARGET_ESP32C6
static const int BootPin = 9;
#else
static const int BootPin = 0;
#endif

void setup()
{
    wakes++;
    pinMode(BootPin, INPUT_PULLUP);
    Nivalo.begin();
    Nivalo.telemetry("wakes", (double)wakes);
    Serial.printf("bench: wake %lu, cause %d\n", (unsigned long)wakes, (int)esp_sleep_get_wakeup_cause());
#if CONFIG_IDF_TARGET_ESP32C3
    pinMode(2, INPUT_PULLUP);
    // ESP-IDF 6 (the 4.0 core): the deep-sleep GPIO wake of the C3.
    esp_sleep_enable_gpio_wakeup_on_hp_periph_powerdown(1ULL << 2, ESP_GPIO_WAKEUP_GPIO_LOW);
#elif CONFIG_IDF_TARGET_ESP32C6
    pinMode(2, INPUT_PULLUP);
    esp_sleep_enable_ext1_wakeup(1ULL << 2, ESP_EXT1_WAKEUP_ANY_LOW);
#else
    esp_sleep_enable_ext0_wakeup(GPIO_NUM_0, 0);
#endif
}

void loop()
{
    Nivalo.loop();
    Nivalo.sleepFor(digitalRead(BootPin) == LOW ? 0 : 120);
}

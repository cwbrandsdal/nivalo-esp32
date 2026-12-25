// The sketch's own esp_timer in a check, one sketch per TIMER:
// 1 A periodic timer toggles GPIO5 every second, four times, and then stops and deletes itself from its callback; a
//   one-shot timer sets GPIO4 low 5 s after setup(). loop() only waits, a minute at a time (checks_timer.txt).
// 2 A one-shot timer that starts itself again at once from its callback: the clock can't move on
//   (checks_timer_limit.txt).
// 3 A callback that waits 500 ms between two writes, and then starts a timer that restarts the board
//   (checks_timer_wait.txt).
#include <Nivalo.h>
#include <driver/gpio.h>
#include <esp_timer.h>

#if !defined(TIMER)
#error "Select TIMER"
#endif

esp_timer_handle_t made(const char *name, esp_timer_cb_t callback)
{
    esp_timer_create_args_t args = {};
    args.callback = callback;
    args.name = name;
    esp_timer_handle_t timer = nullptr;
    if (esp_timer_create(&args, &timer) != ESP_OK) abort();
    return timer;
}

#if TIMER == 1
esp_timer_handle_t blinkTimer = nullptr;
esp_timer_handle_t offTimer = nullptr;
int toggles = 0;

void blink(void *)
{
    digitalWrite(5, toggles % 2 == 0 ? HIGH : LOW);
    if (++toggles < 4) return;
    if (esp_timer_stop(blinkTimer) != ESP_OK || esp_timer_delete(blinkTimer) != ESP_OK) abort();
    blinkTimer = nullptr;
}

void off(void *) { digitalWrite(4, LOW); }
#elif TIMER == 2
esp_timer_handle_t againTimer = nullptr;

void again(void *) { (void)esp_timer_start_once(againTimer, 0); }
#elif TIMER == 3
esp_timer_handle_t restartTimer = nullptr;

void restartNow(void *) { ESP.restart(); }

void slow(void *)
{
    digitalWrite(5, HIGH);
    delay(500);
    digitalWrite(5, LOW);
    if (esp_timer_start_once(restartTimer, 0) != ESP_OK) abort();
}
#endif

void setup()
{
    // The latch first, with ESP-IDF's call, which needs no mode (digitalWrite does nothing before pinMode): the pin
    // is never low.
    gpio_set_level((gpio_num_t)4, 1);
    pinMode(4, OUTPUT);
#if TIMER == 1
    pinMode(5, OUTPUT);
    digitalWrite(5, LOW);
    blinkTimer = made("blink", blink);
    offTimer = made("off", off);
    if (esp_timer_start_periodic(blinkTimer, 1000000ULL) != ESP_OK) abort();
    if (esp_timer_start_once(offTimer, 5000000ULL) != ESP_OK) abort();
#elif TIMER == 2
    againTimer = made("again", again);
    if (esp_timer_start_once(againTimer, 1000000ULL) != ESP_OK) abort();
#elif TIMER == 3
    pinMode(5, OUTPUT);
    restartTimer = made("restart", restartNow);
    if (esp_timer_start_once(made("slow", slow), 1000000ULL) != ESP_OK) abort();
#endif
}

void loop() { delay(60000); }

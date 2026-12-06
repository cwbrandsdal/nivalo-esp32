// Arduino's start-up and its pin, time and helper functions on the virtual board.
#include <Arduino.h>
#include <NivaloVirtualBoard.h>
#include <driver/gpio.h>
#include <esp_sntp.h>
#include <esp_task_wdt.h>

#include <signal.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include <chrono>
#include <mutex>
#include <random>
#include <thread>

namespace
{
// ledc channels: the pin each drives, its resolution and duty.
struct LedcChannel
{
    int pin = -1;
    uint8_t bits = 8U;
    uint32_t duty = 0U;
    uint32_t frequency = 5000U;
};
const int LedcChannels = 16;
LedcChannel ledc[LedcChannels];
std::mutex ledcLock;
int analogWriteBits = 8;
uint8_t analogReadBits = 12U;

struct Interrupt
{
    voidFuncPtrArg handler = nullptr;
    void *arg = nullptr;
    int mode = 0;
};
Interrupt interrupts[SOC_GPIO_PIN_COUNT];

// Calls a plain handler through the argument form.
void callPlain(void *handler) { reinterpret_cast<voidFuncPtr>(handler)(); }

bool outputMode(uint8_t mode) { return (mode & OUTPUT) == OUTPUT; }
} // namespace

extern "C" {

unsigned long millis(void) { return (unsigned long)(uint32_t)(nivaloVirtualMicros() / 1000ULL); }
unsigned long micros(void) { return (unsigned long)(uint32_t)nivaloVirtualMicros(); }

void delay(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
void delayMicroseconds(uint32_t us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
void yield(void) { std::this_thread::yield(); }

void pinMode(uint8_t pin, uint8_t mode)
{
    NivaloVirtualPinMode virtualMode = NIVALO_VIRTUAL_PIN_INPUT;
    if (mode == OUTPUT_OPEN_DRAIN) virtualMode = NIVALO_VIRTUAL_PIN_OUTPUT_OPEN_DRAIN;
    else if (outputMode(mode)) virtualMode = NIVALO_VIRTUAL_PIN_OUTPUT;
    else if (mode == INPUT_PULLUP) virtualMode = NIVALO_VIRTUAL_PIN_INPUT_PULLUP;
    else if (mode == INPUT_PULLDOWN) virtualMode = NIVALO_VIRTUAL_PIN_INPUT_PULLDOWN;
    else if (mode == ANALOG) virtualMode = NIVALO_VIRTUAL_PIN_ANALOG;
    if (pin < SOC_GPIO_PIN_COUNT && !GPIO_IS_VALID_GPIO(pin)) return;
    if ((virtualMode == NIVALO_VIRTUAL_PIN_OUTPUT || virtualMode == NIVALO_VIRTUAL_PIN_OUTPUT_OPEN_DRAIN) &&
        pin < SOC_GPIO_PIN_COUNT && !GPIO_IS_VALID_OUTPUT_GPIO(pin))
    {
        return;
    }
    nivaloVirtualPinMode(pin, virtualMode);
}

void digitalWrite(uint8_t pin, uint8_t val)
{
    if (pin < SOC_GPIO_PIN_COUNT && !GPIO_IS_VALID_OUTPUT_GPIO(pin)) return;
    nivaloVirtualPinWrite(pin, val ? 1U : 0U, 0U);
}

int digitalRead(uint8_t pin)
{
    if (pin < SOC_GPIO_PIN_COUNT && !GPIO_IS_VALID_GPIO(pin)) return LOW;
    return nivaloVirtualPinRead(pin);
}

void analogWriteResolution(int bits)
{
    if (bits >= 1 && bits <= 16) analogWriteBits = bits;
}
void analogWriteFrequency(uint32_t) {}

void analogWrite(uint8_t pin, int value)
{
    if (pin < SOC_GPIO_PIN_COUNT && !GPIO_IS_VALID_OUTPUT_GPIO(pin)) return;
    const int maximum = (1 << analogWriteBits) - 1;
    if (value < 0) value = 0;
    if (value > maximum) value = maximum;
    nivaloVirtualPinWrite(pin, (uint16_t)value, (uint8_t)analogWriteBits);
}

uint32_t analogReadMilliVolts(uint8_t pin) { return nivaloVirtualAnalogMillivolts(pin); }

uint16_t analogRead(uint8_t pin)
{
    // The reading a 0-3.1 V input at the default attenuation gives at the current resolution.
    const uint32_t millivolts = nivaloVirtualAnalogMillivolts(pin);
    const uint32_t maximum = (1U << analogReadBits) - 1U;
    const uint32_t value = millivolts * maximum / 3100U;
    return (uint16_t)(value > maximum ? maximum : value);
}

void analogReadResolution(uint8_t bits)
{
    if (bits >= 9U && bits <= 16U) analogReadBits = bits;
}
void analogSetWidth(uint8_t bits) { analogReadResolution(bits); }
void analogSetAttenuation(int) {}
void analogSetPinAttenuation(uint8_t, int) {}
void analogSetClockDiv(uint8_t) {}

uint32_t ledcSetup(uint8_t channel, uint32_t freq, uint8_t resolution_bits)
{
    if (channel >= LedcChannels || resolution_bits < 1U || resolution_bits > 16U) return 0U;
    std::lock_guard<std::mutex> guard(ledcLock);
    ledc[channel].bits = resolution_bits;
    ledc[channel].frequency = freq;
    return freq;
}

uint32_t ledcChangeFrequency(uint8_t channel, uint32_t freq, uint8_t resolution_bits)
{
    return ledcSetup(channel, freq, resolution_bits);
}

void ledcAttachPin(uint8_t pin, uint8_t channel)
{
    if (channel >= LedcChannels || (pin < SOC_GPIO_PIN_COUNT && !GPIO_IS_VALID_OUTPUT_GPIO(pin))) return;
    std::lock_guard<std::mutex> guard(ledcLock);
    ledc[channel].pin = pin;
    nivaloVirtualPinWrite(pin, (uint16_t)ledc[channel].duty, ledc[channel].bits);
}

void ledcDetachPin(uint8_t pin)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    for (LedcChannel &c : ledc)
    {
        if (c.pin == pin) c.pin = -1;
    }
    nivaloVirtualPinMode(pin, NIVALO_VIRTUAL_PIN_OUTPUT);
}

void ledcWrite(uint8_t channel, uint32_t duty)
{
    if (channel >= LedcChannels) return;
    std::lock_guard<std::mutex> guard(ledcLock);
    const uint32_t maximum = (1U << ledc[channel].bits);
    ledc[channel].duty = duty > maximum ? maximum : duty;
    if (ledc[channel].pin >= 0)
    {
        nivaloVirtualPinWrite(ledc[channel].pin, (uint16_t)ledc[channel].duty, ledc[channel].bits);
    }
}

uint32_t ledcRead(uint8_t channel)
{
    if (channel >= LedcChannels) return 0U;
    std::lock_guard<std::mutex> guard(ledcLock);
    return ledc[channel].duty;
}

uint32_t ledcReadFreq(uint8_t channel)
{
    if (channel >= LedcChannels) return 0U;
    std::lock_guard<std::mutex> guard(ledcLock);
    return ledc[channel].frequency;
}

// Interrupts are recorded; they fire when an input changes, which on the virtual board only the editor's
// panel can make happen (it comes with input pins).
void attachInterruptArg(uint8_t pin, voidFuncPtrArg handler, void *arg, int mode)
{
    if (pin >= SOC_GPIO_PIN_COUNT) return;
    interrupts[pin].handler = handler;
    interrupts[pin].arg = arg;
    interrupts[pin].mode = mode;
}

void attachInterrupt(uint8_t pin, voidFuncPtr handler, int mode)
{
    attachInterruptArg(pin, callPlain, reinterpret_cast<void *>(handler), mode);
}

void detachInterrupt(uint8_t pin)
{
    if (pin < SOC_GPIO_PIN_COUNT) interrupts[pin] = Interrupt();
}

void init(void) {}
void initVariant(void) {}
void initArduino(void) {}

unsigned long pulseIn(uint8_t, uint8_t, unsigned long timeout)
{
    delayMicroseconds((uint32_t)timeout);
    return 0UL;
}
unsigned long pulseInLong(uint8_t pin, uint8_t state, unsigned long timeout) { return pulseIn(pin, state, timeout); }

uint8_t shiftIn(uint8_t dataPin, uint8_t clockPin, uint8_t bitOrder)
{
    uint8_t value = 0;
    for (uint8_t i = 0; i < 8; ++i)
    {
        digitalWrite(clockPin, HIGH);
        if (bitOrder == LSBFIRST) value |= (uint8_t)(digitalRead(dataPin) << i);
        else value |= (uint8_t)(digitalRead(dataPin) << (7 - i));
        digitalWrite(clockPin, LOW);
    }
    return value;
}

void shiftOut(uint8_t dataPin, uint8_t clockPin, uint8_t bitOrder, uint8_t val)
{
    for (uint8_t i = 0; i < 8; ++i)
    {
        digitalWrite(dataPin, bitOrder == LSBFIRST ? (val >> i) & 1 : (val >> (7 - i)) & 1);
        digitalWrite(clockPin, HIGH);
        digitalWrite(clockPin, LOW);
    }
}

// Time: the host's clock is synchronised already (gVisor reads the VM's chrony-disciplined clock).
void configTime(long gmtOffset_sec, int daylightOffset_sec, const char *, const char *, const char *)
{
    char tz[32];
    const long offset = -(gmtOffset_sec + daylightOffset_sec);
    snprintf(tz, sizeof(tz), "UTC%+ld:%02ld", offset / 3600L, labs(offset % 3600L) / 60L);
    setenv("TZ", tz, 1);
    tzset();
    sntp_init();
}

void configTzTime(const char *tz, const char *, const char *, const char *)
{
    if (tz != NULL) setenv("TZ", tz, 1);
    tzset();
    sntp_init();
}

bool getLocalTime(struct tm *info, uint32_t)
{
    if (info == NULL) return false;
    const time_t now = time(NULL);
    return localtime_r(&now, info) != NULL;
}

} // extern "C"

long random(long howbig)
{
    if (howbig <= 0) return 0;
    return (long)(esp_random() % (uint32_t)howbig);
}

long random(long howsmall, long howbig)
{
    if (howsmall >= howbig) return howsmall;
    return random(howbig - howsmall) + howsmall;
}

void randomSeed(unsigned long) {}

long map(long x, long in_min, long in_max, long out_min, long out_max)
{
    const long in_range = in_max - in_min;
    if (in_range == 0) return out_min;
    return (x - in_min) * (out_max - out_min) / in_range + out_min;
}

uint16_t makeWord(uint16_t w) { return w; }
uint16_t makeWord(uint8_t h, uint8_t l) { return (uint16_t)((h << 8) | l); }

// --- Start-up ------------------------------------------------------------------------------------------

namespace
{
void onFatalSignal(int signal)
{
    char reason[48];
    snprintf(reason, sizeof(reason), "the program stopped (signal %d)", signal);
    nivaloVirtualExit(128 + signal, reason);
}
} // namespace

int main()
{
    signal(SIGSEGV, onFatalSignal);
    signal(SIGBUS, onFatalSignal);
    signal(SIGFPE, onFatalSignal);
    signal(SIGILL, onFatalSignal);
    signal(SIGABRT, onFatalSignal);
    signal(SIGPIPE, SIG_IGN);
    (void)xTaskGetCurrentTaskHandle();
    setup();
    // Arduino calls loop() back to back. A loop() that returns at once is limited to 100 calls a second
    // here (it sleeps up to 10 ms after two quick returns in a row): every wake-up costs a host system
    // call under gVisor, and only a sketch busy-polling millis() can tell the difference.
    int quick = 0;
    for (;;)
    {
        const uint64_t started = nivaloVirtualMicros();
        loop();
        const uint64_t took = nivaloVirtualMicros() - started;
        if (took < 1000ULL)
        {
            if (++quick >= 2) std::this_thread::sleep_for(std::chrono::microseconds(10000ULL - took));
        }
        else
        {
            quick = 0;
        }
    }
}

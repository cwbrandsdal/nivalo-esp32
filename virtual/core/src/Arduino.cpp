// Arduino's start-up and its pin, time and helper functions on the virtual board. Pins, ADC and LEDC follow
// Arduino-ESP32 2.0.17's HAL with the pinned ESP-IDF 4.4.7 SoC limits: a call the board's HAL refuses has no
// effect here either, and one serial line says so (once per pin).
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
// LEDC, as the HAL counts it: both speed modes' channels on the ESP32, one set elsewhere.
#if defined(SOC_LEDC_SUPPORT_HS_MODE)
const int LedcChannels = SOC_LEDC_CHANNEL_NUM * 2;
#else
const int LedcChannels = SOC_LEDC_CHANNEL_NUM;
#endif
const uint8_t LedcMaxBits = SOC_LEDC_TIMER_BIT_WIDE_NUM;
// The LEDC clock the HAL picks for any frequency a sketch asks for (APB, 80 MHz): a timer runs at most
// clock / 2^bits.
const uint64_t LedcClockHz = 80000000ULL;

struct LedcChannel
{
    LedcChannel() : pin(-1), bits(0U), duty(0U), frequency(0U) {}

    int pin;
    uint8_t bits; // 0 until ledcSetup succeeds
    uint32_t duty;
    uint32_t frequency;
};
LedcChannel ledc[LedcChannels];
std::mutex ledcLock;
// analogWrite's own LEDC use: channels taken from the top, as the HAL does.
int analogNextChannel = LedcChannels;
int8_t analogChannelOfPin[SOC_GPIO_PIN_COUNT];
bool analogChannelsReady = false;
uint8_t analogWriteBits = 8U;
uint32_t analogWriteHz = 1000U;

// The ADC: the HAL returns SOC_ADC_MAX_BITWIDTH bits until analogReadResolution() says otherwise (1 to 16).
uint8_t analogReadBits = SOC_ADC_MAX_BITWIDTH;

struct Interrupt
{
    Interrupt() : handler(nullptr), arg(nullptr), mode(0) {}

    voidFuncPtrArg handler;
    void *arg;
    int mode;
};
Interrupt interrupts[SOC_GPIO_PIN_COUNT];

// Calls a plain handler through the argument form.
void callPlain(void *handler) { reinterpret_cast<voidFuncPtr>(handler)(); }

bool outputMode(uint8_t mode) { return (mode & OUTPUT) == OUTPUT; }

// The pins with an ADC channel on this chip (esp32-hal-gpio.c's tables).
bool hasAdc(uint8_t pin)
{
#if defined(CONFIG_IDF_TARGET_ESP32)
    static const uint8_t pins[] = {36, 37, 38, 39, 32, 33, 34, 35, 4, 0, 2, 15, 13, 12, 14, 27, 25, 26};
    for (uint8_t each : pins)
    {
        if (each == pin) return true;
    }
    return false;
#elif defined(CONFIG_IDF_TARGET_ESP32S2) || defined(CONFIG_IDF_TARGET_ESP32S3)
    return pin >= 1U && pin <= 20U;
#else
    return pin <= 5U;
#endif
}

// LEDC setup as the HAL's: a channel the chip has, 1 to SOC_LEDC_TIMER_BIT_WIDE_NUM bits, and a frequency the
// timer can make at that resolution. Called with ledcLock held; 0 when refused.
uint32_t setupLocked(uint8_t channel, uint32_t freq, uint8_t bits)
{
    if (channel >= LedcChannels || bits < 1U || bits > LedcMaxBits || freq == 0U ||
        (uint64_t)freq << bits > LedcClockHz)
    {
        return 0U;
    }
    ledc[channel].bits = bits;
    ledc[channel].frequency = freq;
    return freq;
}

void showLocked(uint8_t channel)
{
    if (ledc[channel].pin >= 0)
    {
        nivaloVirtualPinWrite(ledc[channel].pin, ledc[channel].duty, ledc[channel].bits);
    }
}
} // namespace

extern "C" {

// Time since the program started, never cut to 32 bits: a run lasts at most an hour, so neither wraps, and a
// sketch's 64-bit unsigned long (the host's) subtracts as its 32-bit one does on the board.
unsigned long millis(void) { return (unsigned long)(nivaloVirtualMicros() / 1000ULL); }
unsigned long micros(void) { return (unsigned long)nivaloVirtualMicros(); }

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
    if (!nivaloVirtualPinExists(pin))
    {
        nivaloVirtualPinRefused(pin, "pinMode", "this chip has no such GPIO");
        return;
    }
    if ((virtualMode == NIVALO_VIRTUAL_PIN_OUTPUT || virtualMode == NIVALO_VIRTUAL_PIN_OUTPUT_OPEN_DRAIN) &&
        !nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "pinMode", "this GPIO is input-only");
        return;
    }
    nivaloVirtualPinMode(pin, virtualMode);
}

void digitalWrite(uint8_t pin, uint8_t val)
{
    if (!nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "digitalWrite", "this GPIO can't be driven");
        return;
    }
    nivaloVirtualPinWrite(pin, val ? 1U : 0U, 0U);
}

int digitalRead(uint8_t pin)
{
    if (!nivaloVirtualPinExists(pin))
    {
        nivaloVirtualPinRefused(pin, "digitalRead", "this chip has no such GPIO");
        return LOW;
    }
    return nivaloVirtualPinRead(pin);
}

void analogWriteResolution(int bits)
{
    if (bits < 1) return;
    analogWriteBits = (uint8_t)(bits > LedcMaxBits ? LedcMaxBits : bits);
}

void analogWriteFrequency(uint32_t freq) { analogWriteHz = freq; }

void analogWrite(uint8_t pin, int value)
{
    if (pin >= SOC_GPIO_PIN_COUNT || !nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "analogWrite", "this GPIO can't be driven");
        return;
    }
    std::lock_guard<std::mutex> guard(ledcLock);
    if (!analogChannelsReady)
    {
        for (int8_t &channel : analogChannelOfPin) channel = -1;
        analogChannelsReady = true;
    }
    int channel = analogChannelOfPin[pin];
    if (channel < 0)
    {
        if (analogNextChannel == 0) return; // "No more analogWrite channels available!"
        channel = --analogNextChannel;
    }
    if (setupLocked((uint8_t)channel, analogWriteHz, analogWriteBits) == 0U) return;
    analogChannelOfPin[pin] = (int8_t)channel;
    ledc[channel].pin = pin;
    const uint32_t maximum = (1U << ledc[channel].bits) - 1U;
    uint32_t duty = value < 0 ? 0U : (uint32_t)value;
    if (duty == maximum && maximum != 1U) duty = maximum + 1U;
    ledc[channel].duty = duty;
    showLocked((uint8_t)channel);
}

uint32_t analogReadMilliVolts(uint8_t pin)
{
    if (!hasAdc(pin) || !nivaloVirtualPinExists(pin))
    {
        nivaloVirtualPinRefused(pin, "analogReadMilliVolts", "this GPIO has no ADC channel");
        return 0U;
    }
    return nivaloVirtualAnalogMillivolts(pin);
}

uint16_t analogRead(uint8_t pin)
{
    if (!hasAdc(pin) || !nivaloVirtualPinExists(pin))
    {
        nivaloVirtualPinRefused(pin, "analogRead", "this GPIO has no ADC channel");
        return 0U;
    }
    // The fixed reading is mid-scale at the returned resolution (2048 at 12 bits) until the editor sets one.
    return (uint16_t)(1U << (analogReadBits - 1U));
}

void analogReadResolution(uint8_t bits)
{
    if (bits >= 1U && bits <= 16U) analogReadBits = bits;
}
void analogSetWidth(uint8_t bits)
{
    if (bits >= 9U && bits <= SOC_ADC_MAX_BITWIDTH) analogReadBits = bits;
}
void analogSetAttenuation(int) {}
void analogSetPinAttenuation(uint8_t, int) {}
void analogSetClockDiv(uint8_t) {}

uint32_t ledcSetup(uint8_t channel, uint32_t freq, uint8_t resolution_bits)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    return setupLocked(channel, freq, resolution_bits);
}

uint32_t ledcChangeFrequency(uint8_t channel, uint32_t freq, uint8_t resolution_bits)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    if (channel >= LedcChannels || ledc[channel].bits == 0U) return 0U;
    const uint32_t result = setupLocked(channel, freq, resolution_bits);
    if (result != 0U) showLocked(channel);
    return result;
}

void ledcAttachPin(uint8_t pin, uint8_t channel)
{
    if (channel >= LedcChannels) return;
    if (!nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "ledcAttachPin", "this GPIO can't be driven");
        return;
    }
    std::lock_guard<std::mutex> guard(ledcLock);
    if (ledc[channel].bits == 0U) return;
    ledc[channel].pin = pin;
    showLocked(channel);
}

void ledcDetachPin(uint8_t pin)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    for (LedcChannel &c : ledc)
    {
        if (c.pin == pin) c.pin = -1;
    }
    if (nivaloVirtualPinExists(pin)) nivaloVirtualPinMode(pin, NIVALO_VIRTUAL_PIN_OUTPUT);
}

void ledcWrite(uint8_t channel, uint32_t duty)
{
    if (channel >= LedcChannels) return;
    std::lock_guard<std::mutex> guard(ledcLock);
    if (ledc[channel].bits == 0U) return;
    // As the HAL: all bits set means fully on, one more than the maximum.
    const uint32_t maximum = (1U << ledc[channel].bits) - 1U;
    if (duty == maximum && maximum != 1U) duty = maximum + 1U;
    ledc[channel].duty = duty > maximum + 1U ? maximum + 1U : duty;
    showLocked(channel);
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
    return ledc[channel].bits == 0U ? 0U : ledc[channel].frequency;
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

int main()
{
    // A crash ends the program by its signal, with no handler of ours in the way: nivalo-virtual-init sees the
    // signal and the next start reports it (NivaloVirtualBoard.h, 'R').
    signal(SIGPIPE, SIG_IGN);
    nivaloVirtualBoardStart();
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

// Arduino's start-up and its pin, time and helper functions on the virtual board. Pins, ADC and LEDC follow
// Arduino-ESP32 2.0.17's HAL with the pinned ESP-IDF 4.4.7 SoC limits and LEDC driver: a call the board's HAL
// refuses has no effect here either, and one serial line says so (once per pin).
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
// LEDC, as the HAL counts it: both speed modes' channels on the ESP32 (group = channel / 8), one set elsewhere.
// Each pair of channels shares a timer ((channel / 2) % 4 in its group).
#if defined(SOC_LEDC_SUPPORT_HS_MODE)
const int LedcChannels = SOC_LEDC_CHANNEL_NUM * 2;
#else
const int LedcChannels = SOC_LEDC_CHANNEL_NUM;
#endif
const uint8_t LedcMaxBits = SOC_LEDC_TIMER_BIT_WIDE_NUM;
const int LedcTimers = (LedcChannels + 1) / 2;
const uint32_t LedcDividerMax = 0x3FFFFU; // 10.8 fixed point, at least 1.0 (256)

struct LedcTimer
{
    LedcTimer() : frequency(0U), bits(0U) {}

    uint32_t frequency; // what the driver reports (ledc_get_freq), 0 until configured
    uint8_t bits;
};

struct LedcChannel
{
    LedcChannel() : resolution(0U), duty(0U) {}

    uint8_t resolution; // the HAL's channels_resolution
    uint32_t duty;
};

LedcTimer timers[LedcTimers];
LedcChannel ledc[LedcChannels];
// Which channel drives which pin is the pin's own state (NivaloVirtualBoard.h): a channel drives only the pins
// routed to it now. ledcLock is taken before the board's, never after.
std::mutex ledcLock;
bool ledcReady = false;
// analogWrite's own LEDC use, as the HAL's: channels taken from the top, one per pin.
int analogNextChannel = LedcChannels;
int8_t analogChannelOfPin[SOC_GPIO_PIN_COUNT];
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

void ledcInitLocked()
{
    if (ledcReady) return;
    for (int8_t &channel : analogChannelOfPin) channel = -1;
    ledcReady = true;
}

int timerOf(int channel) { return (channel / 8) * 4 + (channel / 2) % 4; }

// ESP-IDF 4.4.7's divider for a clock: 10.8 fixed point, rounded; valid from 1.0 (256) to LedcDividerMax.
uint32_t divider(uint64_t clockHz, uint32_t freq, uint32_t precision)
{
    const uint64_t product = (uint64_t)freq * precision;
    return (uint32_t)std::min<uint64_t>(((clockHz << 8) + product / 2U) / product, 0xFFFFFFFFULL);
}

// The frequency the LEDC driver sets for a timer of this channel's group, or 0 when no clock it may use can make
// it: S2, S3 and C3 use the 40 MHz XTAL (the HAL's LEDC_USE_XTAL_CLK); the ESP32 picks automatically, as ESP-IDF
// 4.4.7's LEDC_AUTO_CLK does: its timer-specific clock (the 1 MHz REF_TICK) first, then the 80 MHz APB, and for its
// low-speed channels the ~8 MHz RTC8M.
uint32_t achievable(int channel, uint32_t freq, uint8_t bits)
{
    if (freq == 0U || bits < 1U || bits > LedcMaxBits) return 0U;
    const uint32_t precision = 1U << bits;
#if defined(CONFIG_IDF_TARGET_ESP32)
    static const uint64_t clocks[] = {1000000ULL, 80000000ULL, 8000000ULL};
    const size_t usable = channel >= 8 ? 3U : 2U;
#else
    static const uint64_t clocks[] = {40000000ULL};
    const size_t usable = 1U;
    (void)channel;
#endif
    for (size_t i = 0; i < usable; ++i)
    {
        const uint32_t div = divider(clocks[i], freq, precision);
        if (div >= 256U && div <= LedcDividerMax) return (uint32_t)((clocks[i] << 8) / precision / div);
    }
    return 0U;
}

// Shows the channel's output on every pin routed to it now. Called with ledcLock held.
void showLocked(int channel) { nivaloVirtualPwmShow(channel, ledc[channel].duty, timers[timerOf(channel)].bits); }

// ledcSetup and ledcChangeFrequency, as the HAL's: the channel's timer (shared with its pair) is configured, or
// nothing changes and 0 is returned. Called with ledcLock held.
uint32_t configureLocked(uint8_t channel, uint32_t freq, uint8_t bits)
{
    if (channel >= LedcChannels || bits > LedcMaxBits) return 0U;
    const uint32_t actual = achievable(channel, freq, bits);
    if (actual == 0U) return 0U;
    LedcTimer &timer = timers[timerOf(channel)];
    timer.frequency = actual;
    timer.bits = bits;
    ledc[channel].resolution = bits;
    // Both channels of the timer run at its new frequency and resolution.
    const int first = channel & ~1;
    showLocked(first);
    if (first + 1 < LedcChannels) showLocked(first + 1);
    return actual;
}

// ledcWrite's path to the register: the HAL turns all bits set (by the channel's own last resolution) into fully on,
// then ESP-IDF takes the duty as a signed value and skips a negative one; the register keeps the duty's integer bits.
void writeLocked(uint8_t channel, uint32_t duty)
{
    const uint32_t maximum = (1U << ledc[channel].resolution) - 1U;
    if (duty == maximum && maximum != 1U) duty = maximum + 1U;
    if ((int32_t)duty < 0) return;
    ledc[channel].duty = duty & ((1U << (LedcMaxBits + 1U)) - 1U);
    showLocked(channel);
}

void attachLocked(uint8_t pin, uint8_t channel)
{
    nivaloVirtualPwmAttach(pin, channel, ledc[channel].duty, timers[timerOf(channel)].bits);
}
} // namespace

extern "C" {

// Time since the program started, never cut to 32 bits: a run lasts at most an hour, so neither wraps, and a
// sketch's 64-bit unsigned long (the host's) subtracts as its 32-bit one does on the board.
unsigned long millis(void) { return (unsigned long)(nivaloVirtualMicros() / 1000ULL); }
unsigned long micros(void) { return (unsigned long)nivaloVirtualMicros(); }

// As the board's: a FreeRTOS delay, so a task deleted while it waits here ends.
void delay(uint32_t ms) { vTaskDelay(ms / portTICK_PERIOD_MS); }
void delayMicroseconds(uint32_t us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }
void yield(void) { std::this_thread::yield(); }

void pinMode(uint8_t pin, uint8_t mode)
{
#if defined(RGB_BUILTIN)
    // The kit's RGB LED: its data GPIO, as the HAL does.
    if (pin == RGB_BUILTIN) pin = PIN_NEOPIXEL;
#endif
    // As the HAL's gpio_config: bit 0 enables the input, bit 1 the output; then open drain and the pulls. ANALOG
    // (and any mode from 0x20) disables both.
    unsigned flags = 0U;
    if (mode < 0x20U)
    {
        if ((mode & 0x01U) != 0U) flags |= NIVALO_VIRTUAL_PIN_CONFIG_INPUT;
        if ((mode & 0x02U) != 0U) flags |= NIVALO_VIRTUAL_PIN_CONFIG_OUTPUT;
        if ((mode & OPEN_DRAIN) != 0U) flags |= NIVALO_VIRTUAL_PIN_CONFIG_OPEN_DRAIN;
        if ((mode & PULLUP) != 0U) flags |= NIVALO_VIRTUAL_PIN_CONFIG_PULLUP;
        if ((mode & PULLDOWN) != 0U) flags |= NIVALO_VIRTUAL_PIN_CONFIG_PULLDOWN;
    }
    else if (mode == ANALOG)
    {
        flags = NIVALO_VIRTUAL_PIN_CONFIG_ANALOG;
    }
    if (!nivaloVirtualPinExists(pin))
    {
        nivaloVirtualPinRefused(pin, "pinMode", "this chip has no such GPIO");
        return;
    }
    if ((flags & NIVALO_VIRTUAL_PIN_CONFIG_OUTPUT) != 0U && !nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "pinMode", "this GPIO is input-only");
        return;
    }
    nivaloVirtualPinConfigure(pin, flags);
}

void digitalWrite(uint8_t pin, uint8_t val)
{
#if defined(RGB_BUILTIN)
    if (pin == RGB_BUILTIN)
    {
        nivaloVirtualLedWrite(PIN_NEOPIXEL, val != 0U);
        return;
    }
#endif
    if (!nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "digitalWrite", "this GPIO can't be driven");
        return;
    }
    nivaloVirtualPinWrite(pin, val ? 1U : 0U);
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

void analogWriteResolution(uint8_t bits)
{
    if (bits > LedcMaxBits) bits = LedcMaxBits;
    std::lock_guard<std::mutex> guard(ledcLock);
    ledcInitLocked();
    // As the HAL: every channel analogWrite took changes now; the first that can't leaves the setting as it was.
    for (int channel = LedcChannels - 1; channel >= analogNextChannel; --channel)
    {
        if (configureLocked((uint8_t)channel, analogWriteHz, bits) == 0U) return;
    }
    analogWriteBits = bits;
}

void analogWriteFrequency(uint32_t freq)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    ledcInitLocked();
    for (int channel = LedcChannels - 1; channel >= analogNextChannel; --channel)
    {
        if (configureLocked((uint8_t)channel, freq, analogWriteBits) == 0U) return;
    }
    analogWriteHz = freq;
}

void analogWrite(uint8_t pin, int value)
{
    if (pin >= SOC_GPIO_PIN_COUNT) return;
    if (!nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "analogWrite", "this GPIO can't be driven");
        return;
    }
    std::lock_guard<std::mutex> guard(ledcLock);
    ledcInitLocked();
    int channel = analogChannelOfPin[pin];
    if (channel < 0)
    {
        if (analogNextChannel == 0) return; // "No more analogWrite channels available!"
        channel = --analogNextChannel;
    }
    if (configureLocked((uint8_t)channel, analogWriteHz, analogWriteBits) == 0U) return;
    attachLocked(pin, (uint8_t)channel);
    analogChannelOfPin[pin] = (int8_t)channel;
    // The driver skips a negative duty: the output keeps the one it had.
    writeLocked((uint8_t)channel, (uint32_t)value);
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
#if defined(CONFIG_IDF_TARGET_ESP32)
// The ESP32's sampling width (9 to 12 bits). The returned resolution stays analogReadResolution's, as in the HAL,
// so the fixed mid-scale reading doesn't change.
void analogSetWidth(uint8_t) {}
#endif
void analogSetAttenuation(int) {}
void analogSetPinAttenuation(uint8_t, int) {}
void analogSetClockDiv(uint8_t) {}

uint32_t ledcSetup(uint8_t channel, uint32_t freq, uint8_t resolution_bits)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    ledcInitLocked();
    return configureLocked(channel, freq, resolution_bits);
}

uint32_t ledcChangeFrequency(uint8_t channel, uint32_t freq, uint8_t resolution_bits)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    ledcInitLocked();
    return configureLocked(channel, freq, resolution_bits);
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
    ledcInitLocked();
    attachLocked(pin, channel);
}

void ledcDetachPin(uint8_t pin)
{
    if (!nivaloVirtualPinCanOutput(pin)) return;
    std::lock_guard<std::mutex> guard(ledcLock);
    // The pin is the GPIO's output again, driving its latch.
    nivaloVirtualPwmDetach(pin);
}

void ledcWrite(uint8_t channel, uint32_t duty)
{
    if (channel >= LedcChannels) return;
    std::lock_guard<std::mutex> guard(ledcLock);
    ledcInitLocked();
    writeLocked(channel, duty);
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
    // As the HAL: 0 while the channel's duty is 0.
    return ledc[channel].duty == 0U ? 0U : timers[timerOf(channel)].frequency;
}

uint32_t ledcWriteTone(uint8_t channel, uint32_t freq)
{
    if (channel >= LedcChannels) return 0U;
    std::lock_guard<std::mutex> guard(ledcLock);
    ledcInitLocked();
    if (freq == 0U)
    {
        writeLocked(channel, 0U);
        return 0U;
    }
    const uint32_t actual = configureLocked(channel, freq, 10U);
    if (actual == 0U) return 0U;
    writeLocked(channel, 0x1FFU);
    return actual;
}

uint32_t ledcWriteNote(uint8_t channel, note_t note, uint8_t octave)
{
    static const uint16_t base[12] = {4186, 4435, 4699, 4978, 5274, 5588, 5920, 6272, 6645, 7040, 7459, 7902};
    if (octave > 8U || note >= NOTE_MAX) return 0U;
    return ledcWriteTone(channel, (uint32_t)base[note] / (uint32_t)(1U << (8U - octave)));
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

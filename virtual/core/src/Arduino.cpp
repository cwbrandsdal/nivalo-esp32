// Arduino's start-up and its pin, time and helper functions on the virtual board. Pins, ADC and LEDC follow
// Arduino-ESP32 4.0.0's HAL with the pinned ESP-IDF 6.1.1 SoC limits and LEDC driver: a call the board's HAL
// refuses has no effect here either, and one serial line says so (once per pin).
#include <Arduino.h>
#include <NivaloVirtualBoard.h>

#include "../../check/CheckInputs.h"
#include "../../check/CheckMode.h"
#include "../../check/CheckPins.h"

#include <driver/gpio.h>
#include <esp_sntp.h>
#include <esp_task_wdt.h>
#include <soc/soc_caps.h>

#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <random>
#include <thread>

namespace
{
// LEDC, as Arduino-ESP32 4.0.0's HAL uses it (esp32-hal-ledc.c): channels numbered across both speed modes on the
// ESP32 (group = channel / SOC_LEDC_CHANNEL_NUM), one group elsewhere. A pin is attached to one channel, a channel
// may drive several pins, and the channels of a group share its SOC_LEDC_TIMER_NUM timers: a new channel takes the
// timer of an attached pin with the same frequency and resolution, or a free one.
#if defined(SOC_LEDC_SUPPORT_HS_MODE)
const int LedcChannels = SOC_LEDC_CHANNEL_NUM * 2;
#else
const int LedcChannels = SOC_LEDC_CHANNEL_NUM;
#endif
const int LedcGroups = (LedcChannels + SOC_LEDC_CHANNEL_NUM - 1) / SOC_LEDC_CHANNEL_NUM;
const uint8_t LedcMaxBits = SOC_LEDC_TIMER_BIT_WIDTH;
const uint32_t LedcDividerMax = 0x3FFFFU; // 10.8 fixed point, at least 1.0 (256)

struct LedcTimer
{
    LedcTimer() : frequency(0U), bits(0U) {}

    uint32_t frequency; // what the driver reports (ledc_get_freq), 0 until configured
    uint8_t bits;
};

struct LedcChannel
{
    LedcChannel() : used(false), timer(0U), duty(0U) {}

    bool used;
    uint8_t timer;
    uint32_t duty;
};

// The HAL's handle of an attached pin: its channel, and the frequency and resolution it asked for (the timer
// search compares these).
struct LedcPin
{
    LedcPin() : channel(-1), bits(0U), frequency(0U) {}

    int8_t channel;
    uint8_t bits;
    uint32_t frequency;
};

LedcTimer timers[LedcGroups][SOC_LEDC_TIMER_NUM];
LedcChannel ledc[LedcChannels];
LedcPin ledcPins[SOC_GPIO_PIN_COUNT];
// The core's peripheral manager, for digitalWrite: a pin is the GPIO's once pinMode has configured it, and no longer
// once LEDC or the ADC takes it (ledcAttach and analogWrite clear its bus first, ledcDetach leaves it with none; an
// analogRead or analogReadMilliVolts that samples it makes it the ADC's). ESP-IDF's gpio_* don't ask.
std::atomic<bool> gpioPins[SOC_GPIO_PIN_COUNT];
// ledcLock is taken before the board's, never after.
std::mutex ledcLock;
// analogWrite's frequency and resolution for a pin it attaches.
uint8_t analogWriteBits = 8U;
uint32_t analogWriteHz = 1000U;

// The ADC: the HAL returns SOC_ADC_RTC_MAX_BITWIDTH bits until analogReadResolution() says otherwise (1 to 16).
uint8_t analogReadBits = SOC_ADC_RTC_MAX_BITWIDTH;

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


// The pins with an ADC channel on this chip (soc_caps.h, NIVALO_VIRTUAL_ADC_GPIO_MASK).
bool hasAdc(uint8_t pin) { return pin < 64U && (NIVALO_VIRTUAL_ADC_GPIO_MASK & (1ULL << pin)) != 0ULL; }

// ESP-IDF's LEDC divider for a clock: 10.8 fixed point, rounded; valid from 1.0 (256) to LedcDividerMax.
uint32_t divider(uint64_t clockHz, uint32_t freq, uint32_t precision)
{
    const uint64_t product = (uint64_t)freq * precision;
    return (uint32_t)std::min<uint64_t>(((clockHz << 8) + product / 2U) / product, 0xFFFFFFFFULL);
}

// The frequency the LEDC driver sets for a timer of this channel's group, or 0 when no clock it may use can make
// it: S2, S3, C3 and C6 use the 40 MHz XTAL (the HAL's LEDC_USE_XTAL_CLK); the ESP32 picks automatically, as ESP-IDF
// 6.1's LEDC_AUTO_CLK does: its timer-specific clock (the 1 MHz REF_TICK) first, then the 80 MHz APB, and for its
// low-speed channels the ~8 MHz RC_FAST.
uint32_t achievable(int channel, uint32_t freq, uint8_t bits)
{
    if (freq == 0U || bits < 1U || bits > LedcMaxBits) return 0U;
    const uint32_t precision = 1U << bits;
#if defined(CONFIG_IDF_TARGET_ESP32)
    static const uint64_t clocks[] = {1000000ULL, 80000000ULL, 8000000ULL};
    const size_t usable = channel >= SOC_LEDC_CHANNEL_NUM ? 3U : 2U;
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

int groupOf(int channel) { return channel / SOC_LEDC_CHANNEL_NUM; }
LedcTimer &timerOf(int channel) { return timers[groupOf(channel)][ledc[channel].timer]; }

// Shows the channel's output on every pin attached to it. Called with ledcLock held.
void showLocked(int channel) { nivaloVirtualPwmShow(channel, ledc[channel].duty, timerOf(channel).bits); }

// The HAL's timer search, over the attached pins of the group: one with the same frequency and resolution, or
// failing that the first timer no attached pin uses.
bool matchingTimerLocked(int group, uint32_t freq, uint8_t bits, uint8_t *timer)
{
    for (const LedcPin &pin : ledcPins)
    {
        if (pin.channel >= 0 && groupOf(pin.channel) == group && pin.frequency == freq && pin.bits == bits)
        {
            *timer = ledc[pin.channel].timer;
            return true;
        }
    }
    return false;
}

bool freeTimerLocked(int group, uint8_t *timer)
{
    unsigned used = 0U;
    for (const LedcPin &pin : ledcPins)
    {
        if (pin.channel >= 0 && groupOf(pin.channel) == group) used |= 1U << ledc[pin.channel].timer;
    }
    for (uint8_t each = 0U; each < SOC_LEDC_TIMER_NUM; ++each)
    {
        if ((used & (1U << each)) == 0U)
        {
            *timer = each;
            return true;
        }
    }
    return false;
}

// ledcAttachChannel: a used channel takes the pin with its own frequency and resolution; a free one gets a timer.
bool attachChannelLocked(uint8_t pin, uint32_t freq, uint8_t bits, uint8_t channel)
{
    if (channel >= LedcChannels || freq == 0U || bits == 0U || bits > LedcMaxBits) return false;
    if (pin >= SOC_GPIO_PIN_COUNT || ledcPins[pin].channel >= 0) return false;
    gpioPins[pin].store(false);
    LedcChannel &state = ledc[channel];
    if (!state.used)
    {
        const int group = groupOf(channel);
        uint8_t timer = 0U;
        if (!matchingTimerLocked(group, freq, bits, &timer))
        {
            if (!freeTimerLocked(group, &timer)) return false;
            const uint32_t actual = achievable(channel, freq, bits);
            if (actual == 0U) return false;
            timers[group][timer].frequency = actual;
            timers[group][timer].bits = bits;
        }
        state.used = true;
        state.timer = timer;
    }
    ledcPins[pin].channel = (int8_t)channel;
    ledcPins[pin].bits = timerOf(channel).bits;
    ledcPins[pin].frequency = freq;
    nivaloVirtualPwmAttach(pin, channel, state.duty, timerOf(channel).bits);
    return true;
}

// ledcAttach: the lowest free channel; on the ESP32, if that is a high-speed one and fails, the lowest free
// low-speed one.
bool attachLocked(uint8_t pin, uint32_t freq, uint8_t bits)
{
    int first = -1;
    for (int channel = 0; channel < LedcChannels && first < 0; ++channel)
    {
        if (!ledc[channel].used) first = channel;
    }
    if (first < 0) return false;
    if (attachChannelLocked(pin, freq, bits, (uint8_t)first)) return true;
#if defined(SOC_LEDC_SUPPORT_HS_MODE)
    if (groupOf(first) == 0)
    {
        for (int channel = SOC_LEDC_CHANNEL_NUM; channel < LedcChannels; ++channel)
        {
            if (!ledc[channel].used) return attachChannelLocked(pin, freq, bits, (uint8_t)channel);
        }
    }
#endif
    return false;
}

// ledcDetach: the pin is the GPIO's output again (digitalWrite needs a pinMode first); its channel is free once no
// other pin uses it.
bool detachLocked(uint8_t pin)
{
    if (pin >= SOC_GPIO_PIN_COUNT || ledcPins[pin].channel < 0) return false;
    const int channel = ledcPins[pin].channel;
    ledcPins[pin] = LedcPin();
    nivaloVirtualPwmDetach(pin);
    for (const LedcPin &other : ledcPins)
    {
        if (other.channel == channel) return true;
    }
    ledc[channel].used = false;
    return true;
}

// ledcWrite and ledcWriteChannel: the duty, at most 2^bits (fully on). As the core, a write to a pin clamps with the
// resolution the pin was given (a later change of a timer it shares doesn't move it), one to a channel with its timer's.
void writeLocked(int channel, uint32_t duty, uint8_t bits)
{
    const uint32_t maximum = 1U << bits;
    ledc[channel].duty = duty > maximum ? maximum : duty;
    showLocked(channel);
}

// ledcChangeFrequency and ledcWriteTone: the pin's timer, which every channel on it follows, at a new frequency and
// resolution; 0 and nothing changed when the driver can't make it.
uint32_t changeLocked(uint8_t pin, uint32_t freq, uint8_t bits)
{
    if (pin >= SOC_GPIO_PIN_COUNT || ledcPins[pin].channel < 0) return 0U;
    const int channel = ledcPins[pin].channel;
    const uint32_t actual = achievable(channel, freq, bits);
    if (actual == 0U) return 0U;
    LedcTimer &timer = timerOf(channel);
    timer.frequency = actual;
    timer.bits = bits;
    ledcPins[pin].bits = bits;
    ledcPins[pin].frequency = freq;
    for (int each = 0; each < LedcChannels; ++each)
    {
        if (ledc[each].used && groupOf(each) == groupOf(channel) && ledc[each].timer == ledc[channel].timer) showLocked(each);
    }
    return actual;
}

int8_t channelOf(uint8_t pin) { return pin < SOC_GPIO_PIN_COUNT ? ledcPins[pin].channel : (int8_t)-1; }
} // namespace

extern "C" {

// Time since the program started, never cut to 32 bits: a run lasts at most an hour, so neither wraps, and a
// sketch's 64-bit unsigned long (the host's) subtracts as its 32-bit one does on the board.
unsigned long millis(void) { return (unsigned long)(nivaloVirtualMicros() / 1000ULL); }
unsigned long micros(void) { return (unsigned long)nivaloVirtualMicros(); }

// As the board's: a FreeRTOS delay, so a task deleted while it waits here ends.
void delay(uint32_t ms) { vTaskDelay(ms / portTICK_PERIOD_MS); }
void delayMicroseconds(uint32_t us)
{
    if (nivaloCheckMode()) nivaloCheckSleep(us);
    else std::this_thread::sleep_for(std::chrono::microseconds(us));
}
void yield(void)
{
    if (nivaloCheckMode()) nivaloCheckSleep(0U);
    else std::this_thread::yield();
}

void pinMode(uint8_t pin, uint8_t mode)
{
#if defined(RGB_BUILTIN)
    // The kit's RGB LED: its data GPIO, as the HAL does.
    if (pin == RGB_BUILTIN) pin = PIN_RGB_LED;
#endif
    // As the core's: a pin that isn't the GPIO's has its bus cleared first, so one LEDC holds gives its channel back
    // and a later ledcAttach or analogWrite attaches it again.
    {
        std::lock_guard<std::mutex> guard(ledcLock);
        (void)detachLocked(pin);
    }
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
    gpioPins[pin].store(true);
}

void digitalWrite(uint8_t pin, uint8_t val)
{
#if defined(RGB_BUILTIN)
    if (pin == RGB_BUILTIN)
    {
        const uint8_t level = val != 0U ? RGB_BRIGHTNESS : 0U;
        rgbLedWrite(RGB_BUILTIN, level, level, level);
        return;
    }
#endif
    if (!nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "digitalWrite", "this GPIO can't be driven");
        return;
    }
    if (!gpioPins[pin].load())
    {
        // As the core since Arduino-ESP32 3: the level of a pin pinMode hasn't made a GPIO stays as it is. The
        // core's line, which the board recipe's log level leaves out, is the serial line here.
        char why[96];
        snprintf(why, sizeof(why), "IO %u is not set as GPIO. Execute pinMode(%u, OUTPUT) first", (unsigned)pin,
                 (unsigned)pin);
        nivaloVirtualPinRefused(pin, "digitalWrite", why);
        return;
    }
    nivaloVirtualPinWrite(pin, val ? 1U : 0U);
}

// The core's RGB LED driver (RMT): the LED on the pin shows on while any colour isn't 0; the colour isn't kept.
void rgbLedWriteOrdered(uint8_t pin, rgb_led_color_order_t, uint8_t red_val, uint8_t green_val, uint8_t blue_val)
{
#if defined(RGB_BUILTIN)
    if (pin == RGB_BUILTIN) pin = PIN_RGB_LED;
#endif
    if (!nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "rgbLedWrite", "this GPIO can't be driven");
        return;
    }
    nivaloVirtualLedWrite(pin, red_val != 0U || green_val != 0U || blue_val != 0U);
}

void rgbLedWrite(uint8_t pin, uint8_t red_val, uint8_t green_val, uint8_t blue_val)
{
    rgbLedWriteOrdered(pin, RGB_BUILTIN_LED_COLOR_ORDER, red_val, green_val, blue_val);
}

void neopixelWrite(uint8_t pin, uint8_t red_val, uint8_t green_val, uint8_t blue_val)
{
    rgbLedWrite(pin, red_val, green_val, blue_val);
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

uint32_t analogReadMilliVolts(uint8_t pin)
{
    if (!hasAdc(pin) || !nivaloVirtualPinExists(pin))
    {
        nivaloVirtualPinRefused(pin, "analogReadMilliVolts", "this GPIO has no ADC channel");
        return 0U;
    }
    gpioPins[pin].store(false);
    if (nivaloCheckMode()) nivaloCheckPinsAnalog(pin);
    return nivaloVirtualAnalogMillivolts(pin);
}

uint16_t analogRead(uint8_t pin)
{
    if (!hasAdc(pin) || !nivaloVirtualPinExists(pin))
    {
        nivaloVirtualPinRefused(pin, "analogRead", "this GPIO has no ADC channel");
        return 0U;
    }
    gpioPins[pin].store(false);
    if (nivaloCheckMode()) nivaloCheckPinsAnalog(pin);
    // The voltage from outside (a checks file, an input), ideally converted (round(mV x (2^bits - 1) / 3300));
    // otherwise a fixed reading, mid-scale at the returned resolution (2048 at 12 bits).
    uint16_t millivolts = 0U;
    if (nivaloVirtualPinMillivolts(pin, &millivolts))
        return (uint16_t)lround((double)millivolts * (double)((1UL << analogReadBits) - 1UL) / 3300.0);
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

// analogWrite's frequency and resolution: an attached pin's timer changes now (and the setting stays as it was when
// it can't); otherwise the setting is for the next pin analogWrite attaches.
void analogWriteResolution(uint8_t pin, uint8_t bits)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    if (channelOf(pin) >= 0 && changeLocked(pin, analogWriteHz, bits) == 0U) return;
    analogWriteBits = bits;
}

void analogWriteFrequency(uint8_t pin, uint32_t freq)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    if (channelOf(pin) >= 0 && changeLocked(pin, freq, analogWriteBits) == 0U) return;
    analogWriteHz = freq;
}

// analogWrite: a negative value changes nothing; the pin is attached on first use; the Arduino maximum, 2^bits - 1,
// and above are fully on.
void analogWrite(uint8_t pin, int value)
{
    if (value < 0 || pin >= SOC_GPIO_PIN_COUNT) return;
    if (!nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "analogWrite", "this GPIO can't be driven");
        return;
    }
    std::lock_guard<std::mutex> guard(ledcLock);
    if (channelOf(pin) < 0)
    {
        gpioPins[pin].store(false);
        if (!attachLocked(pin, analogWriteHz, analogWriteBits)) return;
    }
    const uint32_t maximum = (1U << ledcPins[pin].bits) - 1U;
    writeLocked(channelOf(pin), (uint32_t)value >= maximum ? maximum + 1U : (uint32_t)value, ledcPins[pin].bits);
}

bool ledcAttachChannel(uint8_t pin, uint32_t freq, uint8_t resolution, uint8_t channel)
{
    if (!nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "ledcAttachChannel", "this GPIO can't be driven");
        return false;
    }
    std::lock_guard<std::mutex> guard(ledcLock);
    return attachChannelLocked(pin, freq, resolution, channel);
}

bool ledcAttach(uint8_t pin, uint32_t freq, uint8_t resolution)
{
    if (!nivaloVirtualPinCanOutput(pin))
    {
        nivaloVirtualPinRefused(pin, "ledcAttach", "this GPIO can't be driven");
        return false;
    }
    std::lock_guard<std::mutex> guard(ledcLock);
    return attachLocked(pin, freq, resolution);
}

bool ledcDetach(uint8_t pin)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    return detachLocked(pin);
}

bool ledcWrite(uint8_t pin, uint32_t duty)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    if (channelOf(pin) < 0) return false;
    writeLocked(channelOf(pin), duty, ledcPins[pin].bits);
    return true;
}

bool ledcWriteChannel(uint8_t channel, uint32_t duty)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    if (channel >= LedcChannels || !ledc[channel].used) return false;
    writeLocked(channel, duty, timerOf(channel).bits);
    return true;
}

uint32_t ledcRead(uint8_t pin)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    return channelOf(pin) < 0 ? 0U : ledc[channelOf(pin)].duty;
}

uint32_t ledcReadFreq(uint8_t pin)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    // As the HAL: 0 while the pin's duty is 0.
    if (channelOf(pin) < 0 || ledc[channelOf(pin)].duty == 0U) return 0U;
    return timerOf(channelOf(pin)).frequency;
}

uint32_t ledcChangeFrequency(uint8_t pin, uint32_t freq, uint8_t resolution)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    return changeLocked(pin, freq, resolution);
}

// A tone: the pin's timer at freq with 10 bits, at half duty; 0 Hz turns the output off.
uint32_t ledcWriteTone(uint8_t pin, uint32_t freq)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    if (channelOf(pin) < 0) return 0U;
    if (freq == 0U)
    {
        writeLocked(channelOf(pin), 0U, ledcPins[pin].bits);
        return 0U;
    }
    const uint32_t actual = changeLocked(pin, freq, 10U);
    if (actual == 0U) return 0U;
    writeLocked(channelOf(pin), 0x200U, ledcPins[pin].bits);
    return actual;
}

uint32_t ledcWriteNote(uint8_t pin, note_t note, uint8_t octave)
{
    static const uint16_t base[12] = {4186, 4435, 4699, 4978, 5274, 5588, 5920, 6272, 6645, 7040, 7459, 7902};
    if (octave > 8U || note >= NOTE_MAX) return 0U;
    return ledcWriteTone(pin, (uint32_t)base[note] / (uint32_t)(1U << (8U - octave)));
}

// The virtual board shows the duty without the inversion.
bool ledcOutputInvert(uint8_t pin, bool)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    return channelOf(pin) >= 0;
}

// A fade ends at once at its target duty, and its callback runs at once, on the sketch's task.
bool ledcFade(uint8_t pin, uint32_t, uint32_t target_duty, int)
{
    std::lock_guard<std::mutex> guard(ledcLock);
    if (channelOf(pin) < 0) return false;
    writeLocked(channelOf(pin), target_duty, ledcPins[pin].bits);
    return true;
}

// The callback is an interrupt on the board: check mode doesn't run it.
bool ledcFadeWithInterruptArg(uint8_t pin, uint32_t start_duty, uint32_t target_duty, int max_fade_time_ms,
                              void (*userFunc)(void *), void *arg)
{
    if (nivaloCheckMode() && userFunc != nullptr)
    {
        char words[140];
        snprintf(words, sizeof(words),
                 "the sketch starts its own interrupt at the end of a fade on GPIO %u; checks run only setup() and loop()",
                 (unsigned)pin);
        nivaloCheckCannot(words);
    }
    if (!ledcFade(pin, start_duty, target_duty, max_fade_time_ms)) return false;
    if (userFunc != nullptr) userFunc(arg);
    return true;
}

bool ledcFadeWithInterrupt(uint8_t pin, uint32_t start_duty, uint32_t target_duty, int max_fade_time_ms, void (*userFunc)(void))
{
    return ledcFadeWithInterruptArg(pin, start_duty, target_duty, max_fade_time_ms, callPlain, reinterpret_cast<void *>(userFunc));
}

volatile uint32_t *nivaloVirtualPortRegister(int port)
{
    static volatile uint32_t words[2] = {0U, 0U};
    if (nivaloCheckMode()) nivaloCheckCannot("the sketch drives pins through the chip's GPIO registers, which checks don't follow");
    static std::atomic<bool> told{false};
    if (!told.exchange(true))
    {
        static const char line[] = "[virtual board] GPIO registers: not simulated; writes there drive no pin\r\n";
        nivaloVirtualSerialWrite(reinterpret_cast<const uint8_t *>(line), sizeof(line) - 1U);
    }
    return &words[port != 0 ? 1 : 0];
}

// Interrupts are recorded; they fire when an input changes, which on the virtual board only the editor's
// panel can make happen (it comes with input pins).
void attachInterruptArg(uint8_t pin, voidFuncPtrArg handler, void *arg, int mode)
{
    if (nivaloCheckMode())
    {
        char words[120];
        snprintf(words, sizeof(words), "the sketch starts its own interrupt on GPIO %u; checks run only setup() and loop()",
                 (unsigned)pin);
        nivaloCheckCannot(words);
    }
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
    // Check mode (virtual/check/CheckMode.h) runs setup() and loop() on its own clock, and ends the program itself.
    if (nivaloCheckMode()) nivaloCheckMain();
    (void)xTaskGetCurrentTaskHandle();
    // A device run's wiring and its inputs, before setup() (virtual/check/CheckInputs.h).
    nivaloInputsStart();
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

bool nivaloVirtualPinHasAdc(int pin) { return pin >= 0 && pin < 256 && hasAdc((uint8_t)pin); }

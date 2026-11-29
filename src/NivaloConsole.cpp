#include "NivaloConsole.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "NivaloOtaPolicy.h"

namespace
{
// FNV-1a of the last line any console wrote: the same line straight after it is dropped, so a step
// that is retried and fails the same way prints once.
uint32_t lastLineHash = 0U;
bool bannerPrinted = false;
char bannerLines[2][NivaloConsole::LineCapacity] = {{0}};

uint32_t hashLine(const char *text)
{
    uint32_t hash = 2166136261UL;
    for (const unsigned char *cursor = reinterpret_cast<const unsigned char *>(text); *cursor != '\0'; ++cursor)
    {
        hash = (hash ^ *cursor) * 16777619UL;
    }
    return hash == 0U ? 1U : hash;
}

// "Nivalo " and the formatted text, cut to capacity. Control bytes (an SSID may hold any) become
// '?', so the text is always exactly one line.
void formatLine(char *output, size_t capacity, const char *format, va_list arguments)
{
    static const char Prefix[] = "Nivalo ";
    const size_t prefix = sizeof(Prefix) - 1U;
    memcpy(output, Prefix, prefix);
    output[prefix] = '\0';
    vsnprintf(output + prefix, capacity - prefix, format, arguments);
    for (char *cursor = output; *cursor != '\0'; ++cursor)
    {
        const unsigned char value = static_cast<unsigned char>(*cursor);
        if (value < 0x20U || value == 0x7FU)
        {
            *cursor = '?';
        }
    }
}

void formatInto(char *output, size_t capacity, const char *format, ...) __attribute__((format(printf, 3, 4)));
void formatInto(char *output, size_t capacity, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    formatLine(output, capacity, format, arguments);
    va_end(arguments);
}

#if ARDUINO_USB_CDC_ON_BOOT
// The native USB console (ESP32-S3 USB-Serial/JTAG or TinyUSB CDC). Without a host the core keeps
// the newest bytes in its 256-byte ring buffer and never waits. A host that is attached but has
// stopped reading would hold every write for up to 100 ms, so a reading host gets up to 20 ms to
// make room once, and after that lines are dropped until it reads again.
const size_t UsbRingBytes = 256U;
const unsigned long UsbStallWaitMs = 20UL;
const unsigned long UsbWatchIntervalMs = 250UL;
bool usbHostAttached = false;
bool usbHostStalled = false;
// Bytes written while no host was attached; more than the ring holds means some were lost.
size_t usbUnseenBytes = 0U;
uint32_t usbReplayGeneration = 0U;
unsigned long usbLastWatch = 0U;

bool usbRoomFor(size_t length)
{
    if (!Serial)
    {
        usbUnseenBytes += length;
        return true;
    }
    if ((size_t)Serial.availableForWrite() >= length)
    {
        return true;
    }
    if (!usbHostStalled)
    {
        const unsigned long started = millis();
        while ((size_t)Serial.availableForWrite() < length && millis() - started < UsbStallWaitMs)
        {
            delay(1);
        }
        if ((size_t)Serial.availableForWrite() >= length)
        {
            return true;
        }
    }
    usbHostStalled = true;
    return false;
}

// A host that attached after more output than the ring holds, or that reads again after lines
// were dropped, is sent the banner and the current phases again.
void usbWatchHost()
{
    const unsigned long now = millis();
    if (now - usbLastWatch < UsbWatchIntervalMs)
    {
        return;
    }
    usbLastWatch = now;
    const bool attached = (bool)Serial;
    if (attached && !usbHostAttached && usbUnseenBytes > UsbRingBytes)
    {
        usbReplayGeneration++;
    }
    if (attached)
    {
        usbUnseenBytes = 0U;
        if (usbHostStalled && (size_t)Serial.availableForWrite() >= UsbRingBytes / 2U)
        {
            usbHostStalled = false;
            usbReplayGeneration++;
        }
    }
    usbHostAttached = attached;
}
#endif

void writeLine(Print &output, const char *text)
{
    const size_t length = strlen(text);
#if ARDUINO_USB_CDC_ON_BOOT
    if (&output == static_cast<Print *>(&Serial) && !usbRoomFor(length + 2U))
    {
        return;
    }
#endif
    output.write(reinterpret_cast<const uint8_t *>(text), length);
    output.write(reinterpret_cast<const uint8_t *>("\r\n"), 2U);
}
} // namespace

void nivaloUrlHost(const char *url, char *output, size_t capacity)
{
    if (capacity == 0U)
    {
        return;
    }
    output[0] = '\0';
    if (url == NULL)
    {
        return;
    }
    const char *scheme = strstr(url, "://");
    const char *start = scheme == NULL ? url : scheme + 3;
    size_t length = strcspn(start, ":/?#");
    if (length >= capacity)
    {
        length = capacity - 1U;
    }
    for (size_t index = 0U; index < length; ++index)
    {
        output[index] = (char)tolower((unsigned char)start[index]);
    }
    output[length] = '\0';
}

void nivaloDescribeEnvironment(const char *apiUrl, char *output, size_t capacity)
{
    char host[96];
    nivaloUrlHost(apiUrl, host, sizeof(host));
    static const char Domain[] = ".nivalo.io";
    const size_t length = strlen(host);
    const size_t domain = sizeof(Domain) - 1U;
    const bool nivalo = length > domain && strcmp(host + length - domain, Domain) == 0;
    if (host[0] == '\0')
    {
        snprintf(output, capacity, "no API origin");
    }
    else if (nivalo && strstr(host, "staging") != NULL)
    {
        snprintf(output, capacity, "staging");
    }
    else if (nivalo)
    {
        snprintf(output, capacity, "production");
    }
    else
    {
        snprintf(output, capacity, "API %s", host);
    }
}

void NivaloConsole::configure(const NivaloLogConfig &config)
{
    _config = config;
#if ARDUINO_USB_CDC_ON_BOOT
    _replayed = usbReplayGeneration;
#endif
}

bool NivaloConsole::enabled(NivaloLogLevel level) const
{
    return level != NIVALO_LOG_OFF && _config.level != NIVALO_LOG_OFF && level <= _config.level;
}

void NivaloConsole::line(NivaloLogLevel level, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    vline(level, format, arguments);
    va_end(arguments);
}

void NivaloConsole::vline(NivaloLogLevel level, const char *format, va_list arguments)
{
    if (!enabled(level))
    {
        return;
    }
    char text[LineCapacity];
    formatLine(text, sizeof(text), format, arguments);
    emit(level, text, false);
}

void NivaloConsole::state(NivaloLogLevel level, const char *format, ...)
{
    if (_config.level == NIVALO_LOG_OFF)
    {
        return;
    }
    char text[LineCapacity];
    va_list arguments;
    va_start(arguments, format);
    formatLine(text, sizeof(text), format, arguments);
    va_end(arguments);
    // Kept even when this level is filtered out, so a later return to it still counts as a change.
    if (strcmp(text, _state) == 0)
    {
        return;
    }
    memcpy(_state, text, sizeof(_state));
    _stateLevel = level;
    if (enabled(level))
    {
        emit(level, text, false);
    }
}

void NivaloConsole::banner(const NivaloBannerInfo &info)
{
    if (bannerPrinted || !enabled(NIVALO_LOG_INFO))
    {
        return;
    }
    bannerPrinted = true;
    _ownsBanner = true;
    char environment[112];
    nivaloDescribeEnvironment(info.apiUrl, environment, sizeof(environment));
    formatInto(bannerLines[0], sizeof(bannerLines[0]), "library %s | firmware %s | %s | %s | %s",
               NIVALO_LIBRARY_VERSION, info.firmwareVersion != NULL ? info.firmwareVersion : "(version not set)",
               info.hardware != NULL ? info.hardware : "(hardware not named)", ESP.getChipModel(), environment);
    const NivaloImageIdentity &image = nivaloRunningImageIdentity();
    char product[96];
    if (image.productId[0] != '\0')
    {
        snprintf(product, sizeof(product), "product %s | security version %lu", image.productId,
                 (unsigned long)image.securityVersion);
    }
    else
    {
        snprintf(product, sizeof(product), "no product ID, so OTA updates are refused");
    }
    if (info.storage != NULL)
    {
        formatInto(bannerLines[1], sizeof(bannerLines[1]), "%s | credentials %s", product, info.storage);
    }
    else
    {
        formatInto(bannerLines[1], sizeof(bannerLines[1]), "%s", product);
    }
    emit(NIVALO_LOG_INFO, bannerLines[0], true);
    emit(NIVALO_LOG_INFO, bannerLines[1], true);
}

void NivaloConsole::service()
{
#if ARDUINO_USB_CDC_ON_BOOT
    if (_config.sink != NULL || (_config.output != NULL && _config.output != static_cast<Print *>(&Serial)))
    {
        return;
    }
    usbWatchHost();
    if (_replayed != usbReplayGeneration)
    {
        _replayed = usbReplayGeneration;
        replay();
    }
#endif
}

void NivaloConsole::replay()
{
    if (_ownsBanner && enabled(NIVALO_LOG_INFO))
    {
        emit(NIVALO_LOG_INFO, bannerLines[0], true);
        emit(NIVALO_LOG_INFO, bannerLines[1], true);
    }
    if (_state[0] != '\0' && enabled(_stateLevel))
    {
        emit(_stateLevel, _state, true);
    }
}

void NivaloConsole::emit(NivaloLogLevel level, const char *text, bool repeat)
{
    const uint32_t hash = hashLine(text);
    if (!repeat && hash == lastLineHash)
    {
        return;
    }
    lastLineHash = hash;
    if (_config.sink != NULL)
    {
        _config.sink(level, text, _config.sinkContext);
        return;
    }
    writeLine(_config.output != NULL ? *_config.output : static_cast<Print &>(Serial), text);
}

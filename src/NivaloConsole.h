#ifndef NIVALO_CONSOLE_H
#define NIVALO_CONSOLE_H

// Human-readable status lines on the serial console: a boot banner, one line per phase change and
// OTA progress. They share the port with the CLI's NDJSON frames, so a line is always written
// whole from the task that runs begin() and loop() (the one that writes the frames, never in the
// middle of one), and starts with "Nivalo ", never '{'. Secrets (Wi-Fi password, claim and setup
// codes, MQTT password, keys) are never passed in. Control characters in a line (an SSID can hold
// any byte) are replaced, so a line can never break into another frame.

#include <Arduino.h>
#include <stdarg.h>

// The library release (library.json and library.properties), shown in the boot banner.
#define NIVALO_LIBRARY_VERSION "0.2.0"

enum NivaloLogLevel
{
    NIVALO_LOG_OFF = 0,
    // The board cannot go on by itself: a person has to act.
    NIVALO_LOG_ERROR = 1,
    // Something failed and is retried.
    NIVALO_LOG_WARNING = 2,
    // The banner, phase changes and OTA progress (the default).
    NIVALO_LOG_INFO = 3
};

// Receives each line without a line ending, on the task that runs begin() and loop().
typedef void (*NivaloLogSink)(NivaloLogLevel level, const char *line, void *context);

struct NivaloLogConfig
{
    // NIVALO_LOG_OFF silences the library; a lower level keeps only the more severe lines.
    NivaloLogLevel level = NIVALO_LOG_INFO;
    // Where lines are written; NULL is Serial. On a USB CDC console (ESP32-S3 native USB) a line
    // is dropped rather than waited on when a host stops reading. Unused when sink is set.
    Print *output = NULL;
    // Routes every line to the application instead of a stream.
    NivaloLogSink sink = NULL;
    void *sinkContext = NULL;
};

struct NivaloBannerInfo
{
    const char *firmwareVersion = NULL;
    const char *hardware = NULL;
    // The API origin, or a URL on it such as the claim URL: it names the environment.
    const char *apiUrl = NULL;
    // How credentials are stored, or NULL when this caller does not know.
    const char *storage = NULL;
};

class NivaloConsole
{
public:
    static const size_t LineCapacity = 224U;

    void configure(const NivaloLogConfig &config);
    bool enabled(NivaloLogLevel level) const;
    // One event line, printf-style ("Nivalo " is prepended).
    void line(NivaloLogLevel level, const char *format, ...) __attribute__((format(printf, 3, 4)));
    void vline(NivaloLogLevel level, const char *format, va_list arguments) __attribute__((format(printf, 3, 0)));
    // The current phase: printed only when it differs from this console's previous phase, and
    // again for a USB serial host that attaches after earlier lines were lost.
    void state(NivaloLogLevel level, const char *format, ...) __attribute__((format(printf, 3, 4)));
    // Build, environment, product and storage: once per boot across every console.
    void banner(const NivaloBannerInfo &info);
    // Call from loop().
    void service();

private:
    void emit(NivaloLogLevel level, const char *text, bool repeat);
    void replay();

    NivaloLogConfig _config;
    char _state[LineCapacity] = {0};
    NivaloLogLevel _stateLevel = NIVALO_LOG_INFO;
    bool _ownsBanner = false;
    uint32_t _replayed = 0U;
};

// "production", "staging" or "API <host>" for an API URL.
void nivaloDescribeEnvironment(const char *apiUrl, char *output, size_t capacity);
// The host of an http(s) URL, or "" when there is none.
void nivaloUrlHost(const char *url, char *output, size_t capacity);

#endif

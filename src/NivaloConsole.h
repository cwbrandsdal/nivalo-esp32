#ifndef NIVALO_CONSOLE_H
#define NIVALO_CONSOLE_H

// Human-readable status lines on the serial console: a boot banner, one line per phase change and
// OTA progress. They share the port with the CLI's NDJSON frames and must never delay one, so:
// - a line is formatted whole, with its line ending, into a small queue, and that is all the
//   reporting code does: it never writes to the port, waits or calls back;
// - service() (from loop()) and pump() write to Serial only as many bytes as it accepts at once
//   (availableForWrite()), so nothing waits for the port or a USB host. A full queue drops whole
//   lines; once the queue drains the number dropped is printed, with the banner and the current
//   phases again;
// - before a CLI frame, nivaloConsoleBeforeFrame() tells the frame writer whether a line is partly
//   written, so the frame is written in one piece that starts with a line end then; queued lines
//   wait behind the frame;
// - a sink or another output is called only from service(), never from inside an operation.
// Lines start with "Nivalo ", never '{', and have control bytes replaced, so one can never break
// into a frame. Secrets (Wi-Fi password, claim and setup codes, MQTT password, keys, signed URLs)
// are never passed in; URLs are reduced to their host (nivaloUrlHost()).

#include <Arduino.h>
#include <stdarg.h>

#include "NivaloCliReply.h"
#include "NivaloUrlHost.h"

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

// Receives each line without a line ending, from service() in loop().
typedef void (*NivaloLogSink)(NivaloLogLevel level, const char *line, void *context);

struct NivaloLogConfig
{
    // NIVALO_LOG_OFF silences the library; a lower level keeps only the more severe lines.
    NivaloLogLevel level = NIVALO_LOG_INFO;
    // Where lines are written; NULL is Serial, which is never waited on. Another Print is written
    // whole lines at a time from service(), like a sink. Unused when sink is set.
    Print *output = NULL;
    // Routes every line to the application instead of a stream.
    NivaloLogSink sink = NULL;
    void *sinkContext = NULL;
};

struct NivaloBannerInfo
{
    const char *firmwareVersion = NULL;
    const char *hardware = NULL;
    // The API origin, or a URL on it such as the claim URL: only its host is used, to name the
    // environment.
    const char *apiUrl = NULL;
    // How credentials are stored, or NULL when this caller does not know.
    const char *storage = NULL;
};

class NivaloConsole
{
public:
    // Longest line, without its line ending; longer ones are cut.
    static const size_t LineCapacity = 224U;

    void configure(const NivaloLogConfig &config);
    bool enabled(NivaloLogLevel level) const;
    // One event line, printf-style ("Nivalo " is prepended). Queued only.
    void line(NivaloLogLevel level, const char *format, ...) __attribute__((format(printf, 3, 4)));
    void vline(NivaloLogLevel level, const char *format, va_list arguments) __attribute__((format(printf, 3, 0)));
    // The current phase: queued only when it differs from this console's previous phase, and again
    // after lines were dropped.
    void state(NivaloLogLevel level, const char *format, ...) __attribute__((format(printf, 3, 4)));
    // Build, environment, product and storage: once per boot across every console.
    void banner(const NivaloBannerInfo &info);
    // From loop(): writes what Serial accepts now, hands lines to a sink or another output, and
    // after drops queues the banner and this console's phase again.
    void service();
    // Writes what Serial accepts now and nothing else (no sink or other output): for a loop that
    // must not be held up, such as an OTA download.
    void pump();

private:
    void enqueue(NivaloLogLevel level, const char *text, bool repeat);
    void replay();

    NivaloLogConfig _config;
    char _state[LineCapacity] = {0};
    NivaloLogLevel _stateLevel = NIVALO_LOG_INFO;
    bool _ownsBanner = false;
    uint32_t _replayed = 0U;
};

// A CLI frame is about to be written to port. True when a diagnostic line was partly written
// there: it is taken off the queue (its rest dropped and counted) and the caller must start the
// frame with a line end in the same write as the frame, so the two can only be lost together.
bool nivaloConsoleBeforeFrame(Print *port);
// The port with an unfinished line left by a reply cut short (NivaloCliReply). The console writes
// the line end there before its next line; the next reply does the same.
NivaloOpenLine &nivaloConsoleOpenLine();

#endif

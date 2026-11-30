#ifndef NIVALO_CONSOLE_H
#define NIVALO_CONSOLE_H

// Human-readable status lines on the serial console: a boot banner, one line per phase change and
// OTA progress. They share the port with the CLI's NDJSON frames and must never delay or break
// one, so (NivaloConsoleQueue.h):
// - a line is formatted whole, with its line ending, into a small queue, and that is all the
//   reporting code does: it never writes to the port, waits or calls back;
// - service() (from loop()) and pump() write to Serial only as many bytes as it accepts at once
//   (availableForWrite()), so nothing waits for the port or a USB host. A full queue drops whole
//   lines; once the queue drains the number dropped is printed, with the banner and the current
//   phases again;
// - while a provisioning CLI session is active on a port (from the first CLI byte read there
//   until a few seconds pass with no CLI traffic and no reply owed) nothing of the console's is
//   written to that port, and each CLI reply is one complete frame in one write;
// - a sink or another output is called only from service(), never from inside an operation.
// Lines start with "Nivalo ", never '{', and have control bytes replaced, so one can never be
// taken for a frame. Secrets (Wi-Fi password, claim and setup codes, MQTT password, keys, signed
// URLs) are never passed in; URLs are reduced to their host (nivaloUrlHost()).

#include <Arduino.h>
#include <stdarg.h>

#include "NivaloConsoleQueue.h"
#include "NivaloUrlHost.h"

// The library release (library.json and library.properties), shown in the boot banner.
#define NIVALO_LIBRARY_VERSION "0.2.0"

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
    static const size_t LineCapacity = NivaloLineQueue<Print>::LineCapacity;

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

// The provisioning CLI on port: bytes were read there. Starts or extends its session.
void nivaloConsoleCliTraffic(Print *port);
// Whether a CLI reply is still owed on port (a CLI claim in progress): the session lasts until it
// is written.
void nivaloConsoleCliOwesReply(Print *port, bool owed);
// One CLI reply on port in one write (NivaloLineQueue::writeReply()): frame[0] is spare for a line
// end, frame[1] to frame[length - 1] the JSON and its '\n'. true when it went out whole.
bool nivaloConsoleWriteReply(Print *port, char *frame, size_t length);

#endif

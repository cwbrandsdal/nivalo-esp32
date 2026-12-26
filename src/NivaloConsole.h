#ifndef NIVALO_CONSOLE_H
#define NIVALO_CONSOLE_H

// Human-readable status lines on the serial console: a boot banner, one line per phase change and
// OTA progress. They share the port with the CLI's NDJSON frames and must never delay or break
// one, so (NivaloConsoleQueue.h):
// - a message is formatted whole into a small queue of whole lines (at most 128 bytes each with
//   the line ending; a longer message becomes several), and that is all the reporting code does:
//   it never writes to the port, waits or calls back;
// - service() (from loop()) and pump() write a line to Serial in one write, and only once
//   availableForWrite() can take all of it; until then it waits in the queue. So nothing waits
//   for the port or a USB host, and no line is ever half written. Where the SDK serves the chip's
//   USB and UART0 (USB CDC on boot, or the S2 with NIVALO_SDK_USB_CDC), UART0 gets the same lines
//   through a queue of its own while the SDK serves setup there (nivaloConsoleSetupOnUart0(),
//   NivaloSerialPorts.h). A full queue drops its oldest
//   line; once the queue drains the number dropped is printed, with the banner and the current
//   phases again;
// - once a provisioning CLI request starts on a port, nothing more of the console's is written
//   there until reboot; the CLI writes its replies as before;
// - a sink or another output is called only from service(), never from inside an operation.
// Lines start with "Nivalo ", never '{', and have control bytes replaced, so one can never be
// taken for a frame. Secrets (Wi-Fi password, claim and setup codes, MQTT password, keys, signed
// URLs) are never passed in; URLs are reduced to their host (nivaloUrlHost()).

#include <Arduino.h>
#include <stdarg.h>

#include "NivaloConsoleQueue.h"
#include "NivaloUrlHost.h"

// The library release (library.json and library.properties), shown in the boot banner. The release
// validator (scripts/prepare_registry_release.py) refuses a release where they differ.
#define NIVALO_LIBRARY_VERSION "2.1.0"

struct NivaloLogConfig
{
    // NIVALO_LOG_OFF silences the library; a lower level keeps only the more severe lines.
    NivaloLogLevel level = NIVALO_LOG_INFO;
    // Where lines are written; NULL is Serial, which is never waited on. The SDK's own ports (Serial,
    // and UART0 where the chip's USB is beside it) are written like it, a whole line once they take
    // all of it, also from pump(). Another Print is written whole lines at a time from service(),
    // like a sink. Unused when sink is set.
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
    // One event line, printf-style ("Nivalo " is prepended). Queued only, and not when it is the same as the
    // last line queued, so a step that is retried and fails the same way prints once.
    void line(NivaloLogLevel level, const char *format, ...) __attribute__((format(printf, 3, 4)));
    void vline(NivaloLogLevel level, const char *format, va_list arguments) __attribute__((format(printf, 3, 0)));
    // A line of the sketch's (Nivalo.log()), as line(), but queued also when it is the same as the last line:
    // each one is something that happened. It still counts as the last line.
    void sketchLine(NivaloLogLevel level, const char *format, ...) __attribute__((format(printf, 3, 4)));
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
    void queueLine(NivaloLogLevel level, bool repeat, const char *format, va_list arguments)
        __attribute__((format(printf, 4, 0)));
    void enqueue(NivaloLogLevel level, const char *text, bool repeat);
    void replay();

    NivaloLogConfig _config;
    char _state[LineCapacity] = {0};
    NivaloLogLevel _stateLevel = NIVALO_LOG_INFO;
    bool _ownsBanner = false;
    uint32_t _replayed = 0U;
};

// A provisioning CLI request started on port: nothing more of the console's is written there
// until reboot (NivaloLineQueue::cliStarted()), from any queue.
void nivaloConsoleCliStarted(Print *port);
// Whether the SDK serves setup on UART0 (NivaloProvisioning with its stock streams), which only the
// stream's owner decides. Off until it is set. Where UART0 is there beside the chip's USB
// (nivaloConsoleUart0()), the lines for the default output go to UART0 as well only while it does, so a
// sketch that keeps UART0 for another device gets no console line there. With CDC on boot on the S2 that
// holds also when setup isn't served on the USB (no receive queue, no USB task): the default output, and
// Serial named as the output, stay the USB, written through the SDK's writer (nivaloConsolePrimary()).
void nivaloConsoleSetupOnUart0(bool served);
// Whether a console line waits to be written on the main port (Serial), and how many were written there so far: a
// connection try that is due waits for them, a second at most (NivaloDevice::serviceConnection()). The mirror on UART0
// has no reader to wait for: it neither starts nor renews a wait.
bool nivaloConsoleWaiting();
uint32_t nivaloConsoleWritten();

#endif

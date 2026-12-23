#pragma once
#include <Arduino.h>
#include <math.h>                           // NAN
#include "NivaloBoard.h"                    // NIVALO_BOARD_SETUP_BUTTON_PIN
#include "NivaloExecutor.h"                 // NivaloOtaPhase

// The starter API (README, "Starter API"): one global Nivalo object for a standalone sketch.
//
//     #include <Nivalo.h>
//     void setup() { Nivalo.begin(); }
//     void loop() { Nivalo.loop(); }
//
// The build profile (platformio.ini, README "Build profile") supplies the environment, firmware
// identity and board. begin() starts one service task that claims the board, keeps it online and
// owns the serial ports: Serial and, in a build with USB CDC on boot, UART0 (Serial0) as well; with
// NIVALO_SDK_USB_CDC (the esp32s2 chip target) UART0, which is Serial there, and the S2's USB, which
// begin() starts (README, "Setup over USB"; write to that USB with Nivalo.log()). The sketch's own
// task never waits for the network, USB or flash. Call every
// method from the sketch's task (setup() and loop()); function handlers run there too, from
// Nivalo.loop().

// The board's BOOT button, for Nivalo.setupButton(): under a board profile its setup button (none
// on the Feather), otherwise the chip's BOOT pin, GPIO9 on the ESP32-C3 and ESP32-C6 and GPIO0 on the
// ESP32, ESP32-S2 and ESP32-S3, active low.
#if NIVALO_BOARD_PROFILE_SELECTED
#define NIVALO_BOOT_BUTTON NIVALO_BOARD_SETUP_BUTTON_PIN
#elif defined(CONFIG_IDF_TARGET_ESP32C3) || defined(CONFIG_IDF_TARGET_ESP32C6)
#define NIVALO_BOOT_BUTTON 9
#else
#define NIVALO_BOOT_BUTTON 0
#endif

// Only the SDK can make these, so Nivalo is the only NivaloClass and an argument view is always
// the SDK's (NivaloSketchFunctions.cpp).
class NivaloFacadeKey;
struct NivaloSketchAccess;

class NivaloArgs {
public:
    /// True for an exact, case-sensitive top-level key.
    bool has(const char *key) const;

    /// Required fields. False leaves out unchanged. Text lives through this call only.
    bool getBool(const char *key, bool &out) const;
    bool getInt(const char *key, int32_t &out) const;
    bool getNumber(const char *key, double &out) const;
    bool getString(const char *key, const char *&out) const;

    /// Optional fields. Only absence selects ifMissing. A wrong type still fails.
    bool getBool(const char *key, bool &out, bool ifMissing) const;
    bool getInt(const char *key, int32_t &out, int32_t ifMissing) const;
    bool getNumber(const char *key, double &out, double ifMissing) const;
    bool getString(const char *key, const char *&out, const char *ifMissing) const;

private:
    friend struct NivaloSketchAccess;
    // The command's prepared arguments (an ArduinoJson JsonObjectConst), borrowed for the call.
    explicit NivaloArgs(const void *arguments) : _arguments(arguments) {}
    const void *_arguments;
};

class NivaloReply {
public:
    /// Effect completed. Optional text accompanies the terminal ACK.
    static NivaloReply ok(const char *message = nullptr);
    /// Effect certainly did not happen.
    static NivaloReply fail(const char *message = nullptr);
    /// Effect may have happened.
    static NivaloReply unknown(const char *message = nullptr);
    /// Work has started. Save the token and complete it later.
    static NivaloReply pending();

private:
    friend struct NivaloSketchAccess;
    // The message is copied when it is 1-95 bytes of protocol text, and left out otherwise (the
    // console says so; the outcome stays).
    NivaloReply(NivaloFunctionOutcome outcome, const char *message);
    NivaloFunctionOutcome _outcome;
    char _message[NivaloV11::MaxAckMessageBytes + 1U];
    bool _messageOmitted;
};

// What calling a function can do. NotStated leaves the level out of the catalog, which the cloud
// never reads as Safe (nivalo-protocol#6); a function that switches an output should state one.
// The values are fixed: code built against an earlier header keeps meaning the same levels.
enum class NivaloDanger { Safe = 0, Operational = 1, Disruptive = 2, Dangerous = 3, NotStated = 4 };

struct NivaloFunctionOptions {
    /// Optional catalog hints. The SDK copies valid values on registration.
    NivaloFunctionOptions(const char *displayName = nullptr,
                          NivaloDanger danger = NivaloDanger::NotStated,
                          const char *argumentExample = nullptr);
    /// The variable that shows what the function changed: the console shows its newest reading as the
    /// control's position (README, "Functions"). It only shows; it allows nothing.
    NivaloFunctionOptions &reports(const char *variable)
    {
        reportedVariable = variable;
        return *this;
    }

    // Shown in the console (1-128 bytes of text); what the firmware states calling it can do (the
    // product's own level decides how carefully a call is confirmed); a JSON object the console
    // offers as example arguments (at most 256 bytes).
    const char *displayName;
    NivaloDanger danger;
    const char *argumentExample;
    // reports(): a variable's name, or nullptr for none.
    const char *reportedVariable = nullptr;
};

// A setting's declaration beyond its type and default (README, "Settings"): for a number its range and unit,
// for any the label the console shows. Name what you set: {.min = 5, .max = 600, .unit = "s", .label = "Measure
// every"}, in this order. Numbers are kept in millionths: a float's default is its shortest decimal (100.1f is
// 100.1), and the value the sketch gets back is that same float; a bound is rounded to the nearest millionth, so one
// finer than that (0.0000006) can let a value just past it through.
struct NivaloSettingOptions {
    double min = NAN;
    double max = NAN;
    const char *unit = nullptr;
    const char *label = nullptr;
};
using NivaloSettingsCallback = void (*)();
template <typename> struct NivaloNotASettingType {
    static constexpr bool value = false;
};

using NivaloHandler = NivaloReply (*)(NivaloArgs);
// An update's progress, in order, on the sketch's task (Nivalo.loop()); it must return within
// milliseconds. NIVALO_OTA_PHASE_STARTING: latch the outputs safe; nothing is downloaded until this
// has returned. NIVALO_OTA_PHASE_FAILED: the update ended without a restart (keep them safe; a
// failed update alone never rearms anything). NIVALO_OTA_PHASE_RESTARTING: the board restarts
// next; setup() brings the outputs up safe again.
using NivaloOtaCallback = void (*)(NivaloOtaPhase);
// Updates on trial (README, "Updates on trial"): what the sketch's own check says of a new version. Good keeps it,
// GoBack returns the board to the previous version, Wait asks again on the next Nivalo.loop().
enum class NivaloTrial { Wait = 0, Good = 1, GoBack = 2 };
using NivaloTrialCheck = NivaloTrial (*)();

class NivaloClass {
public:
    /// Register before begin. False means the definition was refused.
    bool function(const char *name, NivaloHandler handler, NivaloFunctionOptions options = {});
    /// Register a live sketch-owned lvalue of static lifetime. Unit is optional.
    bool variable(const char *name, bool &value, const char *unit = nullptr);
    bool variable(const char *name, int &value, const char *unit = nullptr);
    bool variable(const char *name, unsigned int &value, const char *unit = nullptr);
    bool variable(const char *name, long &value, const char *unit = nullptr);
    bool variable(const char *name, unsigned long &value, const char *unit = nullptr);
    bool variable(const char *name, float &value, const char *unit = nullptr);
    bool variable(const char *name, double &value, const char *unit = nullptr);
    bool variable(const char *name, String &value, const char *unit = nullptr);

    /// Settings (README, "Settings"), before begin: a variable of the sketch, of static lifetime, whose
    /// value Nivalo keeps. Its value now is the default; from here on it holds the present value, which
    /// changes only inside Nivalo.loop(), every setting of a set at once, and survives restarts and
    /// updates: begin() puts the value the board kept into it. Don't assign it yourself. A variable is
    /// one setting only. False when refused: the sketch goes on without it, and begin() says why on the
    /// serial console. A set that comes before the sketch has copied the one before replaces it: a
    /// setting is how the board behaves from now on, so the sketch may skip a set.
    bool setting(const char *name, float &value, NivaloSettingOptions options = {});
    bool setting(const char *name, double &value, NivaloSettingOptions options = {});
    bool setting(const char *name, int &value, NivaloSettingOptions options = {});
    bool setting(const char *name, long &value, NivaloSettingOptions options = {});
    bool setting(const char *name, bool &value, NivaloSettingOptions options = {});
    bool setting(const char *name, String &value, NivaloSettingOptions options = {});
    template <typename T>
    bool setting(const char *, T &&, NivaloSettingOptions = {})
    {
        static_assert(NivaloNotASettingType<T>::value,
                      "Nivalo.setting() takes a variable of the sketch's own of type float, double, int, long, bool "
                      "or String, not const and not a temporary");
        return false;
    }
    /// Called from Nivalo.loop() right after new values reached the setting variables (the first
    /// Nivalo.loop() too, when begin() put the values the board kept into them), to configure the
    /// sketch from them. It is told, nothing more: Nivalo never calls a function because a setting
    /// changed. nullptr removes it.
    bool onSettings(NivaloSettingsCallback callback);

    /// Before begin: hold this pin (active low) for 3 s, once the board is running, to open the
    /// setup Wi-Fi. Without a call the SDK uses no pin at all, also on a board profile with a BOOT
    /// button: opt in with Nivalo.setupButton(NIVALO_BOOT_BUTTON), the board's BOOT button. -1 uses
    /// no pin. False after begin or for a pin that isn't a GPIO, which changes nothing.
    bool setupButton(int pin);
    /// Before begin: whether the setup protocol answers Wi-Fi scans (Add device's network list), with Arduino's
    /// scanner as its own. A sketch that runs Wi-Fi scans itself passes false: scans are then answered busy and Add
    /// device takes a typed network name. True by default. False after begin, which changes nothing.
    bool offerWifiScan(bool offer);
    /// Readings taken while offline are kept in flash and sent once the board is back (protocol v1.2, README
    /// "Readings kept while offline"): at most one per name every `seconds` (60 by default). 0 keeps none. Any time.
    void keepReadings(uint32_t seconds);
    /// Start the service. True means started locally. Setup or connection may still be pending.
    bool begin();
    /// Service one ready sketch callback and bounded local work, then return.
    void loop();
    /// Last observed live, confirmed MQTT session with a valid clock.
    bool connected() const;
    /// Set during setup. nullptr removes the hook.
    bool onOta(NivaloOtaCallback callback);
    /// Before begin: the sketch's own check of a new version on trial, after an update (README, "Updates on
    /// trial"). Nivalo.loop() calls it on each connection until it answers Good or GoBack; it must return within
    /// milliseconds. Without one, the version is kept once Nivalo has welcomed it and loop() has run for 10 s of
    /// that connection. False after begin, which changes nothing.
    bool onTrial(NivaloTrialCheck check);
    /// Sleep between measurements (README, "Sleep"): returns at once, and the board goes into deep sleep once
    /// Nivalo has nothing for it, waking `seconds` after this call (5 s to 7 days). After the wake the program
    /// starts over from setup(): measure and report once there, then call this; loop() only calls Nivalo.loop().
    /// The latest value counts, the same value again keeps the time, and 0 takes it back. What you report before
    /// it is sent first.
    void sleepFor(uint32_t seconds);

    /// Nonzero only inside this sketch's active function call.
    uint32_t functionToken() const;
    /// From the sketch loop, enqueue this pending invocation's terminal reply once.
    bool complete(uint32_t token, NivaloReply reply);

    // Reporting (README "Reporting"). Each returns local admission: true means queued (for
    // reportChanges(), also: nothing changed); false means refused at once (an invalid value, a
    // message over the protocol's limits, no usable session, or a full queue). Values are copied
    // before the call returns. A queued message is sent once MQTT takes it. After a refused
    // reportChanges(), the latest changed values follow by themselves once possible, until the
    // device's identity changes.
    /// Snapshot registered values and offer only first or changed readings.
    bool reportChanges();
    /// Record a deliberate numeric reading or literal raw text.
    bool telemetry(const char *name, double value, const char *unit = nullptr);
    bool telemetryRaw(const char *name, const char *raw, const char *unit = nullptr);
    /// Publish an event. Strict JSON data is structured. Other text is raw.
    bool publish(const char *name, const char *data = nullptr, const char *severity = "info");
    /// Record one named state observation. valueJson is one strict JSON value.
    bool state(const char *name, const char *valueJson);
    /// Local serial diagnostic, zero usage units.
    void log(const char *text);
    /// Send literal text to the web console as one billable event.
    bool logToConsole(const char *text, const char *severity = "info");

    // Use the global Nivalo.
    constexpr explicit NivaloClass(const NivaloFacadeKey &) {}
    NivaloClass(const NivaloClass &) = delete;
    NivaloClass &operator=(const NivaloClass &) = delete;
};

extern NivaloClass Nivalo;

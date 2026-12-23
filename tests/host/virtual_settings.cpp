// Settings as a sketch writes them (README, "Settings"): one of each type, an onSettings line, and a function that
// reports its variable. Compiled for the virtual board, as a board compiles a sketch (gnu++20).
#include <Nivalo.h>

#include <stdio.h>

float interval = 60;
double gain = 0.1;
int steps = 3;
long offset = -5;
bool enabled = true;
String mode = "eco";
bool light = false;

NivaloReply setLight(NivaloArgs args)
{
    bool on;
    if (!args.getBool("on", on)) return NivaloReply::fail("Expected on to be true or false");
    light = on;
    (void)Nivalo.reportChanges();
    return NivaloReply::ok(on ? "Light on" : "Light off");
}

void showSettings(const char *when = "")
{
    char line[176];
    snprintf(line, sizeof(line), "settings%s: interval %g, gain %g, steps %d, offset %ld, enabled %s, mode %s", when,
             interval, gain, steps, offset, enabled ? "true" : "false", mode.c_str());
    Nivalo.log(line);
}

void setup()
{
    Nivalo.setupButton(NIVALO_BOOT_BUTTON);
    Nivalo.setting("interval", interval, {.min = 5, .max = 600, .unit = "s", .label = "Measure every"});
    Nivalo.setting("gain", gain, {.min = 0, .max = 10, .label = "Gain"});
    Nivalo.setting("steps", steps, {.min = 1, .max = 10});
    Nivalo.setting("offset", offset);
    Nivalo.setting("enabled", enabled, {.label = "Enabled"});
    Nivalo.setting("mode", mode, {.label = "Mode"});
    Nivalo.variable("light", light);
    Nivalo.function("setLight", setLight,
                    NivaloFunctionOptions("Light", NivaloDanger::Operational, "{\"on\":true}").reports("light"));
    Nivalo.onSettings([] { showSettings(); });
    Nivalo.begin();
    // The values the board kept, there on the line after begin(), also without Wi-Fi or network time.
    showSettings(" after begin()");
}

void loop()
{
    static uint32_t shownAt = 0;
    if (millis() - shownAt >= 30000U)
    {
        shownAt = millis();
        showSettings();
    }
    Nivalo.loop();
}

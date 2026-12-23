// Version 2 of the settings sketch: offset removed, steps narrowed to 1-5, a new setting "brightness".
#include <Nivalo.h>

#include <stdio.h>

float interval = 60;
double gain = 0.1;
int steps = 3;
bool enabled = true;
String mode = "eco";
int brightness = 50;
bool light = false;

NivaloReply setLight(NivaloArgs args)
{
    bool on;
    if (!args.getBool("on", on)) return NivaloReply::fail("Expected on to be true or false");
    light = on;
    (void)Nivalo.reportChanges();
    return NivaloReply::ok(on ? "Light on" : "Light off");
}

void showSettings()
{
    char line[160];
    snprintf(line, sizeof(line), "settings v2: interval %g, gain %g, steps %d, enabled %s, mode %s, brightness %d", interval,
             gain, steps, enabled ? "true" : "false", mode.c_str(), brightness);
    Nivalo.log(line);
}

void setup()
{
    Nivalo.setting("interval", interval, {.min = 5, .max = 600, .unit = "s", .label = "Measure every"});
    Nivalo.setting("gain", gain, {.min = 0, .max = 10, .label = "Gain"});
    Nivalo.setting("steps", steps, {.min = 1, .max = 5});
    Nivalo.setting("enabled", enabled, {.label = "Enabled"});
    Nivalo.setting("mode", mode, {.label = "Mode"});
    Nivalo.setting("brightness", brightness, {.min = 0, .max = 100, .unit = "%"});
    Nivalo.variable("light", light);
    Nivalo.function("setLight", setLight,
                    NivaloFunctionOptions("Light", NivaloDanger::Operational, "{\"on\":true}").reports("light"));
    Nivalo.onSettings([] { showSettings(); });
    Nivalo.begin();
}

void loop() { Nivalo.loop(); }

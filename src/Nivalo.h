#pragma once
#include <Arduino.h>

// The starter API (README, "Starter API"): one global Nivalo object for a standalone sketch.
//
//     #include <Nivalo.h>
//     void setup() { Nivalo.begin(); }
//     void loop() { Nivalo.loop(); }
//
// The build profile (platformio.ini, README "Build profile") supplies the environment, firmware
// identity and board. begin() starts one service task that claims the board, keeps it online and
// owns the serial port. The sketch's own task never waits for the network, USB or flash. Call
// every method from the sketch's task (setup() and loop()).

// Only the SDK can make one, so Nivalo is the only NivaloClass.
class NivaloFacadeKey;

class NivaloClass {
public:
    /// Start the service. True means started locally. Setup or connection may still be pending.
    bool begin();
    /// Service one ready sketch callback and bounded local work, then return.
    void loop();
    /// Last observed live, confirmed MQTT session with a valid clock.
    bool connected() const;

    // Use the global Nivalo.
    constexpr explicit NivaloClass(const NivaloFacadeKey &) {}
    NivaloClass(const NivaloClass &) = delete;
    NivaloClass &operator=(const NivaloClass &) = delete;
};

extern NivaloClass Nivalo;

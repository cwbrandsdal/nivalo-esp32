// A sketch written for the kits' board profiles, built for a chip target with a kit's preset (README,
// "Board presets"): it picks the kit's pins. CMakeLists.txt compiles this file once per preset, each
// on its kit's chip, and once without a preset, as a chip-target recipe's sketch file sees the build
// (the preset is the sketch's build_src_flags). A wrong pin fails the build.
#include "NivaloBoard.h"  // as Nivalo.h and NivaloDevice.h include it, before the sketch's code

// The pins of the lessons before nivalo-examples #37 (Button, Temperature and Safe relay at 4d184e7,
// the same in every revision since 2743b37), exactly as they pick them. Light and Timed blink use
// GPIO4 on every kit and pick nothing.
#if defined(NIVALO_BOARD_FEATHER_ESP32)
constexpr int buttonLessonPin = 27;
#else  // the ESP32-S3 and ESP32-C3 DevKits
constexpr int buttonLessonPin = 5;
#endif

#if defined(NIVALO_BOARD_FEATHER_ESP32)
constexpr int sensorPin = 34;  // A2
#elif defined(NIVALO_BOARD_S3_DEVKITC_1_N8)
constexpr int sensorPin = 1;
#else  // the ESP32-C3 DevKit
constexpr int sensorPin = 3;
#endif

#if defined(NIVALO_BOARD_FEATHER_ESP32)
constexpr int relayPin = 33;
constexpr int buttonPin = 27;
#else  // the ESP32-S3 and ESP32-C3 DevKits
constexpr int relayPin = 6;
constexpr int buttonPin = 5;
#endif

// Each kit's wiring as its preset gives it to the lessons from #37 on (nivalo-examples 7379ff7), which
// are the pins the kit's own build has always used.
#if defined(NIVALO_PRESET_FEATHERESP32)
constexpr int kitRelayPin = 33, kitButtonPin = 27, kitSensorPin = 34;
#elif defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1)
constexpr int kitRelayPin = 6, kitButtonPin = 5, kitSensorPin = 1;
#elif defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1)
constexpr int kitRelayPin = 6, kitButtonPin = 5, kitSensorPin = 3;
#endif

#if defined(NIVALO_PRESET_FEATHERESP32) || defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1) || defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1)
static_assert(relayPin == kitRelayPin, "Safe relay's relay pin is its kit's");
static_assert(buttonPin == kitButtonPin, "Safe relay's button pin is its kit's");
static_assert(buttonLessonPin == kitButtonPin, "Button's pin is its kit's");
static_assert(sensorPin == kitSensorPin, "Temperature's sensor pin is its kit's");
// The alias is the sketch's alone: the build stays the chip target's.
static_assert(NIVALO_BOARD_PROFILE_SELECTED == 0, "a preset selects no board profile");
static_assert(NIVALO_BOARD_SETUP_BUTTON_PIN == -1, "a preset brings no setup button");
#else
// No preset, or the C6 kit's, which has no profile: no profile flag. Such a sketch takes its #else pins here,
// the C3 kit's.
#if defined(NIVALO_BOARD_FEATHER_ESP32) || defined(NIVALO_BOARD_S3_DEVKITC_1_N8) || defined(NIVALO_BOARD_C3_DEVKITM_1)
#error "a chip-target build without a kit's profile defines a board profile flag"
#endif
static_assert(NIVALO_BOARD_PROFILE_SELECTED == 0 && NIVALO_BOARD_SETUP_BUTTON_PIN == -1, "no kit, no profile");
#endif

int main()
{
    return relayPin >= 0 && buttonPin >= 0 && buttonLessonPin >= 0 && sensorPin >= 0 ? 0 : 1;
}

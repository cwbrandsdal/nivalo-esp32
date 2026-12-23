#ifndef NIVALO_BOARD_H
#define NIVALO_BOARD_H

// The chip target and the board profiles (templates/platformio/platformio.ini, README "Build
// profile"). The starter template's chip targets (NIVALO_CHIP_TARGET below) need no flag: the image
// is for its chip (ESP-IDF's CONFIG_IDF_TARGET), whatever board carries it, and its hardware name is
// that chip target. The SDK then uses no pin of its own.
//
// The three board profiles are the older path, kept for the projects that use them: one
// project-wide build flag selects a reviewed reference kit, and the profile names the hardware and
// the pins the SDK itself may use.
//
//   Flag                             PlatformIO board     Hardware name        Setup button
//   (none)                           any board of a chip target  the chip target  none
//   NIVALO_BOARD_FEATHER_ESP32=1     featheresp32         featheresp32         none
//   NIVALO_BOARD_S3_DEVKITC_1_N8=1   esp32-s3-devkitc-1   esp32-s3-devkitc-1   BOOT, GPIO0, active low
//   NIVALO_BOARD_C3_DEVKITM_1=1      esp32-c3-devkitm-1   esp32-c3-devkitm-1   BOOT, GPIO9, active low
//
// The setup button is read only after startup (hold it 3 s to open setup), so the BOOT pin's
// reset-time strapping is left alone. No profile turns on the SDK's status pixel: the Feather has
// none, the S3 kit's RGB LED moved between board revisions (GPIO48, GPIO38) and the C3 kit's
// (GPIO8) is the application's. NivaloStatusPixel.h keeps it off under a profile.
//
// Arduino-free: the host tests compile it.

#if defined(ESP_PLATFORM)
#include <sdkconfig.h>
#endif

// The profile's values are the SDK's: select a profile, never set its values.
#if defined(NIVALO_BOARD_PROFILE_SELECTED) || defined(NIVALO_BOARD_NAME) || defined(NIVALO_BOARD_SETUP_BUTTON_PIN) || \
    defined(NIVALO_BOARD_SETUP_BUTTON_ACTIVE_LOW) || defined(NIVALO_CHIP_TARGET)
#error "NIVALO_BOARD_PROFILE_SELECTED, NIVALO_BOARD_NAME, NIVALO_BOARD_SETUP_BUTTON_* and NIVALO_CHIP_TARGET come from the board profile and the chip: remove them from the project and its build flags"
#endif

// The chip target, as ESP-IDF names it: what the image runs on, checked against the chip at boot
// and reported in every birth (firmware.chipTarget). The SDK builds for these five; a host build
// has none.
#if defined(CONFIG_IDF_TARGET_ESP32)
#define NIVALO_CHIP_TARGET "esp32"
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
#define NIVALO_CHIP_TARGET "esp32s2"
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
#define NIVALO_CHIP_TARGET "esp32s3"
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
#define NIVALO_CHIP_TARGET "esp32c3"
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
#define NIVALO_CHIP_TARGET "esp32c6"
#elif defined(CONFIG_IDF_TARGET)
#error "Nivalo runs on the ESP32, ESP32-S2, ESP32-S3, ESP32-C3 and ESP32-C6; this build is for another chip (CONFIG_IDF_TARGET)"
#endif

// NIVALO_PORTABLE_TARGET=1 marks a build of one of the starter template's reviewed chip-target recipes
// (templates/platformio, one environment per chip target above), whose images a chip pack installs on
// any board of the chip (docs/board-packs.md, "Chip packs"). Only those environments set it; it has no
// board profile.
#if defined(NIVALO_PORTABLE_TARGET) && NIVALO_PORTABLE_TARGET != 1
#error "NIVALO_PORTABLE_TARGET marks a chip-target recipe of the starter template: set it to 1 or remove it"
#endif
#if defined(NIVALO_PORTABLE_TARGET) && (defined(NIVALO_BOARD_FEATHER_ESP32) || defined(NIVALO_BOARD_S3_DEVKITC_1_N8) || defined(NIVALO_BOARD_C3_DEVKITM_1))
#error "NIVALO_PORTABLE_TARGET is a chip-target recipe, which has no board profile: remove one of them"
#endif

#if defined(NIVALO_BOARD_FEATHER_ESP32) && NIVALO_BOARD_FEATHER_ESP32 != 1
#error "NIVALO_BOARD_FEATHER_ESP32 selects the Feather ESP32 board profile: set it to 1 or remove it"
#endif
#if defined(NIVALO_BOARD_S3_DEVKITC_1_N8) && NIVALO_BOARD_S3_DEVKITC_1_N8 != 1
#error "NIVALO_BOARD_S3_DEVKITC_1_N8 selects the ESP32-S3-DevKitC-1 board profile: set it to 1 or remove it"
#endif
#if defined(NIVALO_BOARD_C3_DEVKITM_1) && NIVALO_BOARD_C3_DEVKITM_1 != 1
#error "NIVALO_BOARD_C3_DEVKITM_1 selects the ESP32-C3-DevKitM-1 board profile: set it to 1 or remove it"
#endif
#if defined(NIVALO_BOARD_FEATHER_ESP32) + defined(NIVALO_BOARD_S3_DEVKITC_1_N8) + defined(NIVALO_BOARD_C3_DEVKITM_1) > 1
#error "Select one board profile: NIVALO_BOARD_FEATHER_ESP32, NIVALO_BOARD_S3_DEVKITC_1_N8 or NIVALO_BOARD_C3_DEVKITM_1"
#endif

// A profile's pins are only right on its own chip (sdkconfig.h names the build's chip).
#if defined(CONFIG_IDF_TARGET)
#if defined(NIVALO_BOARD_FEATHER_ESP32) && !defined(CONFIG_IDF_TARGET_ESP32)
#error "NIVALO_BOARD_FEATHER_ESP32 is for the original ESP32 Feather (board = featheresp32), but this build is for another chip"
#endif
#if defined(NIVALO_BOARD_S3_DEVKITC_1_N8) && !defined(CONFIG_IDF_TARGET_ESP32S3)
#error "NIVALO_BOARD_S3_DEVKITC_1_N8 is for the ESP32-S3-DevKitC-1 (board = esp32-s3-devkitc-1), but this build is for another chip"
#endif
#if defined(NIVALO_BOARD_C3_DEVKITM_1) && !defined(CONFIG_IDF_TARGET_ESP32C3)
#error "NIVALO_BOARD_C3_DEVKITM_1 is for the ESP32-C3-DevKitM-1 (board = esp32-c3-devkitm-1), but this build is for another chip"
#endif
// ...and only on its own board: the board's ARDUINO_<board> macro, which PlatformIO's board
// manifest (extra_flags) and the Arduino IDE's boards.txt (build.board) both define, must be set.
// A profile flag left in a project for another board of the same chip (a NodeMCU-32S has the
// Feather's chip) fails here, so the image never records the wrong board profile.
#if defined(NIVALO_BOARD_FEATHER_ESP32) && !defined(ARDUINO_FEATHER_ESP32)
#error "NIVALO_BOARD_FEATHER_ESP32 is for the Adafruit ESP32 Feather (board = featheresp32, ARDUINO_FEATHER_ESP32), but this build is for another board"
#endif
#if defined(NIVALO_BOARD_S3_DEVKITC_1_N8) && !defined(ARDUINO_ESP32S3_DEV)
#error "NIVALO_BOARD_S3_DEVKITC_1_N8 is for the ESP32-S3-DevKitC-1 (board = esp32-s3-devkitc-1, ARDUINO_ESP32S3_DEV), but this build is for another board"
#endif
#if defined(NIVALO_BOARD_C3_DEVKITM_1) && !defined(ARDUINO_ESP32C3_DEV)
#error "NIVALO_BOARD_C3_DEVKITM_1 is for the ESP32-C3-DevKitM-1 (board = esp32-c3-devkitm-1, ARDUINO_ESP32C3_DEV), but this build is for another board"
#endif
#endif

#if defined(NIVALO_BOARD_FEATHER_ESP32)
#define NIVALO_BOARD_PROFILE_SELECTED 1
#define NIVALO_BOARD_NAME "featheresp32"
#define NIVALO_BOARD_SETUP_BUTTON_PIN (-1)
#elif defined(NIVALO_BOARD_S3_DEVKITC_1_N8)
#define NIVALO_BOARD_PROFILE_SELECTED 1
#define NIVALO_BOARD_NAME "esp32-s3-devkitc-1"
#define NIVALO_BOARD_SETUP_BUTTON_PIN 0
#elif defined(NIVALO_BOARD_C3_DEVKITM_1)
#define NIVALO_BOARD_PROFILE_SELECTED 1
#define NIVALO_BOARD_NAME "esp32-c3-devkitm-1"
#define NIVALO_BOARD_SETUP_BUTTON_PIN 9
#else
#define NIVALO_BOARD_PROFILE_SELECTED 0
// Without a profile the hardware is named for its chip. Images from SDKs before chip targets said
// "esp32" on every chip, so that name alone proves no silicon.
#if defined(NIVALO_CHIP_TARGET)
#define NIVALO_BOARD_NAME NIVALO_CHIP_TARGET
#else
#define NIVALO_BOARD_NAME "esp32"
#endif
#define NIVALO_BOARD_SETUP_BUTTON_PIN (-1)
#endif
// The BOOT buttons pull their pin to ground.
#define NIVALO_BOARD_SETUP_BUTTON_ACTIVE_LOW 1

// The board presets (README, "Board presets"): a reference kit's wiring for the sketch's own pins. A
// chip-target build with a preset gives the sketch's files -DNIVALO_PRESET_<ID>=1 (build_src_flags in
// Nivalo Build and in the product page's PlatformIO export), so the SDK's own files compile without it.
// A sketch written for the kits' board profiles picks its pins with the kit's NIVALO_BOARD_* flag
// instead (every lesson before nivalo-examples #37), and would take its #else pins without one: Safe
// relay's is GPIO6, the original ESP32's flash clock. So, in a build without a board profile, a kit's
// preset defines that kit's flag here as an alias for the sketch's pin choices only. It comes after the
// profile above is resolved and checked, and nothing reads the profile flags after that, so the profile
// stays unselected: the hardware name, the image descriptor's board profile, the setup button and the
// status pixel stay the chip target's, and the flash layout stays the recipe's (platformio.ini). A
// source file sees the alias only once it has included this header, which Nivalo.h and NivaloDevice.h
// do and some other SDK headers (NivaloClock.h, say) don't: a pin choice must come after one of them.
//
//   Preset                             Its kit's profile flag (the alias)   Chip
//   NIVALO_PRESET_FEATHERESP32         NIVALO_BOARD_FEATHER_ESP32           ESP32
//   NIVALO_PRESET_ESP32_S3_DEVKITC_1   NIVALO_BOARD_S3_DEVKITC_1_N8         ESP32-S3
//   NIVALO_PRESET_ESP32_C3_DEVKITM_1   NIVALO_BOARD_C3_DEVKITM_1            ESP32-C3
//   NIVALO_PRESET_ESP32_C6_DEVKITC_1   none: the kit has no profile         ESP32-C6
//
// The C6 kit has no profile, so no sketch picks its pins with a profile flag: a lesson written for the
// profiles takes its #else pins there, the C3 kit's, which the C6 kit has too.
//
// A preset is the kit's wiring, which is only right on the kit's chip; a build names one kit at most.
#if defined(NIVALO_PRESET_FEATHERESP32) + defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1) + defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1) + \
        defined(NIVALO_PRESET_ESP32_C6_DEVKITC_1) > 1
#error "Select one board preset: NIVALO_PRESET_FEATHERESP32, NIVALO_PRESET_ESP32_S3_DEVKITC_1, NIVALO_PRESET_ESP32_C3_DEVKITM_1 or NIVALO_PRESET_ESP32_C6_DEVKITC_1"
#endif
#if defined(CONFIG_IDF_TARGET)
#if defined(NIVALO_PRESET_FEATHERESP32) && !defined(CONFIG_IDF_TARGET_ESP32)
#error "NIVALO_PRESET_FEATHERESP32 is the Feather ESP32's wiring, but this build is for another chip: build it for the ESP32"
#endif
#if defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1) && !defined(CONFIG_IDF_TARGET_ESP32S3)
#error "NIVALO_PRESET_ESP32_S3_DEVKITC_1 is the ESP32-S3-DevKitC-1's wiring, but this build is for another chip: build it for the ESP32-S3"
#endif
#if defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1) && !defined(CONFIG_IDF_TARGET_ESP32C3)
#error "NIVALO_PRESET_ESP32_C3_DEVKITM_1 is the ESP32-C3-DevKitM-1's wiring, but this build is for another chip: build it for the ESP32-C3"
#endif
#if defined(NIVALO_PRESET_ESP32_C6_DEVKITC_1) && !defined(CONFIG_IDF_TARGET_ESP32C6)
#error "NIVALO_PRESET_ESP32_C6_DEVKITC_1 is the ESP32-C6-DevKitC-1's wiring, but this build is for another chip: build it for the ESP32-C6"
#endif
#endif
#if NIVALO_BOARD_PROFILE_SELECTED
// A kit's own build already defines its flag; a preset there can only be the same kit's.
#if (defined(NIVALO_PRESET_FEATHERESP32) && !defined(NIVALO_BOARD_FEATHER_ESP32)) || \
    (defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1) && !defined(NIVALO_BOARD_S3_DEVKITC_1_N8)) || \
    (defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1) && !defined(NIVALO_BOARD_C3_DEVKITM_1)) || defined(NIVALO_PRESET_ESP32_C6_DEVKITC_1)
#error "The board preset is another kit's than this build's board profile: remove the preset or the profile flag"
#endif
#elif defined(NIVALO_PRESET_FEATHERESP32)
#define NIVALO_BOARD_FEATHER_ESP32 1
#elif defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1)
#define NIVALO_BOARD_S3_DEVKITC_1_N8 1
#elif defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1)
#define NIVALO_BOARD_C3_DEVKITM_1 1
#endif

#endif

// The Temperature lesson of nivalo-examples as it is, for its checks (checks_temperature.txt), with two ways to build
// it wrong on purpose, as a check must notice: LESSON_BROKEN=1 reports only a change of 5 degrees (the threshold),
// LESSON_BROKEN=3 never reads the sensor. -D LESSON_SENSOR_PIN=4, the lesson's own flag, reads the wrong pin.
//
// Temperature: a TMP36 sensor, read every five minutes and reported only when it has changed by at
// least half a degree. Wiring: the TMP36's output to sensorPin, its supply pins to 3V3 and GND
// (README, "Temperature").
#include <Nivalo.h>

#if !defined(LESSON_BROKEN)
#define LESSON_BROKEN 0
#endif

// The board preset a build is for: the define Nivalo Build passes (NIVALO_PRESET_*), or else an older kit
// environment's board profile (NIVALO_BOARD_*), which stands for the same preset.
#if defined(NIVALO_PRESET_FEATHERESP32) + defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1) + defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1) > 1
#error "Select one board preset"
#elif !defined(NIVALO_PRESET_FEATHERESP32) && !defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1) && !defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1)
#if defined(NIVALO_BOARD_FEATHER_ESP32)
#define NIVALO_PRESET_FEATHERESP32 1
#elif defined(NIVALO_BOARD_S3_DEVKITC_1_N8)
#define NIVALO_PRESET_ESP32_S3_DEVKITC_1 1
#elif defined(NIVALO_BOARD_C3_DEVKITM_1)
#define NIVALO_PRESET_ESP32_C3_DEVKITM_1 1
#endif
#endif
// A preset's pins are right only on its own chip, so a build for another chip stops here (README, "Boards").
#if defined(NIVALO_PRESET_FEATHERESP32) && !defined(CONFIG_IDF_TARGET_ESP32)
#error "NIVALO_PRESET_FEATHERESP32 is the Feather ESP32's wiring, but this build is for another chip: build it for the ESP32"
#elif defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1) && !defined(CONFIG_IDF_TARGET_ESP32S3)
#error "NIVALO_PRESET_ESP32_S3_DEVKITC_1 is the ESP32-S3-DevKitC-1's wiring, but this build is for another chip: build it for the ESP32-S3"
#elif defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1) && !defined(CONFIG_IDF_TARGET_ESP32C3)
#error "NIVALO_PRESET_ESP32_C3_DEVKITM_1 is the ESP32-C3-DevKitM-1's wiring, but this build is for another chip: build it for the ESP32-C3"
#endif

// The sensor's pin on the board: the preset's (README, "Wiring"), or on another board yours, written here in
// place of -1. The build flag -D LESSON_SENSOR_PIN=<GPIO> takes the place of either (README, "Pins on another
// board").
#if defined(NIVALO_PRESET_FEATHERESP32)
constexpr int boardSensorPin = 34;  // A2
#elif defined(NIVALO_PRESET_ESP32_S3_DEVKITC_1)
constexpr int boardSensorPin = 1;
#elif defined(NIVALO_PRESET_ESP32_C3_DEVKITM_1)
constexpr int boardSensorPin = 3;
#else
constexpr int boardSensorPin = -1;  // no preset: your board's ADC1 pin here
#endif
#if defined(LESSON_SENSOR_PIN)
constexpr int sensorPin = LESSON_SENSOR_PIN;
#else
constexpr int sensorPin = boardSensorPin;
#endif
static_assert(sensorPin != -1, "No board preset: build with -D LESSON_SENSOR_PIN=<ADC1 GPIO>, or write the pin in place of -1 (README, Pins on another board)");

// The build checks the pin against the chip (README, "Pins on another board"): an ADC1 pin, since ADC2 isn't
// reliable while Wi-Fi runs (a pin without ADC reads 0 mV, which would report -50 °C), and not a strapping
// pin.
#if defined(CONFIG_IDF_TARGET_ESP32)
static_assert(sensorPin >= 32 && sensorPin <= 39, "sensorPin must be an ADC1 pin: GPIO32-39 on the ESP32");
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
static_assert(sensorPin >= 1 && sensorPin <= 10, "sensorPin must be an ADC1 pin: GPIO1-10 on the ESP32-S2");
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
static_assert(sensorPin >= 1 && sensorPin <= 10 && sensorPin != 3,
              "sensorPin must be an ADC1 pin other than the strapping pin: GPIO1, 2 or 4-10 on the ESP32-S3");
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
static_assert(sensorPin >= 0 && sensorPin <= 4 && sensorPin != 2,
              "sensorPin must be an ADC1 pin other than the strapping pin: GPIO0, 1, 3 or 4 on the ESP32-C3");
#endif

// The setup button: the board's BOOT button (README, "Boards"). The Feather has none: its GPIO0 is the USB
// bridge's auto-reset line, which a serial terminal can hold low.
#if defined(NIVALO_PRESET_FEATHERESP32)
constexpr int setupButtonPin = -1;
#else
constexpr int setupButtonPin = NIVALO_BOOT_BUTTON;
#endif

constexpr uint32_t sampleEveryMs = 5UL * 60UL * 1000UL;
constexpr float minChangeC = LESSON_BROKEN == 1 ? 5.0f : 0.5f;

bool sampled = false;      // a reading has been taken
uint32_t sampledAtMs = 0;  // when the last one was taken, sent or not
bool reported = false;     // a reading has been sent
float reportedC = 0.0f;    // the last one sent

// The TMP36 gives 500 mV at 0 °C and 10 mV more per degree. Eight readings smooth out ADC noise.
float readCelsius() {
    uint32_t millivolts = 0;
    for (int i = 0; i < 8; i++) millivolts += analogReadMilliVolts(sensorPin);
    return (millivolts / 8.0f - 500.0f) / 10.0f;
}

void setup() {
    Nivalo.setupButton(setupButtonPin);  // hold BOOT for 3 s to open setup (README, "Boards")
    Nivalo.begin();
}

void loop() {
    Nivalo.loop();

    // The first reading once the board is online, then one every five minutes, whether or not the
    // last one could be sent.
    if (sampled ? millis() - sampledAtMs < sampleEveryMs : !Nivalo.connected()) return;
    if (LESSON_BROKEN == 3) return;
    sampled = true;
    sampledAtMs = millis();

    const float celsius = readCelsius();
    if (reported && fabsf(celsius - reportedC) < minChangeC) return;  // no meaningful change
    if (Nivalo.telemetry("temperature", celsius, "C")) {
        reported = true;
        reportedC = celsius;
    }
}

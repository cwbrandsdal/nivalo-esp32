// The virtual board's sdkconfig (README, "Virtual board"): the chip target a virtual program stands in for,
// chosen by NIVALO_VIRTUAL_CHIP_<chip> (virtual/NivaloVirtual.cmake), and the few ESP-IDF settings the SDK
// and sketches test. Values are those of Arduino-ESP32 4.0.0's prebuilt ESP-IDF 6.1.1 configuration.
#ifndef NIVALO_VIRTUAL_SDKCONFIG_H
#define NIVALO_VIRTUAL_SDKCONFIG_H

#if !defined(NIVALO_VIRTUAL_BOARD)
#error "This is the virtual board's sdkconfig.h: build with NIVALO_VIRTUAL_BOARD=1 (virtual/NivaloVirtual.cmake)"
#endif

#if defined(NIVALO_VIRTUAL_CHIP_ESP32) + defined(NIVALO_VIRTUAL_CHIP_ESP32S2) + defined(NIVALO_VIRTUAL_CHIP_ESP32S3) + \
        defined(NIVALO_VIRTUAL_CHIP_ESP32C3) + defined(NIVALO_VIRTUAL_CHIP_ESP32C6) != 1
#error "Select one chip target: NIVALO_VIRTUAL_CHIP_ESP32, _ESP32S2, _ESP32S3, _ESP32C3 or _ESP32C6"
#endif

#if defined(NIVALO_VIRTUAL_CHIP_ESP32)
#define CONFIG_IDF_TARGET_ESP32 1
#define CONFIG_IDF_TARGET "esp32"
#define CONFIG_IDF_FIRMWARE_CHIP_ID 0x0000
#elif defined(NIVALO_VIRTUAL_CHIP_ESP32S2)
#define CONFIG_IDF_TARGET_ESP32S2 1
#define CONFIG_IDF_TARGET "esp32s2"
#define CONFIG_IDF_FIRMWARE_CHIP_ID 0x0002
#define CONFIG_FREERTOS_UNICORE 1
#elif defined(NIVALO_VIRTUAL_CHIP_ESP32S3)
#define CONFIG_IDF_TARGET_ESP32S3 1
#define CONFIG_IDF_TARGET "esp32s3"
#define CONFIG_IDF_FIRMWARE_CHIP_ID 0x0009
#elif defined(NIVALO_VIRTUAL_CHIP_ESP32C3)
#define CONFIG_IDF_TARGET_ESP32C3 1
#define CONFIG_IDF_TARGET "esp32c3"
#define CONFIG_IDF_FIRMWARE_CHIP_ID 0x0005
#define CONFIG_FREERTOS_UNICORE 1
#elif defined(NIVALO_VIRTUAL_CHIP_ESP32C6)
#define CONFIG_IDF_TARGET_ESP32C6 1
#define CONFIG_IDF_TARGET "esp32c6"
#define CONFIG_IDF_FIRMWARE_CHIP_ID 0x000D
#define CONFIG_FREERTOS_UNICORE 1
#endif

#define CONFIG_FREERTOS_HZ 1000
#if defined(CONFIG_FREERTOS_UNICORE)
#define CONFIG_ARDUINO_RUNNING_CORE 0
#else
#define CONFIG_ARDUINO_RUNNING_CORE 1
#endif
#define CONFIG_ARDUINO_LOOP_STACK_SIZE 8192
#define CONFIG_ESP_TASK_WDT_INIT 1
#define CONFIG_ESP_TASK_WDT_TIMEOUT_S 5
#define CONFIG_LWIP_MAX_SOCKETS 16

#endif

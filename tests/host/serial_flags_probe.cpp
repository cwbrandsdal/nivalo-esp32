// A build's USB flags as NivaloSerialFlags.h checks them. compile_must_fail.cmake compiles this file
// with one NIVALO_PROBE_REJECT_* defined, which must fail with its message; CMakeLists.txt builds and
// runs it with NIVALO_PROBE_ACCEPT_SDK_USB, the esp32s2 chip target's flags.

// Every probe but OTHER_CHIP is an ESP32-S2 asking the SDK to start its USB, as the recipe does.
#if defined(NIVALO_PROBE_REJECT_OTHER_CHIP)
#define CONFIG_IDF_TARGET_ESP32S3 1
#else
#define CONFIG_IDF_TARGET_ESP32S2 1
#endif
#define NIVALO_SDK_USB_CDC 1
#define ARDUINO_USB_MODE 0
#define ARDUINO_USB_CDC_ON_BOOT 0
#define ARDUINO_USB_MSC_ON_BOOT 0
#define ARDUINO_USB_DFU_ON_BOOT 0

#if defined(NIVALO_PROBE_REJECT_CDC_ON_BOOT)
#undef ARDUINO_USB_CDC_ON_BOOT
#define ARDUINO_USB_CDC_ON_BOOT 1
#elif defined(NIVALO_PROBE_REJECT_MSC_ON_BOOT)
#undef ARDUINO_USB_MSC_ON_BOOT
#define ARDUINO_USB_MSC_ON_BOOT 1
#elif defined(NIVALO_PROBE_REJECT_DFU_ON_BOOT)
#undef ARDUINO_USB_DFU_ON_BOOT
#define ARDUINO_USB_DFU_ON_BOOT 1
#elif defined(NIVALO_PROBE_REJECT_HARDWARE_USB_MODE)
#undef ARDUINO_USB_MODE
#define ARDUINO_USB_MODE 1
#endif

#include "NivaloSerialFlags.h"

#if !NIVALO_SERIAL_SDK_USB || !NIVALO_SERIAL_TINYUSB || !NIVALO_SERIAL_TWO_PORTS || NIVALO_SERIAL_CORE_TINYUSB
#error "the esp32s2 chip target's flags don't select the SDK's own USB beside UART0"
#endif

int main() { return 0; }

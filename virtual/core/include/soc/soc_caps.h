// The SoC capabilities sketches test at compile time, per chip target. The names and numbers are ESP-IDF 6.1.1's
// (components/soc/<chip>/include/soc/soc_caps.h, Apache License 2.0, Copyright Espressif Systems), as
// Arduino-ESP32 4.0.0 ships them, so a sketch's pin checks give the same verdict as in the board build.
#ifndef NIVALO_VIRTUAL_SOC_CAPS_H
#define NIVALO_VIRTUAL_SOC_CAPS_H

#include <sdkconfig.h>

#define NIVALO_VIRTUAL_BIT(n) (1ULL << (n))

#if defined(CONFIG_IDF_TARGET_ESP32)
#define SOC_CPU_CORES_NUM 2
#define SOC_I2C_NUM 2
#define SOC_GPIO_PIN_COUNT 40
#define SOC_GPIO_VALID_GPIO_MASK                                                                                       \
    (0xFFFFFFFFFFULL & ~(0ULL | NIVALO_VIRTUAL_BIT(24) | NIVALO_VIRTUAL_BIT(28) | NIVALO_VIRTUAL_BIT(29) |               \
                         NIVALO_VIRTUAL_BIT(30) | NIVALO_VIRTUAL_BIT(31)))
#define SOC_GPIO_VALID_OUTPUT_GPIO_MASK                                                                                \
    (SOC_GPIO_VALID_GPIO_MASK & ~(0ULL | NIVALO_VIRTUAL_BIT(34) | NIVALO_VIRTUAL_BIT(35) | NIVALO_VIRTUAL_BIT(36) |      \
                                  NIVALO_VIRTUAL_BIT(37) | NIVALO_VIRTUAL_BIT(38) | NIVALO_VIRTUAL_BIT(39)))
#define SOC_ADC_RTC_MAX_BITWIDTH 12
// The GPIOs with an ADC channel, a name of the virtual board's own (ESP-IDF 6.1.1's soc/<chip>/include/soc/adc_channel.h):
// ADC1 channels 0 to 7 (GPIO36 to 39, 32 to 35) and ADC2 channels 0 to 9 (GPIO4, 0, 2, 15, 13, 12, 14, 27, 25, 26).
#define NIVALO_VIRTUAL_ADC_GPIO_MASK                                                                                   \
    (NIVALO_VIRTUAL_BIT(36) | NIVALO_VIRTUAL_BIT(37) | NIVALO_VIRTUAL_BIT(38) | NIVALO_VIRTUAL_BIT(39) |                 \
     NIVALO_VIRTUAL_BIT(32) | NIVALO_VIRTUAL_BIT(33) | NIVALO_VIRTUAL_BIT(34) | NIVALO_VIRTUAL_BIT(35) |                 \
     NIVALO_VIRTUAL_BIT(4) | NIVALO_VIRTUAL_BIT(0) | NIVALO_VIRTUAL_BIT(2) | NIVALO_VIRTUAL_BIT(15) |                    \
     NIVALO_VIRTUAL_BIT(13) | NIVALO_VIRTUAL_BIT(12) | NIVALO_VIRTUAL_BIT(14) | NIVALO_VIRTUAL_BIT(27) |                 \
     NIVALO_VIRTUAL_BIT(25) | NIVALO_VIRTUAL_BIT(26))
#define SOC_LEDC_SUPPORT_HS_MODE (1)
#define SOC_LEDC_CHANNEL_NUM (8)
#define SOC_LEDC_TIMER_BIT_WIDTH (20)
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
#define SOC_CPU_CORES_NUM 1
#define SOC_I2C_NUM 2
#define SOC_GPIO_PIN_COUNT (47)
#define SOC_GPIO_VALID_GPIO_MASK                                                                                       \
    (0x7FFFFFFFFFFFULL & ~(0ULL | NIVALO_VIRTUAL_BIT(22) | NIVALO_VIRTUAL_BIT(23) | NIVALO_VIRTUAL_BIT(24) |             \
                           NIVALO_VIRTUAL_BIT(25)))
#define SOC_GPIO_VALID_OUTPUT_GPIO_MASK (SOC_GPIO_VALID_GPIO_MASK & ~(0ULL | NIVALO_VIRTUAL_BIT(46)))
#define SOC_ADC_RTC_MAX_BITWIDTH (13)
// ADC1 channels 0 to 9 (GPIO1 to 10) and ADC2 channels 0 to 9 (GPIO11 to 20).
#define NIVALO_VIRTUAL_ADC_GPIO_MASK (0x1FFFFEULL)
#define SOC_LEDC_CHANNEL_NUM (8)
#define SOC_LEDC_TIMER_BIT_WIDTH (14)
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
#define SOC_CPU_CORES_NUM 2
#define SOC_I2C_NUM 2
#define SOC_GPIO_PIN_COUNT (49)
#define SOC_GPIO_VALID_GPIO_MASK                                                                                       \
    (0x1FFFFFFFFFFFFULL & ~(0ULL | NIVALO_VIRTUAL_BIT(22) | NIVALO_VIRTUAL_BIT(23) | NIVALO_VIRTUAL_BIT(24) |            \
                            NIVALO_VIRTUAL_BIT(25)))
#define SOC_GPIO_VALID_OUTPUT_GPIO_MASK (SOC_GPIO_VALID_GPIO_MASK)
#define SOC_ADC_RTC_MAX_BITWIDTH (12)
// ADC1 channels 0 to 9 (GPIO1 to 10) and ADC2 channels 0 to 9 (GPIO11 to 20).
#define NIVALO_VIRTUAL_ADC_GPIO_MASK (0x1FFFFEULL)
#define SOC_LEDC_CHANNEL_NUM (8)
#define SOC_LEDC_TIMER_BIT_WIDTH (14)
#elif defined(CONFIG_IDF_TARGET_ESP32C3)
#define SOC_CPU_CORES_NUM 1
#define SOC_I2C_NUM 1
#define SOC_GPIO_PIN_COUNT (22)
#define SOC_GPIO_VALID_GPIO_MASK ((1U << SOC_GPIO_PIN_COUNT) - 1)
#define SOC_GPIO_VALID_OUTPUT_GPIO_MASK SOC_GPIO_VALID_GPIO_MASK
#define SOC_ADC_RTC_MAX_BITWIDTH (12)
// ADC1 channels 0 to 4 (GPIO0 to 4) and ADC2 channel 0 (GPIO5).
#define NIVALO_VIRTUAL_ADC_GPIO_MASK (0x3FULL)
#define SOC_LEDC_CHANNEL_NUM (6)
#define SOC_LEDC_TIMER_BIT_WIDTH (14)
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
#define SOC_CPU_CORES_NUM 1
// Its HP and its LP I2C (Wire1, on GPIO6 and GPIO7).
#define SOC_I2C_NUM 2
#define SOC_GPIO_PIN_COUNT 31
#define SOC_GPIO_VALID_GPIO_MASK ((1U << SOC_GPIO_PIN_COUNT) - 1)
#define SOC_GPIO_VALID_OUTPUT_GPIO_MASK SOC_GPIO_VALID_GPIO_MASK
#define SOC_ADC_RTC_MAX_BITWIDTH (12)
// ADC1 channels 0 to 6 (GPIO0 to 6); the C6 has no ADC2.
#define NIVALO_VIRTUAL_ADC_GPIO_MASK (0x7FULL)
#define SOC_LEDC_CHANNEL_NUM (6)
#define SOC_LEDC_TIMER_BIT_WIDTH (20)
#endif
#define SOC_LEDC_TIMER_NUM (4)

#endif

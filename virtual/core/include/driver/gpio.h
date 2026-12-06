// The GPIO numbers and checks of ESP-IDF's driver/gpio.h that the SDK and sketches use. Pins are the
// virtual board's pin table (NivaloVirtualBoard.h); the register-level driver isn't available.
#ifndef NIVALO_VIRTUAL_DRIVER_GPIO_H
#define NIVALO_VIRTUAL_DRIVER_GPIO_H

#include <esp_err.h>
#include <soc/soc_caps.h>
#include <stdint.h>

typedef int gpio_num_t;
#define GPIO_NUM_NC (-1)
#define GPIO_NUM_MAX SOC_GPIO_PIN_COUNT

// ESP-IDF's checks on the whole argument; any number outside 0 to 63 is invalid (never a shift past the mask).
#define GPIO_IS_VALID_GPIO(gpio_num)                                                                                   \
    ((gpio_num) >= 0 && (gpio_num) < 64 && (((1ULL << (gpio_num)) & SOC_GPIO_VALID_GPIO_MASK) != 0))
#define GPIO_IS_VALID_OUTPUT_GPIO(gpio_num)                                                                            \
    ((gpio_num) >= 0 && (gpio_num) < 64 && (((1ULL << (gpio_num)) & SOC_GPIO_VALID_OUTPUT_GPIO_MASK) != 0))

#define GPIO_MODE_DEF_DISABLE (0)
#define GPIO_MODE_DEF_INPUT (1 << 0)
#define GPIO_MODE_DEF_OUTPUT (1 << 1)
#define GPIO_MODE_DEF_OD (1 << 2)

typedef enum
{
    GPIO_MODE_DISABLE = GPIO_MODE_DEF_DISABLE,
    GPIO_MODE_INPUT = GPIO_MODE_DEF_INPUT,
    GPIO_MODE_OUTPUT = GPIO_MODE_DEF_OUTPUT,
    GPIO_MODE_OUTPUT_OD = GPIO_MODE_DEF_OUTPUT | GPIO_MODE_DEF_OD,
    GPIO_MODE_INPUT_OUTPUT_OD = GPIO_MODE_DEF_INPUT | GPIO_MODE_DEF_OUTPUT | GPIO_MODE_DEF_OD,
    GPIO_MODE_INPUT_OUTPUT = GPIO_MODE_DEF_INPUT | GPIO_MODE_DEF_OUTPUT
} gpio_mode_t;

#ifdef __cplusplus
extern "C" {
#endif
esp_err_t gpio_set_level(gpio_num_t gpio_num, uint32_t level);
int gpio_get_level(gpio_num_t gpio_num);
esp_err_t gpio_set_direction(gpio_num_t gpio_num, gpio_mode_t mode);
esp_err_t gpio_reset_pin(gpio_num_t gpio_num);
#ifdef __cplusplus
}
#endif

#endif

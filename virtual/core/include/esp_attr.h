// Memory placement attributes: meaningless on the virtual board.
#ifndef NIVALO_VIRTUAL_ESP_ATTR_H
#define NIVALO_VIRTUAL_ESP_ATTR_H

#define IRAM_ATTR
#define DRAM_ATTR
#define RTC_DATA_ATTR
#define RTC_NOINIT_ATTR
#define RTC_IRAM_ATTR
#define EXT_RAM_ATTR
#define WORD_ALIGNED_ATTR __attribute__((aligned(4)))
#define NOINLINE_ATTR __attribute__((noinline))
#define FORCE_INLINE_ATTR static inline __attribute__((always_inline))
#define ARDUINO_ISR_ATTR

#endif

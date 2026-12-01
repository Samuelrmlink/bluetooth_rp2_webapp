#ifndef BTGW_ESP_COMPAT_PICO_TIME_H
#define BTGW_ESP_COMPAT_PICO_TIME_H
/* The pico-sdk time calls src/pex/pex_scan_sched.c uses, on esp_timer. */
#include <stdint.h>
#include "esp_timer.h"
typedef uint64_t absolute_time_t;
static inline absolute_time_t get_absolute_time(void) { return (absolute_time_t)esp_timer_get_time(); }
static inline uint32_t to_ms_since_boot(absolute_time_t t) { return (uint32_t)(t / 1000u); }
#endif

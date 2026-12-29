#ifndef SERIAL_STUB_PICO_TIME_H
#define SERIAL_STUB_PICO_TIME_H
#include <stdbool.h>
#include <stdint.h>

typedef uint32_t absolute_time_t;
extern uint32_t g_ser_now_ms;

static inline absolute_time_t get_absolute_time(void) { return g_ser_now_ms; }
static inline uint32_t to_ms_since_boot(absolute_time_t t) { return t; }
static inline absolute_time_t make_timeout_time_ms(uint32_t ms) { return g_ser_now_ms + ms; }
static inline bool time_reached(absolute_time_t t) { return (int32_t)(g_ser_now_ms - t) >= 0; }
#endif

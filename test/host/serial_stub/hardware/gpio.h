#ifndef SERIAL_STUB_GPIO_H
#define SERIAL_STUB_GPIO_H
#include <stdint.h>
#define GPIO_FUNC_UART 2
static inline void gpio_set_function(uint32_t gpio, uint32_t fn) { (void)gpio; (void)fn; }
#endif

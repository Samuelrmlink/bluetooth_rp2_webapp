#ifndef SERIAL_STUB_IRQ_H
#define SERIAL_STUB_IRQ_H
#include <stdbool.h>
#include <stdint.h>
typedef void (*irq_handler_t)(void);
extern irq_handler_t g_uart_irq_fn;
static inline void irq_set_exclusive_handler(uint32_t num, irq_handler_t fn) { (void)num; g_uart_irq_fn = fn; }
static inline void irq_set_enabled(uint32_t num, bool en) { (void)num; (void)en; }
#endif

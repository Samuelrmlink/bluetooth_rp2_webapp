#ifndef SERIAL_STUB_UART_H
#define SERIAL_STUB_UART_H
#include <stdbool.h>
#include <stdint.h>

typedef int uart_inst_t;
extern uart_inst_t *uart0;
extern uart_inst_t *uart1;
#define UART0_IRQ 20
#define UART1_IRQ 21

uint32_t uart_init(uart_inst_t *u, uint32_t baud);
void     uart_set_fifo_enabled(uart_inst_t *u, bool en);
void     uart_set_irq_enables(uart_inst_t *u, bool rx, bool tx);
bool     uart_is_readable(uart_inst_t *u);
char     uart_getc(uart_inst_t *u);
bool     uart_is_writable(uart_inst_t *u);
void     uart_putc_raw(uart_inst_t *u, char c);
#endif

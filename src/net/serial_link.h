#ifndef BTGW_SERIAL_LINK_H
#define BTGW_SERIAL_LINK_H

#include <stdbool.h>
#include <stdint.h>
#include "autoconf.h"

#if CONFIG_SERIAL_USB_CDC || CONFIG_SERIAL_UART

void serial_link_init(void);
void serial_link_poll(void);
void serial_ws_emit(const char *line);
void serial_ws_emit_masked(uint16_t topic_bit, const char *line);
uint16_t serial_ws_any_sub_mask(void);
bool serial_ws_get_sub_mask(void *ctx, uint16_t *out);
bool serial_ws_set_sub_mask(void *ctx, uint16_t mask);

#else

static inline void serial_link_init(void) {}
static inline void serial_link_poll(void) {}

#endif

#endif

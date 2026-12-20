#ifndef BTGW_SERIAL_LINK_H
#define BTGW_SERIAL_LINK_H

#include "autoconf.h"

#if CONFIG_SERIAL_USB_CDC || CONFIG_SERIAL_UART

void serial_link_init(void);
void serial_link_poll(void);
void serial_ws_emit(const char *line);

#else

static inline void serial_link_init(void) {}
static inline void serial_link_poll(void) {}

#endif

#endif

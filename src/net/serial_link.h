#ifndef BTGW_SERIAL_LINK_H
#define BTGW_SERIAL_LINK_H

#include <stdbool.h>
#include <stdint.h>
#include "autoconf.h"
#include "api/pipe_sub.h"

#if CONFIG_SERIAL_USB_CDC || CONFIG_SERIAL_UART

void serial_link_init(void);
void serial_link_poll(void);
void serial_ws_emit_masked(uint16_t topic_bit, const char *line);
void serial_ws_emit_core(uint16_t core_bit, pipe_rate_t rate, const char *line);
void serial_ws_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate, const char *line);
uint16_t serial_ws_any_sub_mask(void);
bool serial_ws_any_wants_pex(int mod_slot, int ev_id);
void serial_ws_rebind_all_subs(void);
bool serial_ws_get_sub_mask(void *ctx, uint16_t *out);
bool serial_ws_set_sub_mask(void *ctx, uint16_t mask);
pipe_sub_t *serial_ws_pipe_sub(void *ctx);
pipe_ref_t serial_ws_pipe_ref(void *ctx);
bool serial_ws_send_to_pipe(pipe_ref_t ref, const char *line);

#else

static inline void serial_link_init(void) {}
static inline void serial_link_poll(void) {}

#endif

#endif

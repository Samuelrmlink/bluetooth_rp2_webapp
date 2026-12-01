#ifndef BTGW_PEX_ESP_GROUPS_H
#define BTGW_PEX_ESP_GROUPS_H
/* The sys, bus and codec PEX groups on the ESP-IDF image (C5 and C6). */
#include <stddef.h>

#include "pex_rt.h"

/* pex_bus_dispatch: no module registered this op. */
#define PEX_BUS_NO_OP (-2)

/* After pex_init: register sys, bus and codec. */
void pex_esp_groups_register(void);
/* pex_config_t.on_unload: the bt group's cleanup, then the module's bus ops. */
void pex_esp_unload(pex_mod_t *m);

/* A websocket op a module registered. `frame` is the whole request. Writes
 * the module's JSON into dst. 0, PEX_BUS_NO_OP, or -1 with *err set. */
int pex_bus_dispatch(const char *op, const char *frame, char *dst, size_t cap, const char **err);
/* [{"op","module"},...] */
size_t pex_bus_ops_json(char *dst, size_t cap);

#endif

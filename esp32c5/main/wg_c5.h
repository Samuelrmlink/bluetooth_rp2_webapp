#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "sdkconfig.h"

#if CONFIG_BTGW_WIREGUARD

bool   wg_c5_init(void);
void   wg_c5_tick(void);
bool   wg_c5_up(void);
void   wg_c5_down(void);
bool   wg_c5_is_configured(void);
bool   wg_c5_is_connected(void);
bool   wg_c5_is_confirmed(void);
size_t wg_c5_status_json(char *dst, size_t cap);

#else

static inline bool   wg_c5_init(void) { return false; }
static inline void   wg_c5_tick(void) {}
static inline bool   wg_c5_up(void) { return false; }
static inline void   wg_c5_down(void) {}
static inline bool   wg_c5_is_configured(void) { return false; }
static inline bool   wg_c5_is_connected(void) { return false; }
static inline bool   wg_c5_is_confirmed(void) { return false; }
static inline size_t wg_c5_status_json(char *dst, size_t cap) {
    (void)dst; (void)cap;
    return 0;
}

#endif

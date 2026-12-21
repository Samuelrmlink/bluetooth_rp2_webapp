#ifndef BTGW_WG_PORT_H
#define BTGW_WG_PORT_H

/*
 * Platform bridge for the unified WireGuard engine (src/net/wg.c).
 * Implemented by src/net/wg_port_pico.c (RP2350) and
 * esp32c5/main/wg_port_esp.c (ESP32-C5 / ESP32-C6).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct netif;

void     wg_port_lock(void);
void     wg_port_unlock(void);
uint64_t wg_port_uptime_us(void);
void     wg_port_random(void *buf, size_t len);

/* LittleFS helpers (always called outside wg_port_lock()). */
bool     wg_port_fs_exists(const char *path);
int      wg_port_fs_read(const char *path, void *buf, size_t cap);
bool     wg_port_fs_write(const char *path, const void *buf, size_t len);

/* Non-BSS key-scrubbed config buffer allocation. */
char    *wg_port_cfg_buf_alloc(size_t cap);
void     wg_port_cfg_buf_free(char *buf, size_t cap);

/* Called under wg_port_lock(): true if any non-WG uplink has an address. */
bool     wg_port_uplink_up_locked(const struct netif *wg_nif);

/* Called OUTSIDE wg_port_lock(): broadcast "wg.state" event. */
void     wg_port_emit_state(const char *json);

void     wg_port_crashlog(const char *tag, const char *detail);
void     wg_port_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Non-zero to defer initial wg_init() until uptime_ms >= lazy_init_ms (ESP32). */
uint32_t wg_port_lazy_init_ms(void);

#endif

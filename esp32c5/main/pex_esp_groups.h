#ifndef BTGW_PEX_ESP_GROUPS_H
#define BTGW_PEX_ESP_GROUPS_H
/* The sys, bus (v1.2), codec, fs, ui, gpio and psram PEX groups on the
 * ESP-IDF image (ESP32-C5 and ESP32-C6). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pex_rt.h"

/* pex_bus_dispatch: no module registered this op. */
#define PEX_BUS_NO_OP (-2)

/* After pex_init: initialize PSRAM detection and register sys, bus, codec,
 * fs, ui, gpio and psram groups. */
void pex_esp_groups_register(void);
/* pex_config_t.on_unload: releases bt, gpio, fs, ui, psram blocks, bus ops
 * and stream handlers owned by m. */
void pex_esp_unload(pex_mod_t *m);
/* pex_config_t.on_stop (optional): drops m's UI pane registrations on stop. */
void pex_esp_stop(pex_mod_t *m);

/* Per-group cleanup & host helpers (implemented in pex_esp_{gpio,fs,ui}.c). */
void pex_esp_gpio_unload(pex_mod_t *m);
void pex_esp_fs_unload(pex_mod_t *m);
void pex_esp_ui_unload(pex_mod_t *m);
#if CONFIG_BTGW_PEX_USB
void pex_esp_usb_poll(void);
void pex_esp_usb_unload(pex_mod_t *m);
#endif
/* Formats {"ui":[{"id","title","entry","module"},...]}. Returns 0 or -1. */
int  pex_esp_ui_list_json(char *dst, size_t cap);
/* Emit ui.reload event for a scope/id/path (returns monotonic rev > 0). */
uint32_t pex_esp_ui_emit_reload(const char *scope, const char *id,
                                const char *path, const char *reason);
/* If path is a web asset, emit ui.reload (returns rev > 0, else 0). */
uint32_t pex_esp_ui_notify_path(const char *path, const char *reason);
/* Handle WS / pex_bus_call "ui.reload" op (reads params.{scope,id,path,reason}). */
int  pex_esp_ui_reload_op(const char *frame, char *dst, size_t cap, const char **err);
/* Handle WS / pex_bus_call "ui.query" op (lists registered and js/pexui/<id> windows
 * along with their PEX backend module presence/state). */
int  pex_esp_ui_query_op(const char *frame, char *dst, size_t cap, const char **err);

/* A websocket op a module registered. `frame` is the whole request. Writes
 * the module's JSON into dst. 0, PEX_BUS_NO_OP, or -1 with *err set. */
int    pex_bus_dispatch(const char *op, const char *frame, char *dst, size_t cap, const char **err);
bool   pex_bus_has(const char *name);
/* [{"op","module"},...] */
size_t pex_bus_ops_json(char *dst, size_t cap);

/* Optional hook so pex_bus_call() can also invoke built-in host ops (e.g.
 * psram.*). Return >= 0 (reply JSON length), PEX_ENOENT if not handled, or
 * a negative PEX_E* code. */
typedef int (*pex_bus_builtin_fn)(const char *op, const char *params_json, char *reply, size_t cap);
void pex_bus_set_builtin_hook(pex_bus_builtin_fn fn);

/* Binary HTTP stream endpoints (POST /api/pex/stream/<name>).
 * All functions acquire pex_host_lock() internally. */
bool pex_bus_stream_find(const char *name);
int  pex_bus_stream_begin(const char *name, const char *query, uint32_t content_len);
int  pex_bus_stream_data(int handle, const uint8_t *buf, uint32_t len);
int  pex_bus_stream_poll(int handle, int eof, char *reply, size_t cap);
void pex_bus_stream_abort(int handle);

/* Synchronous stream driver for esp_http_server POST /api/pex/stream/<name>.
 * read_fn(ctx, buf, max_len) returns >0 bytes read, 0 on EOF, <0 on error.
 * Returns >=0 (JSON reply length in reply) on completion, or negative PEX_E*
 * (with optional error text in reply). */
typedef int (*pex_stream_read_fn)(void *ctx, uint8_t *buf, size_t max_len);
int pex_bus_stream_dispatch(const char *name, const char *query, uint32_t content_len,
                            pex_stream_read_fn read_fn, void *read_ctx,
                            char *reply, size_t cap);

#endif

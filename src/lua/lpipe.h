#ifndef BTGW_LPIPE_H
#define BTGW_LPIPE_H

/*
 * First-class Pipe Protocol v2 subscriber state for Lua scripts.
 *
 * Each script slot (0 .. LWAIT_MAX_OWNERS - 1) owns an independent
 * default-deny pipe_sub_t allowlist, an epoch counter (bumped on teardown /
 * VM reset so stale Class 2 replies are rejected), a bounded FIFO of queued
 * events, and a dropped-event counter.
 *
 * Memory placement:
 *   - CONFIG_PSRAM=1: event payload pool is allocated lazily in external QSPI
 *     PSRAM (32 entries x 1024 B = 32 KB in PSRAM; ~0 KB internal SRAM beyond
 *     per-slot pipe_sub_t metadata ~640 B).
 *   - CONFIG_PSRAM=0: compact static pool (4 entries x 512 B = 2 KB SRAM).
 *
 * Pure C over lwait + pipe_sub (with optional injected clock) so host unit
 * tests can exercise filtering, throttling, overflow, rebind, and teardown
 * directly without Lua or Pico SDK.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "api/pipe_sub.h"
#include "lua/lwait.h"

#define LPIPE_TOPIC_MAX 40u

/* Unique lwait token per Lua script slot so bus.await() wakes only its owner. */
#define LPIPE_WAIT_TOKEN(slot) (0x4C504900u | ((uint32_t)(slot) & 0xFFu))

/* Reset all Lua pipe slots, bump epochs, and clear all queued events. */
void lpipe_reset(void);

/* Teardown a single script slot: reset subscription to default-deny, bump
 * epoch, clear queued events, and zero its dropped counter. */
void lpipe_release_owner(int slot);

/* Per-slot subscription & identity accessors. */
pipe_sub_t *lpipe_slot_sub(int slot);
pipe_ref_t  lpipe_pipe_ref(int slot);
bool        lpipe_apply_sub(int slot, const char *params_json, bool is_unsub);
bool        lpipe_sub_shorthand(int slot, const char *str, size_t len, bool is_unsub);
void        lpipe_sub_reset(int slot);
size_t      lpipe_format_sub_json(int slot, char *dst, size_t cap);

/* Per-slot FIFO operations. */
bool     lpipe_pop(int slot, char *topic_out, size_t topic_cap,
                   char *json_out, size_t json_cap, size_t *json_len_out);
bool     lpipe_has_pending(int slot);
void     lpipe_flush(int slot);
uint32_t lpipe_dropped(int slot);

/* Direct timestamped emit helpers (used by hooks and host tests). */
void lpipe_emit_core_at(uint16_t core_bit, pipe_rate_t rate, uint32_t now_ms,
                        const char *topic, const char *json);
void lpipe_emit_pex_at(int mod_slot, int ev_id, pipe_rate_t rate, uint32_t now_ms,
                       const char *topic, const char *json);

/* Inject a millisecond clock for host tests (NULL restores platform clock). */
void lpipe_set_clock(uint32_t (*clock_fn)(void));

/* ---- Weak-hook counterparts wired into src/api/api.c ---- */
uint16_t    lua_pipe_any_sub_mask(void);
bool        lua_pipe_any_wants_pex(int mod_slot, int ev_id);
void        lua_pipe_rebind_all_subs(void);
void        lua_pipe_emit_core(uint16_t core_bit, pipe_rate_t rate,
                               const char *topic, const char *json);
void        lua_pipe_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate,
                              const char *topic, const char *json);
void        lua_pipe_emit_raw_core(uint16_t core_bit, pipe_rate_t rate,
                                   const char *line);
bool        lua_pipe_send_to_pipe(pipe_ref_t ref, const char *line);
pipe_sub_t *lua_pipe_sub_for_ref(pipe_ref_t ref);

#endif /* BTGW_LPIPE_H */

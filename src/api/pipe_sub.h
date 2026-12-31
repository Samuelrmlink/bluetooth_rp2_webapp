#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "api/topic_mask.h"

/*
 * BTGW Pipe Protocol v2: Default-Deny Egress Firewall, Service/PEX Event
 * Catalog, and Originating-Pipe Identity (shared by RP2350 and ESP32-C5/C6).
 *
 * Zero heap allocation, O(1) hot-path bitwise firewall check.
 */

#define PIPE_PEX_SLOTS      10u  /* max concurrent PEX event-producing modules */
#define PIPE_PEX_EV_MAX      8u  /* max distinct message types per PEX module */
#define PIPE_PEX_MOD_NAME   20u
#define PIPE_PEX_TOPIC_MAX  28u
#define PIPE_SUB_MOD_MAX    PIPE_PEX_SLOTS  /* match PIPE_PEX_SLOTS so alphabetical ordering never evicts active modules */

typedef enum {
    PIPE_KIND_NONE   = 0,
    PIPE_KIND_WS     = 1,
    PIPE_KIND_BLE    = 2,
    PIPE_KIND_SERIAL = 3,  /* handle 0 = USB CDC/USJ, 1 = HW UART */
    PIPE_KIND_LORA   = 4,
    PIPE_KIND_PEER   = 5,
    PIPE_KIND_LUA    = 6,  /* Lua script slot (0..LWAIT_MAX_OWNERS-1) */
} pipe_kind_t;

typedef enum {
    PIPE_RATE_STATE = 0,   /* never rate-throttled (disconnect, warn, gone) */
    PIPE_RATE_RPC   = 1,   /* Class 2 originating-pipe async reply */
    PIPE_RATE_MED   = 2,   /* <= 1 Hz or large snapshots */
    PIPE_RATE_HIGH  = 3,   /* 1..10 Hz */
    PIPE_RATE_BURST = 4,   /* > 10 Hz / waveform / RTT / sniffer */
} pipe_rate_t;

/* 8-byte originating-pipe token; safely passable as uint64_t across PEX ABI. */
typedef struct {
    uint8_t  kind;         /* pipe_kind_t */
    uint8_t  slot;         /* transport slot index */
    uint16_t handle;       /* BLE con_handle / lwIP fd / serial port_id */
    uint32_t epoch;        /* bumped on every connect/reset to reject stale replies */
} pipe_ref_t;

static inline uint64_t pipe_ref_pack(pipe_ref_t r) {
    return ((uint64_t)r.kind) |
           ((uint64_t)r.slot << 8) |
           ((uint64_t)r.handle << 16) |
           ((uint64_t)r.epoch << 32);
}

static inline pipe_ref_t pipe_ref_unpack(uint64_t v) {
    pipe_ref_t r;
    r.kind   = (uint8_t)(v & 0xFFu);
    r.slot   = (uint8_t)((v >> 8) & 0xFFu);
    r.handle = (uint16_t)((v >> 16) & 0xFFFFu);
    r.epoch  = (uint32_t)(v >> 32);
    return r;
}

static inline bool pipe_ref_valid(pipe_ref_t r) {
    return r.kind != PIPE_KIND_NONE;
}

/* Per-pipe egress firewall state. Starts at all-zero (default-deny). */
typedef struct {
    uint16_t core_mask;                   /* 14-bit core domains */
    uint16_t mod_mask;                    /* resolved bitmask of live catalog slots */
    uint16_t min_interval_ms;             /* optional throttle for med/high/burst */
    uint8_t  has_throttled_tx;
    uint8_t  burst_max;                   /* 0/1 = 1 event per window; 2..8 = burst per window */
    uint8_t  burst_used;                  /* throttled events emitted in current window */
    uint8_t  _pad;
    uint32_t last_throttled_ms;
    uint32_t rule_hash[PIPE_SUB_MOD_MAX]; /* reload-safe FNV-1a(mod_name), 0 = unused */
    uint8_t  rule_ev[PIPE_SUB_MOD_MAX];   /* 8-bit message-type allowlist (0xFF = "*") */
    uint8_t  mod_ev_mask[PIPE_PEX_SLOTS]; /* resolved ev_mask per live catalog slot */
} pipe_sub_t;

/* ---- Global Service & PEX Event Catalog ---- */

/* Reset catalog (for unit tests). */
void pipe_catalog_reset(void);

/* Monotonic catalog revision bumped on module load/unload or event declare/observe. */
uint32_t pipe_catalog_rev(void);

/* FNV-1a 32-bit hash used to bind module subscriptions across reloads. */
uint32_t pipe_name_hash(const char *s, size_t len);

/* Register a loaded PEX module into a catalog slot (0..PIPE_PEX_SLOTS-1), or -1 if full. */
int pipe_catalog_register_mod(const char *mod_name);

/* Unregister a PEX module slot on unload. */
void pipe_catalog_unregister_mod(int slot);

/* Look up live catalog slot by module name (or -1 if not loaded). */
int pipe_catalog_find_mod(const char *mod_name, size_t len);

/* Return live module name for slot, or NULL if unused. */
const char *pipe_catalog_mod_name(int slot);

/* Declare an event topic + rate class for a PEX module slot. Returns ev_id (0..7) or -1. */
int pipe_catalog_declare_event(int slot, const char *topic, pipe_rate_t rate);

/* Look up event id (0..7) for a topic within a module slot, or auto-observe if space remains. */
int pipe_catalog_resolve_event(int slot, const char *topic, pipe_rate_t *rate_out);

/* Resolve an emitted topic for `self_slot`: prefers `self_slot` if it already
 * owns `topic`, otherwise routes to whichever live catalog slot declared `topic`
 * (preventing cross-module vtable callbacks from creating shadow events),
 * falling back to auto-observing under `self_slot` only if undeclared everywhere. */
int pipe_catalog_resolve_emit(int self_slot, const char *topic,
                              int *slot_out, pipe_rate_t *rate_out);

/* Find an already-known event (declared or observed) across all live modules (for JSON sniffing). */
bool pipe_catalog_find_topic(const char *topic, size_t len,
                             int *slot_out, int *ev_id_out, pipe_rate_t *rate_out);

/* Return topic string for (slot, ev_id), or NULL. */
const char *pipe_catalog_event_topic(int slot, int ev_id, pipe_rate_t *rate_out);

/* Format `sys.services` JSON result (full or compact low-MTU mode). */
size_t pipe_catalog_format_json(bool compact, char *dst, size_t cap);

/* ---- Per-Pipe Firewall Operations ---- */

/* Reset a pipe's firewall to strict default-deny (0x0000). */
void pipe_sub_reset(pipe_sub_t *s);

/* Resolve `rules[]` (name-hashed) into fast `mod_mask` + `mod_ev_mask[]` for live slots.
 * Call after catalog changes (module load/unload) or subscription edits. */
void pipe_sub_rebind(pipe_sub_t *s);

/* Apply `sys.sub` (is_unsub=false) or `sys.unsub` (is_unsub=true) JSON params.
 * Supports v2 (`core`, `pex`, `mode`, `min_interval_ms`), compact (`cm`, `pm`, `ms`),
 * and legacy v1 (`mask`, `topics`, `add`, `replace`). Returns false on malformed params. */
bool pipe_sub_apply_json(pipe_sub_t *s, const char *params, bool is_unsub);

/* Merge `src` allowlist into `dst` (used by peer_fwd to aggregate upstream masks). */
void pipe_sub_merge(pipe_sub_t *dst, const pipe_sub_t *src);

/* Compare two subscriptions (ignoring throttle timestamps). */
bool pipe_sub_equal(const pipe_sub_t *a, const pipe_sub_t *b);

/* True if pipe allows nothing at all (completely silent). */
bool pipe_sub_is_empty(const pipe_sub_t *s);

/* Hot-path firewall check for a Class 3 core domain event. Updates throttle timestamp on allow. */
bool pipe_sub_allows_core(pipe_sub_t *s, uint16_t core_bit, pipe_rate_t rate, uint32_t now_ms);

/* Hot-path firewall check for a Class 3 PEX module event. Updates throttle timestamp on allow. */
bool pipe_sub_allows_pex(pipe_sub_t *s, int slot, int ev_id, pipe_rate_t rate, uint32_t now_ms);

/* Side-effect-free check (does NOT update throttle timer) for producer short-circuiting. */
bool pipe_sub_wants_pex(const pipe_sub_t *s, int slot, int ev_id);

/* Format current pipe subscription state as JSON for `sys.sub` / `sys.unsub` reply or peer_fwd push. */
size_t pipe_sub_format_json(const pipe_sub_t *s, char *dst, size_t cap);

/* Helper: extract `"evt":"<topic>"` from a raw JSON event frame without copying. */
bool pipe_json_extract_evt(const char *json, size_t len, const char **topic_out, size_t *topic_len_out);

/* Helper: extract integer `"rid":N` from a raw JSON event frame (returns false if absent). */
bool pipe_json_extract_rid(const char *json, size_t len, long *rid_out);

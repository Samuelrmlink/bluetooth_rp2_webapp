#include "lua/lpipe.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "autoconf.h"

#if CONFIG_PSRAM
#include "mem/psram.h"
#endif

#ifndef BTGW_HOST_TEST
#include "pico/time.h"
#endif

/*
 * Pool geometry:
 *   - CONFIG_PSRAM=1: 32 entries x 1024 B = 32 KB in external QSPI PSRAM,
 *     up to 8 queued events per script slot so one noisy subscriber cannot
 *     starve others. Falls back to 4 entries via calloc if PSRAM is absent.
 *   - CONFIG_PSRAM=0: 4 entries x 512 B = 2 KB static BSS in internal SRAM.
 */
#if CONFIG_PSRAM
#define LPIPE_EV_MAX          976u   /* 4+1+1+2+40+976 = 1024 B per entry */
#define LPIPE_POOL_CAP_PSRAM  32u
#define LPIPE_POOL_CAP_FALLBK 4u
#define LPIPE_SLOT_MAX_PSRAM  8u
#define LPIPE_SLOT_MAX_FALLBK 4u
#else
#define LPIPE_EV_MAX          464u   /* 4+1+1+2+40+464 = 512 B per entry */
#define LPIPE_POOL_CAP_STATIC 4u
#define LPIPE_SLOT_MAX_STATIC 4u
#endif

typedef struct {
    uint32_t seq;                    /* 0 = free; >0 = monotonic arrival order */
    uint8_t  owner;                  /* script slot 0 .. LWAIT_MAX_OWNERS - 1 */
    uint8_t  _pad;
    uint16_t len;                    /* strlen(json) */
    char     topic[LPIPE_TOPIC_MAX];
    char     json[LPIPE_EV_MAX];
} lpipe_ev_t;

typedef struct {
    pipe_sub_t sub;
    uint32_t   epoch;
    uint32_t   dropped;
} lpipe_slot_t;

static lpipe_slot_t s_slots[LWAIT_MAX_OWNERS];
static uint32_t     s_seq;
static uint32_t   (*s_clock_fn)(void);

#if CONFIG_PSRAM
static lpipe_ev_t *s_pool;
static size_t      s_pool_cap;
static size_t      s_slot_max;
static bool        s_pool_tried;

static bool ensure_pool(void) {
    if (s_pool) { return true; }
    if (s_pool_tried) { return false; }
    s_pool_tried = true;
    if (psram_available()) {
        size_t sz = sizeof(lpipe_ev_t) * LPIPE_POOL_CAP_PSRAM;
        s_pool = (lpipe_ev_t *)psram_alloc(sz, (void *)&s_pool);
        if (s_pool) {
            memset(s_pool, 0, sz);
            s_pool_cap = LPIPE_POOL_CAP_PSRAM;
            s_slot_max = LPIPE_SLOT_MAX_PSRAM;
            return true;
        }
    }
    s_pool = (lpipe_ev_t *)calloc(LPIPE_POOL_CAP_FALLBK, sizeof(lpipe_ev_t));
    if (s_pool) {
        s_pool_cap = LPIPE_POOL_CAP_FALLBK;
        s_slot_max = LPIPE_SLOT_MAX_FALLBK;
        return true;
    }
    return false;
}
#else
static lpipe_ev_t s_pool_static[LPIPE_POOL_CAP_STATIC];
static lpipe_ev_t *const s_pool = s_pool_static;
static const size_t s_pool_cap = LPIPE_POOL_CAP_STATIC;
static const size_t s_slot_max = LPIPE_SLOT_MAX_STATIC;

static bool ensure_pool(void) {
    return true;
}
#endif

static bool slot_ok(int slot) {
    return slot >= 0 && slot < LWAIT_MAX_OWNERS;
}

static uint32_t next_epoch(uint32_t cur) {
    uint32_t e = cur + 1u;
    return e ? e : 1u;
}

static uint32_t lpipe_now_ms(void) {
    if (s_clock_fn) { return s_clock_fn(); }
#ifndef BTGW_HOST_TEST
    return to_ms_since_boot(get_absolute_time());
#else
    return 0u;
#endif
}

void lpipe_set_clock(uint32_t (*clock_fn)(void)) {
    s_clock_fn = clock_fn;
}

/* Compact sequence numbers if the 32-bit counter ever wraps around 0. */
static uint32_t next_seq(void) {
    if (++s_seq != 0u) { return s_seq; }
    /* Renumber active entries preserving relative order. */
    uint32_t assigned = 0u;
    if (s_pool) {
        for (size_t pass = 0; pass < s_pool_cap; pass++) {
            int best = -1;
            uint32_t best_seq = 0u;
            for (size_t i = 0; i < s_pool_cap; i++) {
                uint32_t q = s_pool[i].seq;
                if (q > assigned && (best < 0 || q < best_seq)) {
                    best = (int)i;
                    best_seq = q;
                }
            }
            if (best < 0) { break; }
            s_pool[best].seq = ++assigned;
        }
    }
    s_seq = assigned + 1u;
    return s_seq;
}

static bool enqueue_event(uint8_t slot, const char *topic, const char *json, size_t jlen) {
    if (slot >= LWAIT_MAX_OWNERS) { return false; }
    if (!ensure_pool()) {
        s_slots[slot].dropped++;
        return false;
    }

    size_t own_count = 0u;
    int free_idx = -1;
    int own_oldest_idx = -1;
    uint32_t own_oldest_seq = 0u;
    int any_oldest_idx = -1;
    uint32_t any_oldest_seq = 0u;

    for (size_t i = 0; i < s_pool_cap; i++) {
        uint32_t q = s_pool[i].seq;
        if (q == 0u) {
            if (free_idx < 0) { free_idx = (int)i; }
            continue;
        }
        if (any_oldest_idx < 0 || q < any_oldest_seq) {
            any_oldest_idx = (int)i;
            any_oldest_seq = q;
        }
        if (s_pool[i].owner == slot) {
            own_count++;
            if (own_oldest_idx < 0 || q < own_oldest_seq) {
                own_oldest_idx = (int)i;
                own_oldest_seq = q;
            }
        }
    }

    int idx = -1;
    if (own_count >= s_slot_max && own_oldest_idx >= 0) {
        /* Per-script quota full: drop oldest for this script to keep freshest data. */
        idx = own_oldest_idx;
        s_slots[slot].dropped++;
    } else if (free_idx >= 0) {
        idx = free_idx;
    } else if (own_oldest_idx >= 0) {
        /* Shared pool full: evict our own oldest first. */
        idx = own_oldest_idx;
        s_slots[slot].dropped++;
    } else if (any_oldest_idx >= 0) {
        /* Shared pool occupied exclusively by other scripts: evict globally oldest. */
        idx = any_oldest_idx;
        uint8_t victim = s_pool[idx].owner;
        if (victim < LWAIT_MAX_OWNERS) {
            s_slots[victim].dropped++;
        }
    } else {
        s_slots[slot].dropped++;
        return false;
    }

    lpipe_ev_t *ev = &s_pool[idx];
    ev->seq = next_seq();
    ev->owner = slot;
    snprintf(ev->topic, sizeof(ev->topic), "%s", topic ? topic : "");
    if (!json) {
        json = "null";
        jlen = 4u;
    }
    if (jlen >= sizeof(ev->json)) {
        jlen = sizeof(ev->json) - 1u;
    }
    memcpy(ev->json, json, jlen);
    ev->json[jlen] = '\0';
    ev->len = (uint16_t)jlen;

    (void)lwait_deliver(LPIPE_WAIT_TOKEN(slot), LWAIT_NO_LINK, 0u);
    return true;
}

void lpipe_reset(void) {
    for (int i = 0; i < LWAIT_MAX_OWNERS; i++) {
        pipe_sub_reset(&s_slots[i].sub);
        s_slots[i].epoch = next_epoch(s_slots[i].epoch);
        s_slots[i].dropped = 0u;
    }
    if (s_pool) {
        for (size_t i = 0; i < s_pool_cap; i++) {
            s_pool[i].seq = 0u;
        }
    }
    s_seq = 0u;
}

void lpipe_release_owner(int slot) {
    if (!slot_ok(slot)) { return; }
    pipe_sub_reset(&s_slots[slot].sub);
    s_slots[slot].epoch = next_epoch(s_slots[slot].epoch);
    s_slots[slot].dropped = 0u;
    lpipe_flush(slot);
}

pipe_sub_t *lpipe_slot_sub(int slot) {
    return slot_ok(slot) ? &s_slots[slot].sub : NULL;
}

pipe_ref_t lpipe_pipe_ref(int slot) {
    pipe_ref_t r = { 0, 0, 0, 0 };
    if (!slot_ok(slot)) { return r; }
    if (s_slots[slot].epoch == 0u) {
        s_slots[slot].epoch = 1u;
    }
    r.kind   = PIPE_KIND_LUA;
    r.slot   = (uint8_t)slot;
    r.handle = (uint16_t)slot;
    r.epoch  = s_slots[slot].epoch;
    return r;
}

bool lpipe_apply_sub(int slot, const char *params_json, bool is_unsub) {
    if (!slot_ok(slot)) { return false; }
    if (s_slots[slot].epoch == 0u) { s_slots[slot].epoch = 1u; }
    return pipe_sub_apply_json(&s_slots[slot].sub, params_json, is_unsub);
}

void lpipe_sub_reset(int slot) {
    if (!slot_ok(slot)) { return; }
    pipe_sub_reset(&s_slots[slot].sub);
}

bool lpipe_sub_shorthand(int slot, const char *str, size_t len, bool is_unsub) {
    if (!slot_ok(slot) || !str || len == 0u) { return false; }
    if (s_slots[slot].epoch == 0u) { s_slots[slot].epoch = 1u; }

    char tok[64];
    if (len >= sizeof(tok)) { return false; }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)str[i];
        if (c < 0x20u || c == '"' || c == '\\') { return false; }
        tok[i] = (char)c;
    }
    tok[len] = '\0';

    char json[192];
    const char *mode_pfx = is_unsub ? "{" : "{\"mode\":\"add\",";

    /* 1. Exact live PEX event topic (e.g. "usb_meter.readout"). */
    int mod_slot = -1, ev_id = -1;
    if (pipe_catalog_find_topic(tok, len, &mod_slot, &ev_id, NULL)) {
        const char *mname = pipe_catalog_mod_name(mod_slot);
        if (mname && mname[0]) {
            snprintf(json, sizeof(json), "%s\"pex\":{\"%s\":[\"%s\"]}}",
                     mode_pfx, mname, tok);
            return pipe_sub_apply_json(&s_slots[slot].sub, json, is_unsub);
        }
    }

    /* 2. Live PEX module name (e.g. "usb_meter") -> all events of that module. */
    if (pipe_catalog_find_mod(tok, len) >= 0) {
        snprintf(json, sizeof(json), "%s\"pex\":{\"%s\":\"*\"}}",
                 mode_pfx, tok);
        return pipe_sub_apply_json(&s_slots[slot].sub, json, is_unsub);
    }

    /* 3. Core domain name (e.g. "sd", "sys", "log", "ble", "pex_meta"). */
    uint16_t core_bit = topic_mask_name(tok, len);
    if (core_bit != 0u) {
        snprintf(json, sizeof(json), "%s\"mask\":%u}", mode_pfx, (unsigned)core_bit);
        return pipe_sub_apply_json(&s_slots[slot].sub, json, is_unsub);
    }

    /* 4. Core topic (e.g. "sd.state", "dev.connected"). */
    core_bit = topic_mask_bit(tok);
    if (core_bit != 0u) {
        snprintf(json, sizeof(json), "%s\"mask\":%u}", mode_pfx, (unsigned)core_bit);
        return pipe_sub_apply_json(&s_slots[slot].sub, json, is_unsub);
    }

    /* 5. Reload-safe pre-subscription for a not-yet-loaded PEX module/topic. */
    const char *dot = strchr(tok, '.');
    if (dot && dot > tok) {
        char mname[PIPE_PEX_MOD_NAME];
        size_t mlen = (size_t)(dot - tok);
        if (mlen >= sizeof(mname)) { mlen = sizeof(mname) - 1u; }
        memcpy(mname, tok, mlen);
        mname[mlen] = '\0';
        snprintf(json, sizeof(json), "%s\"pex\":{\"%s\":[\"%s\"]}}",
                 mode_pfx, mname, tok);
        return pipe_sub_apply_json(&s_slots[slot].sub, json, is_unsub);
    }

    snprintf(json, sizeof(json), "%s\"pex\":{\"%s\":\"*\"}}", mode_pfx, tok);
    return pipe_sub_apply_json(&s_slots[slot].sub, json, is_unsub);
}

size_t lpipe_format_sub_json(int slot, char *dst, size_t cap) {
    if (!slot_ok(slot) || !dst || cap == 0u) { return 0u; }
    return pipe_sub_format_json(&s_slots[slot].sub, dst, cap);
}

bool lpipe_pop(int slot, char *topic_out, size_t topic_cap,
               char *json_out, size_t json_cap, size_t *json_len_out) {
    if (!slot_ok(slot) || !s_pool) { return false; }

    int best = -1;
    uint32_t best_seq = 0u;
    for (size_t i = 0; i < s_pool_cap; i++) {
        uint32_t q = s_pool[i].seq;
        if (q != 0u && s_pool[i].owner == (uint8_t)slot) {
            if (best < 0 || q < best_seq) {
                best = (int)i;
                best_seq = q;
            }
        }
    }
    if (best < 0) { return false; }

    lpipe_ev_t *ev = &s_pool[best];
    if (topic_out && topic_cap > 0u) {
        snprintf(topic_out, topic_cap, "%s", ev->topic);
    }
    size_t copy_len = ev->len;
    if (json_out && json_cap > 0u) {
        if (copy_len >= json_cap) { copy_len = json_cap - 1u; }
        memcpy(json_out, ev->json, copy_len);
        json_out[copy_len] = '\0';
    }
    if (json_len_out) { *json_len_out = copy_len; }
    ev->seq = 0u;
    return true;
}

bool lpipe_has_pending(int slot) {
    if (!slot_ok(slot) || !s_pool) { return false; }
    for (size_t i = 0; i < s_pool_cap; i++) {
        if (s_pool[i].seq != 0u && s_pool[i].owner == (uint8_t)slot) {
            return true;
        }
    }
    return false;
}

void lpipe_flush(int slot) {
    if (!slot_ok(slot) || !s_pool) { return; }
    for (size_t i = 0; i < s_pool_cap; i++) {
        if (s_pool[i].seq != 0u && s_pool[i].owner == (uint8_t)slot) {
            s_pool[i].seq = 0u;
        }
    }
}

uint32_t lpipe_dropped(int slot) {
    return slot_ok(slot) ? s_slots[slot].dropped : 0u;
}

void lpipe_emit_core_at(uint16_t core_bit, pipe_rate_t rate, uint32_t now_ms,
                        const char *topic, const char *json) {
    if (!core_bit || !topic) { return; }
    size_t jlen = json ? strlen(json) : 4u;
    for (int i = 0; i < LWAIT_MAX_OWNERS; i++) {
        if (pipe_sub_allows_core(&s_slots[i].sub, core_bit, rate, now_ms)) {
            (void)enqueue_event((uint8_t)i, topic, json, jlen);
        }
    }
}

void lpipe_emit_pex_at(int mod_slot, int ev_id, pipe_rate_t rate, uint32_t now_ms,
                       const char *topic, const char *json) {
    if (mod_slot < 0 || !topic) { return; }
    size_t jlen = json ? strlen(json) : 4u;
    for (int i = 0; i < LWAIT_MAX_OWNERS; i++) {
        if (pipe_sub_allows_pex(&s_slots[i].sub, mod_slot, ev_id, rate, now_ms)) {
            (void)enqueue_event((uint8_t)i, topic, json, jlen);
        }
    }
}

/* ---- Minimal JSON envelope extractor for raw/Class-2 frames ---- */

static const char *skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) { p++; }
    return p;
}

static const char *skip_json_val(const char *p) {
    p = skip_ws(p);
    if (!p || !*p) { return p; }
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) { p += 2; }
            else { p++; }
        }
        if (*p == '"') { p++; }
        return p;
    }
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                p = skip_json_val(p);
                continue;
            }
            if (*p == open) { depth++; }
            else if (*p == close) { depth--; }
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) { p++; }
    return p;
}

static bool extract_data_span(const char *line, const char **data_out, size_t *data_len_out) {
    const char *p = skip_ws(line);
    if (!p || *p != '{') { return false; }
    p++;
    while (*p) {
        p = skip_ws(p);
        if (*p == '}') { return false; }
        if (*p == ',') { p++; continue; }
        if (*p != '"') { return false; }
        const char *ks = ++p;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) { p += 2; }
            else { p++; }
        }
        size_t kl = (size_t)(p - ks);
        if (*p != '"') { return false; }
        p = skip_ws(p + 1);
        if (*p != ':') { return false; }
        const char *val = skip_ws(p + 1);
        const char *end = skip_json_val(val);
        if (kl == 4u && memcmp(ks, "data", 4u) == 0) {
            if (data_out)     { *data_out     = val; }
            if (data_len_out) { *data_len_out = (size_t)(end - val); }
            return true;
        }
        p = end;
    }
    return false;
}

/* ---- Weak-hook counterparts for src/api/api.c ---- */

uint16_t lua_pipe_any_sub_mask(void) {
    uint16_t m = 0u;
    for (int i = 0; i < LWAIT_MAX_OWNERS; i++) {
        m |= s_slots[i].sub.core_mask;
    }
    return m;
}

bool lua_pipe_any_wants_pex(int mod_slot, int ev_id) {
    if (mod_slot < 0) { return false; }
    for (int i = 0; i < LWAIT_MAX_OWNERS; i++) {
        if (pipe_sub_wants_pex(&s_slots[i].sub, mod_slot, ev_id)) {
            return true;
        }
    }
    return false;
}

void lua_pipe_rebind_all_subs(void) {
    for (int i = 0; i < LWAIT_MAX_OWNERS; i++) {
        pipe_sub_rebind(&s_slots[i].sub);
    }
}

void lua_pipe_emit_core(uint16_t core_bit, pipe_rate_t rate,
                        const char *topic, const char *json) {
    lpipe_emit_core_at(core_bit, rate, lpipe_now_ms(), topic, json);
}

void lua_pipe_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate,
                       const char *topic, const char *json) {
    lpipe_emit_pex_at(mod_slot, ev_id, rate, lpipe_now_ms(), topic, json);
}

void lua_pipe_emit_raw_core(uint16_t core_bit, pipe_rate_t rate, const char *line) {
    if (!core_bit || !line || !line[0]) { return; }
    if ((lua_pipe_any_sub_mask() & core_bit) == 0u) { return; }
    size_t len = strlen(line);
    const char *t = NULL;
    size_t tlen = 0u;
    char topic[LPIPE_TOPIC_MAX];
    if (pipe_json_extract_evt(line, len, &t, &tlen)) {
        if (tlen >= sizeof(topic)) { tlen = sizeof(topic) - 1u; }
        memcpy(topic, t, tlen);
        topic[tlen] = '\0';
    } else {
        snprintf(topic, sizeof(topic), "raw");
    }
    const char *data = line;
    size_t dlen = len;
    (void)extract_data_span(line, &data, &dlen);
    uint32_t now = lpipe_now_ms();
    for (int i = 0; i < LWAIT_MAX_OWNERS; i++) {
        if (pipe_sub_allows_core(&s_slots[i].sub, core_bit, rate, now)) {
            (void)enqueue_event((uint8_t)i, topic, data, dlen);
        }
    }
}

bool lua_pipe_send_to_pipe(pipe_ref_t ref, const char *line) {
    if (ref.kind != PIPE_KIND_LUA || ref.slot >= LWAIT_MAX_OWNERS || !line || !line[0]) {
        return false;
    }
    lpipe_slot_t *s = &s_slots[ref.slot];
    if (s->epoch == 0u || s->epoch != ref.epoch) {
        return false;
    }
    size_t len = strlen(line);
    const char *t = NULL;
    size_t tlen = 0u;
    char topic[LPIPE_TOPIC_MAX];
    if (pipe_json_extract_evt(line, len, &t, &tlen)) {
        if (tlen >= sizeof(topic)) { tlen = sizeof(topic) - 1u; }
        memcpy(topic, t, tlen);
        topic[tlen] = '\0';
    } else {
        snprintf(topic, sizeof(topic), "rpc.reply");
    }
    const char *data = line;
    size_t dlen = len;
    (void)extract_data_span(line, &data, &dlen);
    return enqueue_event(ref.slot, topic, data, dlen);
}

pipe_sub_t *lua_pipe_sub_for_ref(pipe_ref_t ref) {
    if (ref.kind != PIPE_KIND_LUA || ref.slot >= LWAIT_MAX_OWNERS) {
        return NULL;
    }
    lpipe_slot_t *s = &s_slots[ref.slot];
    if (s->epoch == 0u || s->epoch != ref.epoch) {
        return NULL;
    }
    return &s->sub;
}

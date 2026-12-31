#include "api/pipe_sub.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char    topic[PIPE_PEX_TOPIC_MAX];
    uint8_t rate;
    uint8_t used;
} pex_ev_entry_t;

typedef struct {
    bool           used;
    char           name[PIPE_PEX_MOD_NAME];
    uint32_t       name_hash;
    uint8_t        ev_count;
    pex_ev_entry_t evs[PIPE_PEX_EV_MAX];
} pex_mod_cat_t;

static pex_mod_cat_t s_cat[PIPE_PEX_SLOTS];
static uint32_t      s_rev = 1u;

static const char *rate_name(pipe_rate_t r) {
    switch (r) {
    case PIPE_RATE_STATE: return "state";
    case PIPE_RATE_RPC:   return "rpc";
    case PIPE_RATE_MED:   return "med";
    case PIPE_RATE_HIGH:  return "high";
    case PIPE_RATE_BURST: return "burst";
    default:              return "med";
    }
}

static bool rate_is_throttlable(pipe_rate_t r) {
    return r == PIPE_RATE_MED || r == PIPE_RATE_HIGH || r == PIPE_RATE_BURST;
}

uint32_t pipe_name_hash(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h ? h : 1u;
}

void pipe_catalog_reset(void) {
    memset(s_cat, 0, sizeof s_cat);
    s_rev = 1u;
}

uint32_t pipe_catalog_rev(void) {
    return s_rev;
}

int pipe_catalog_register_mod(const char *mod_name) {
    if (!mod_name || !mod_name[0]) return -1;
    size_t nlen = strlen(mod_name);
    uint32_t h = pipe_name_hash(mod_name, nlen);
    int free_i = -1;
    for (int i = 0; i < (int)PIPE_PEX_SLOTS; i++) {
        if (s_cat[i].used && s_cat[i].name_hash == h &&
            strcmp(s_cat[i].name, mod_name) == 0) {
            return i;
        }
        if (!s_cat[i].used && free_i < 0) free_i = i;
    }
    if (free_i < 0) return -1;
    memset(&s_cat[free_i], 0, sizeof s_cat[free_i]);
    s_cat[free_i].used = true;
    snprintf(s_cat[free_i].name, sizeof s_cat[free_i].name, "%s", mod_name);
    s_cat[free_i].name_hash = h;
    s_rev++;
    return free_i;
}

void pipe_catalog_unregister_mod(int slot) {
    if (slot < 0 || slot >= (int)PIPE_PEX_SLOTS) return;
    if (!s_cat[slot].used) return;
    memset(&s_cat[slot], 0, sizeof s_cat[slot]);
    s_rev++;
}

int pipe_catalog_find_mod(const char *mod_name, size_t len) {
    if (!mod_name || len == 0) return -1;
    uint32_t h = pipe_name_hash(mod_name, len);
    for (int i = 0; i < (int)PIPE_PEX_SLOTS; i++) {
        if (s_cat[i].used && s_cat[i].name_hash == h &&
            strlen(s_cat[i].name) == len && memcmp(s_cat[i].name, mod_name, len) == 0) {
            return i;
        }
    }
    return -1;
}

const char *pipe_catalog_mod_name(int slot) {
    if (slot < 0 || slot >= (int)PIPE_PEX_SLOTS || !s_cat[slot].used) return NULL;
    return s_cat[slot].name;
}

int pipe_catalog_declare_event(int slot, const char *topic, pipe_rate_t rate) {
    if (slot < 0 || slot >= (int)PIPE_PEX_SLOTS || !s_cat[slot].used) return -1;
    if (!topic || !topic[0]) return -1;
    pex_mod_cat_t *m = &s_cat[slot];
    for (int i = 0; i < (int)PIPE_PEX_EV_MAX; i++) {
        if (m->evs[i].used && strcmp(m->evs[i].topic, topic) == 0) {
            if (m->evs[i].rate != rate) {
                m->evs[i].rate = rate;
                s_rev++;
            }
            return i;
        }
    }
    for (int i = 0; i < (int)PIPE_PEX_EV_MAX; i++) {
        if (!m->evs[i].used) {
            m->evs[i].used = true;
            snprintf(m->evs[i].topic, sizeof m->evs[i].topic, "%s", topic);
            m->evs[i].rate = rate;
            if ((uint8_t)(i + 1) > m->ev_count) m->ev_count = (uint8_t)(i + 1);
            s_rev++;
            return i;
        }
    }
    return -1;
}

int pipe_catalog_resolve_event(int slot, const char *topic, pipe_rate_t *rate_out) {
    if (slot < 0 || slot >= (int)PIPE_PEX_SLOTS || !s_cat[slot].used || !topic || !topic[0]) {
        if (rate_out) *rate_out = PIPE_RATE_MED;
        return -1;
    }
    pex_mod_cat_t *m = &s_cat[slot];
    for (int i = 0; i < (int)PIPE_PEX_EV_MAX; i++) {
        if (m->evs[i].used && strcmp(m->evs[i].topic, topic) == 0) {
            if (rate_out) *rate_out = m->evs[i].rate;
            return i;
        }
    }
    /* Auto-observe undeclared legacy PEX event so discovery sees it. */
    int id = pipe_catalog_declare_event(slot, topic, PIPE_RATE_MED);
    if (rate_out) *rate_out = PIPE_RATE_MED;
    return id;
}

int pipe_catalog_resolve_emit(int self_slot, const char *topic,
                              int *slot_out, pipe_rate_t *rate_out) {
    if (slot_out) *slot_out = self_slot;
    if (self_slot < 0 || self_slot >= (int)PIPE_PEX_SLOTS || !s_cat[self_slot].used ||
        !topic || !topic[0]) {
        if (rate_out) *rate_out = PIPE_RATE_MED;
        return -1;
    }
    /* 1. Fast path: topic already registered on caller's own slot. */
    pex_mod_cat_t *m = &s_cat[self_slot];
    for (int i = 0; i < (int)PIPE_PEX_EV_MAX; i++) {
        if (m->evs[i].used && strcmp(m->evs[i].topic, topic) == 0) {
            if (rate_out) *rate_out = m->evs[i].rate;
            return i;
        }
    }
    /* 2. Cross-module callback path (e.g., driver calling coordinator vtable):
     *    if another live PEX module declared this exact topic, attribute to it
     *    instead of creating a shadow entry under `self_slot`. */
    int owner_slot = -1;
    int owner_ev = -1;
    pipe_rate_t owner_rate = PIPE_RATE_MED;
    if (pipe_catalog_find_topic(topic, strlen(topic), &owner_slot, &owner_ev, &owner_rate)) {
        if (slot_out) *slot_out = owner_slot;
        if (rate_out) *rate_out = owner_rate;
        return owner_ev;
    }
    /* 3. Legacy fallback: auto-observe under caller's slot. */
    int id = pipe_catalog_declare_event(self_slot, topic, PIPE_RATE_MED);
    if (rate_out) *rate_out = PIPE_RATE_MED;
    return id;
}

bool pipe_catalog_find_topic(const char *topic, size_t len,
                             int *slot_out, int *ev_id_out, pipe_rate_t *rate_out) {
    if (!topic || len == 0) return false;
    for (int s = 0; s < (int)PIPE_PEX_SLOTS; s++) {
        if (!s_cat[s].used) continue;
        for (int e = 0; e < (int)PIPE_PEX_EV_MAX; e++) {
            if (s_cat[s].evs[e].used &&
                strlen(s_cat[s].evs[e].topic) == len &&
                memcmp(s_cat[s].evs[e].topic, topic, len) == 0) {
                if (slot_out)  *slot_out  = s;
                if (ev_id_out) *ev_id_out = e;
                if (rate_out)  *rate_out  = s_cat[s].evs[e].rate;
                return true;
            }
        }
    }
    return false;
}

const char *pipe_catalog_event_topic(int slot, int ev_id, pipe_rate_t *rate_out) {
    if (slot < 0 || slot >= (int)PIPE_PEX_SLOTS || !s_cat[slot].used) return NULL;
    if (ev_id < 0 || ev_id >= (int)PIPE_PEX_EV_MAX || !s_cat[slot].evs[ev_id].used) return NULL;
    if (rate_out) *rate_out = s_cat[slot].evs[ev_id].rate;
    return s_cat[slot].evs[ev_id].topic;
}

size_t pipe_catalog_format_json(bool compact, char *dst, size_t cap) {
    if (!dst || cap < 8u) return 0;
    size_t n = 0;
    if (compact) {
        n += (size_t)snprintf(dst + n, cap - n, "{\"proto\":2,\"rev\":%lu,\"c\":[",
                              (unsigned long)s_rev);
        for (unsigned i = 0; i < TOPIC_COUNT && n + 20u < cap; i++) {
            const char *nm = topic_mask_idx_name(i);
            n += (size_t)snprintf(dst + n, cap - n, "%s\"%s\"", i ? "," : "", nm ? nm : "");
        }
        n += (size_t)snprintf(dst + n, cap - n, "],\"p\":[");
        bool first_m = true;
        for (int s = 0; s < (int)PIPE_PEX_SLOTS && n + 40u < cap; s++) {
            if (!s_cat[s].used) continue;
            n += (size_t)snprintf(dst + n, cap - n, "%s[%d,\"%s\",[",
                                  first_m ? "" : ",", s, s_cat[s].name);
            first_m = false;
            bool first_e = true;
            for (int e = 0; e < (int)PIPE_PEX_EV_MAX && n + 48u < cap; e++) {
                if (!s_cat[s].evs[e].used) continue;
                n += (size_t)snprintf(dst + n, cap - n, "%s\"%s\"",
                                      first_e ? "" : ",", s_cat[s].evs[e].topic);
                first_e = false;
            }
            n += (size_t)snprintf(dst + n, cap - n, "]]");
        }
        n += (size_t)snprintf(dst + n, cap - n, "]}");
        return n < cap ? n : cap - 1u;
    }

    n += (size_t)snprintf(dst + n, cap - n, "{\"proto\":2,\"rev\":%lu,\"core\":[",
                          (unsigned long)s_rev);
    for (unsigned i = 0; i < TOPIC_COUNT && n + 48u < cap; i++) {
        const char *nm = topic_mask_idx_name(i);
        const char *rt = topic_mask_idx_is_high_rate(i) ? "high" : "state";
        n += (size_t)snprintf(dst + n, cap - n, "%s{\"id\":%u,\"name\":\"%s\",\"rate\":\"%s\"}",
                              i ? "," : "", i, nm ? nm : "", rt);
    }
    n += (size_t)snprintf(dst + n, cap - n, "],\"pex\":[");
    bool first_m = true;
    for (int s = 0; s < (int)PIPE_PEX_SLOTS && n + 64u < cap; s++) {
        if (!s_cat[s].used) continue;
        n += (size_t)snprintf(dst + n, cap - n, "%s{\"slot\":%d,\"name\":\"%s\",\"events\":[",
                              first_m ? "" : ",", s, s_cat[s].name);
        first_m = false;
        bool first_e = true;
        for (int e = 0; e < (int)PIPE_PEX_EV_MAX && n + 80u < cap; e++) {
            if (!s_cat[s].evs[e].used) continue;
            n += (size_t)snprintf(dst + n, cap - n,
                                  "%s{\"id\":%d,\"topic\":\"%s\",\"rate\":\"%s\"}",
                                  first_e ? "" : ",", e,
                                  s_cat[s].evs[e].topic, rate_name(s_cat[s].evs[e].rate));
            first_e = false;
        }
        n += (size_t)snprintf(dst + n, cap - n, "]}");
    }
    n += (size_t)snprintf(dst + n, cap - n, "]}");
    return n < cap ? n : cap - 1u;
}

/* ---- Minimal Zero-Alloc JSON Helpers ---- */

static const char *skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *skip_val(const char *p) {
    p = skip_ws(p);
    if (!p || !*p) return p;
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p += 2;
            else p++;
        }
        if (*p == '"') p++;
        return p;
    }
    if (*p == '{' || *p == '[') {
        char open = *p, close = (*p == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') {
                p = skip_val(p);
                continue;
            }
            if (*p == open) depth++;
            else if (*p == close) depth--;
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' && !isspace((unsigned char)*p)) p++;
    return p;
}

/* Find top-level key within JSON object `obj` (pointing at '{'). Returns pointer to value or NULL. */
static const char *obj_find(const char *obj, const char *key) {
    if (!obj || !key) return NULL;
    const char *p = skip_ws(obj);
    if (*p != '{') return NULL;
    p++;
    size_t klen = strlen(key);
    while (*p) {
        p = skip_ws(p);
        if (*p == '}') return NULL;
        if (*p == ',') { p++; continue; }
        if (*p != '"') return NULL;
        const char *ks = ++p;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p += 2;
            else p++;
        }
        size_t kl = (size_t)(p - ks);
        if (*p != '"') return NULL;
        p = skip_ws(p + 1);
        if (*p != ':') return NULL;
        const char *val = skip_ws(p + 1);
        if (kl == klen && memcmp(ks, key, klen) == 0) return val;
        p = skip_val(val);
    }
    return NULL;
}

static bool parse_long(const char *p, long *out) {
    if (!p) return false;
    p = skip_ws(p);
    if (*p != '-' && (*p < '0' || *p > '9')) return false;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return false;
    if (out) *out = v;
    return true;
}

static bool parse_bool(const char *p, bool *out) {
    if (!p) return false;
    p = skip_ws(p);
    if (strncmp(p, "true", 4) == 0)  { if (out) *out = true;  return true; }
    if (strncmp(p, "false", 5) == 0) { if (out) *out = false; return true; }
    return false;
}

/* ---- Per-Pipe Subscription Management ---- */

void pipe_sub_reset(pipe_sub_t *s) {
    if (!s) return;
    memset(s, 0, sizeof *s);
}

static void rule_set(pipe_sub_t *s, uint32_t mod_hash, uint8_t ev_mask, bool add, bool remove) {
    if (!s || !mod_hash) return;
    int match = -1, free_i = -1;
    for (int i = 0; i < (int)PIPE_SUB_MOD_MAX; i++) {
        if (s->rule_hash[i] == mod_hash) { match = i; break; }
        if (s->rule_hash[i] == 0u && free_i < 0) free_i = i;
    }
    if (remove) {
        if (match >= 0) {
            s->rule_ev[match] = (uint8_t)(s->rule_ev[match] & (uint8_t)~ev_mask);
            if (s->rule_ev[match] == 0u) s->rule_hash[match] = 0u;
        }
        return;
    }
    if (ev_mask == 0u) {
        if (match >= 0 && !add) {
            s->rule_hash[match] = 0u;
            s->rule_ev[match] = 0u;
        }
        return;
    }
    int idx = (match >= 0) ? match : free_i;
    if (idx < 0) return;
    s->rule_hash[idx] = mod_hash;
    s->rule_ev[idx] = add ? (uint8_t)(s->rule_ev[idx] | ev_mask) : ev_mask;
}

void pipe_sub_rebind(pipe_sub_t *s) {
    if (!s) return;
    s->mod_mask = 0u;
    memset(s->mod_ev_mask, 0, sizeof s->mod_ev_mask);
    for (int slot = 0; slot < (int)PIPE_PEX_SLOTS; slot++) {
        if (!s_cat[slot].used) continue;
        uint32_t h = s_cat[slot].name_hash;
        for (int r = 0; r < (int)PIPE_SUB_MOD_MAX; r++) {
            if (s->rule_hash[r] == h && s->rule_ev[r] != 0u) {
                s->mod_mask |= (uint16_t)(1u << slot);
                s->mod_ev_mask[slot] = s->rule_ev[r];
                break;
            }
        }
    }
}

static uint8_t parse_mod_ev_list(int slot, const char *val) {
    val = skip_ws(val);
    if (!val) return 0u;
    if (*val == '"') {
        const char *s = val + 1;
        const char *e = strchr(s, '"');
        if (!e) return 0u;
        size_t len = (size_t)(e - s);
        if ((len == 1 && s[0] == '*') || (len == 3 && memcmp(s, "all", 3) == 0)) return 0xFFu;
        if (len == 4 && memcmp(s, "none", 4) == 0) return 0u;
        if (slot >= 0) {
            for (int i = 0; i < (int)PIPE_PEX_EV_MAX; i++) {
                if (s_cat[slot].evs[i].used &&
                    strlen(s_cat[slot].evs[i].topic) == len &&
                    memcmp(s_cat[slot].evs[i].topic, s, len) == 0) {
                    return (uint8_t)(1u << i);
                }
            }
        }
        return 0u;
    }
    if (strncmp(val, "true", 4) == 0) return 0xFFu;
    if (strncmp(val, "false", 5) == 0) return 0u;
    long bits = 0;
    if (parse_long(val, &bits)) return (uint8_t)((uint32_t)bits & 0xFFu);
    if (*val != '[') return 0u;
    uint8_t mask = 0u;
    const char *p = val + 1;
    while (*p && *p != ']') {
        p = skip_ws(p);
        if (*p == ']') break;
        if (*p == ',') { p++; continue; }
        if (*p == '"') {
            const char *s = ++p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p += 2;
                else p++;
            }
            size_t len = (size_t)(p - s);
            if (*p == '"') p++;
            if ((len == 1 && s[0] == '*') || (len == 3 && memcmp(s, "all", 3) == 0)) {
                mask = 0xFFu;
            } else if (slot >= 0) {
                for (int i = 0; i < (int)PIPE_PEX_EV_MAX; i++) {
                    if (s_cat[slot].evs[i].used &&
                        strlen(s_cat[slot].evs[i].topic) == len &&
                        memcmp(s_cat[slot].evs[i].topic, s, len) == 0) {
                        mask |= (uint8_t)(1u << i);
                        break;
                    }
                }
            } else {
                /* Module not yet loaded; allow wildcard bitmask so reload activates it. */
                mask = 0xFFu;
            }
        } else {
            long id = -1;
            if (parse_long(p, &id) && id >= 0 && id < (long)PIPE_PEX_EV_MAX) {
                mask |= (uint8_t)(1u << id);
            }
            p = skip_val(p);
        }
    }
    return mask;
}

bool pipe_sub_apply_json(pipe_sub_t *s, const char *params, bool is_unsub) {
    if (!s) return false;
    if (!params) params = "{}";

    bool mode_add = false;
    bool mode_remove = is_unsub;
    const char *mp = obj_find(params, "mode");
    if (mp && *mp == '"') {
        if (strncmp(mp + 1, "add\"", 4) == 0)         { mode_add = true;  mode_remove = false; }
        else if (strncmp(mp + 1, "remove\"", 7) == 0) { mode_add = false; mode_remove = true;  }
        else if (strncmp(mp + 1, "replace\"", 8) == 0){ mode_add = false; mode_remove = false; }
    }
    bool bval = false;
    if (!is_unsub && parse_bool(obj_find(params, "add"), &bval) && bval) {
        mode_add = true;
    }
    if (!is_unsub && parse_bool(obj_find(params, "replace"), &bval) && bval) {
        mode_add = false;
        mode_remove = false;
    }

    if (is_unsub && parse_bool(obj_find(params, "all"), &bval) && bval) {
        pipe_sub_reset(s);
        return true;
    }

    /* Rate limit (`min_interval_ms` or compact `ms`) and optional burst (`burst` or `b`, 1..8) */
    long iv = 0;
    bool has_ms = parse_long(obj_find(params, "min_interval_ms"), &iv) ||
                  parse_long(obj_find(params, "ms"), &iv);
    if (has_ms) {
        if (iv < 0) iv = 0;
        if (iv > 60000) iv = 60000;
        s->min_interval_ms = (uint16_t)iv;
    }
    long bv = 0;
    bool has_burst = parse_long(obj_find(params, "burst"), &bv) ||
                     parse_long(obj_find(params, "b"), &bv);
    if (has_burst) {
        if (bv < 1) bv = 1;
        if (bv > 8) bv = 8;
        s->burst_max = (uint8_t)bv;
    }

    /* Core domain mask: `core` (array), `topics` (legacy array), `mask` / `cm` (int) */
    bool has_core = false;
    uint16_t core_req = 0u;
    long num_mask = 0;
    if (parse_long(obj_find(params, "mask"), &num_mask) ||
        parse_long(obj_find(params, "cm"), &num_mask)) {
        core_req |= (uint16_t)((uint32_t)num_mask & TOPIC_MASK_ALL);
        has_core = true;
    }
    const char *core_arr = obj_find(params, "core");
    if (!core_arr) core_arr = obj_find(params, "topics");
    if (core_arr && *core_arr == '[') {
        const char *end = skip_val(core_arr);
        if (!end || end <= core_arr) return false;
        core_req |= (uint16_t)(topic_mask_parse_array(core_arr, (size_t)(end - core_arr)) & TOPIC_MASK_ALL);
        has_core = true;
    }

    /* PEX module map: `pex` (object) or compact `pm` (array of [slot, ev_mask]) */
    const char *pex_obj = obj_find(params, "pex");
    const char *pm_arr  = obj_find(params, "pm");
    bool has_pex = (pex_obj && *pex_obj == '{') || (pm_arr && *pm_arr == '[');

    if (mode_remove) {
        if (!has_core && !has_pex) return false;
        if (has_core) s->core_mask = (uint16_t)(s->core_mask & (uint16_t)~core_req & TOPIC_MASK_ALL);
    } else {
        if (has_core) {
            s->core_mask = mode_add
                ? (uint16_t)((s->core_mask | core_req) & TOPIC_MASK_ALL)
                : (uint16_t)(core_req & TOPIC_MASK_ALL);
        }
        if (has_pex && !mode_add) {
            memset(s->rule_hash, 0, sizeof s->rule_hash);
            memset(s->rule_ev, 0, sizeof s->rule_ev);
        }
    }

    if (pex_obj && *pex_obj == '{') {
        const char *p = pex_obj + 1;
        while (*p) {
            p = skip_ws(p);
            if (*p == '}') break;
            if (*p == ',') { p++; continue; }
            if (*p != '"') break;
            const char *ms = ++p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p += 2;
                else p++;
            }
            size_t mlen = (size_t)(p - ms);
            if (*p != '"') break;
            p = skip_ws(p + 1);
            if (*p != ':') break;
            const char *val = skip_ws(p + 1);
            int slot = pipe_catalog_find_mod(ms, mlen);
            uint32_t mhash = pipe_name_hash(ms, mlen);
            uint8_t ev_mask = parse_mod_ev_list(slot, val);
            rule_set(s, mhash, ev_mask, mode_add, mode_remove);
            p = skip_val(val);
        }
    }

    if (pm_arr && *pm_arr == '[') {
        const char *p = pm_arr + 1;
        while (*p) {
            p = skip_ws(p);
            if (*p == ']') break;
            if (*p == ',') { p++; continue; }
            if (*p == '[') {
                p = skip_ws(p + 1);
                long slot = -1, evm = 0xFF;
                if (parse_long(p, &slot)) {
                    p = skip_val(p);
                    p = skip_ws(p);
                    if (*p == ',') {
                        p = skip_ws(p + 1);
                        (void)parse_long(p, &evm);
                    }
                    if (slot >= 0 && slot < (long)PIPE_PEX_SLOTS && s_cat[slot].used) {
                        rule_set(s, s_cat[slot].name_hash,
                                 (uint8_t)((uint32_t)evm & 0xFFu), mode_add, mode_remove);
                    }
                }
                while (*p && *p != ']') p++;
                if (*p == ']') p++;
            } else {
                p = skip_val(p);
            }
        }
    }

    pipe_sub_rebind(s);
    return true;
}

void pipe_sub_merge(pipe_sub_t *dst, const pipe_sub_t *src) {
    if (!dst || !src) return;
    dst->core_mask = (uint16_t)((dst->core_mask | src->core_mask) & TOPIC_MASK_ALL);
    for (int i = 0; i < (int)PIPE_SUB_MOD_MAX; i++) {
        if (src->rule_hash[i] && src->rule_ev[i]) {
            rule_set(dst, src->rule_hash[i], src->rule_ev[i], true, false);
        }
    }
    pipe_sub_rebind(dst);
}

bool pipe_sub_equal(const pipe_sub_t *a, const pipe_sub_t *b) {
    if (!a || !b) return false;
    uint8_t ba = (a->burst_max >= 1u) ? a->burst_max : 1u;
    uint8_t bb = (b->burst_max >= 1u) ? b->burst_max : 1u;
    if (a->core_mask != b->core_mask || a->mod_mask != b->mod_mask ||
        a->min_interval_ms != b->min_interval_ms || ba != bb) {
        return false;
    }
    if (memcmp(a->mod_ev_mask, b->mod_ev_mask, sizeof a->mod_ev_mask) != 0) return false;
    return true;
}

bool pipe_sub_is_empty(const pipe_sub_t *s) {
    if (!s) return true;
    if (s->core_mask != 0u || s->mod_mask != 0u) return false;
    for (int i = 0; i < (int)PIPE_SUB_MOD_MAX; i++) {
        if (s->rule_hash[i] && s->rule_ev[i]) return false;
    }
    return true;
}

static bool rate_gate_allow(pipe_sub_t *s, pipe_rate_t rate, uint32_t now_ms) {
    if (!rate_is_throttlable(rate) || s->min_interval_ms == 0u) return true;
    uint8_t bmax = (s->burst_max >= 1u) ? s->burst_max : 1u;
    if (!s->has_throttled_tx ||
        (uint32_t)(now_ms - s->last_throttled_ms) >= (uint32_t)s->min_interval_ms) {
        s->last_throttled_ms = now_ms;
        s->has_throttled_tx = 1u;
        s->burst_used = 1u;
        return true;
    }
    if (s->burst_used < bmax) {
        s->burst_used++;
        return true;
    }
    return false;
}

bool pipe_sub_allows_core(pipe_sub_t *s, uint16_t core_bit, pipe_rate_t rate, uint32_t now_ms) {
    if (!s || !core_bit) return false;
    if ((s->core_mask & core_bit) == 0u) return false;
    return rate_gate_allow(s, rate, now_ms);
}

bool pipe_sub_wants_pex(const pipe_sub_t *s, int slot, int ev_id) {
    if (!s || slot < 0 || slot >= (int)PIPE_PEX_SLOTS) return false;
    if ((s->mod_mask & (uint16_t)(1u << slot)) == 0u) return false;
    uint8_t evm = s->mod_ev_mask[slot];
    if (evm == 0u) return false;
    if (ev_id < 0 || ev_id >= (int)PIPE_PEX_EV_MAX) return evm == 0xFFu;
    return (evm & (uint8_t)(1u << ev_id)) != 0u;
}

bool pipe_sub_allows_pex(pipe_sub_t *s, int slot, int ev_id, pipe_rate_t rate, uint32_t now_ms) {
    if (!pipe_sub_wants_pex(s, slot, ev_id)) return false;
    return rate_gate_allow(s, rate, now_ms);
}

size_t pipe_sub_format_json(const pipe_sub_t *s, char *dst, size_t cap) {
    if (!s || !dst || cap < 32u) return 0;
    char core_arr[200];
    topic_mask_format_json(s->core_mask, core_arr, sizeof core_arr);
    uint8_t bmax = (s->burst_max >= 1u) ? s->burst_max : 1u;
    size_t n = (size_t)snprintf(
        dst, cap,
        "{\"proto\":2,\"rev\":%lu,\"mask\":%u,\"topics\":%s,\"core\":%s,\"min_interval_ms\":%u,\"burst\":%u,\"pex\":{",
        (unsigned long)s_rev, (unsigned)s->core_mask, core_arr, core_arr,
        (unsigned)s->min_interval_ms, (unsigned)bmax);
    bool first_m = true;
    for (int slot = 0; slot < (int)PIPE_PEX_SLOTS && n + 40u < cap; slot++) {
        if (!s_cat[slot].used || !(s->mod_mask & (uint16_t)(1u << slot))) continue;
        uint8_t evm = s->mod_ev_mask[slot];
        if (!evm) continue;
        if (evm == 0xFFu) {
            n += (size_t)snprintf(dst + n, cap - n, "%s\"%s\":\"*\"",
                                  first_m ? "" : ",", s_cat[slot].name);
        } else {
            n += (size_t)snprintf(dst + n, cap - n, "%s\"%s\":[",
                                  first_m ? "" : ",", s_cat[slot].name);
            bool first_e = true;
            for (int e = 0; e < (int)PIPE_PEX_EV_MAX && n + 48u < cap; e++) {
                if ((evm & (uint8_t)(1u << e)) && s_cat[slot].evs[e].used) {
                    n += (size_t)snprintf(dst + n, cap - n, "%s\"%s\"",
                                          first_e ? "" : ",", s_cat[slot].evs[e].topic);
                    first_e = false;
                }
            }
            n += (size_t)snprintf(dst + n, cap - n, "]");
        }
        first_m = false;
    }
    n += (size_t)snprintf(dst + n, cap - n, "}}");
    return n < cap ? n : cap - 1u;
}

bool pipe_json_extract_evt(const char *json, size_t len, const char **topic_out, size_t *topic_len_out) {
    if (!json || len < 10) return false;
    size_t scan = len < 160u ? len : 160u;
    for (size_t i = 0; i + 7u < scan; i++) {
        if (json[i] == '"' && memcmp(json + i, "\"evt\"", 5) == 0) {
            size_t j = i + 5u;
            while (j < len && (json[j] == ' ' || json[j] == '\t' || json[j] == ':')) j++;
            if (j < len && json[j] == '"') {
                size_t start = ++j;
                while (j < len && json[j] != '"' && json[j] != '\\') j++;
                if (j > start && j < len && json[j] == '"') {
                    if (topic_out)     *topic_out     = json + start;
                    if (topic_len_out) *topic_len_out = j - start;
                    return true;
                }
            }
        }
    }
    return false;
}

bool pipe_json_extract_rid(const char *json, size_t len, long *rid_out) {
    if (!json || len < 10) return false;
    size_t scan = len < 160u ? len : 160u;
    for (size_t i = 0; i + 6u < scan; i++) {
        if (json[i] == '"' && memcmp(json + i, "\"rid\"", 5) == 0) {
            size_t j = i + 5u;
            while (j < len && (json[j] == ' ' || json[j] == '\t' || json[j] == ':')) j++;
            if (j < len && (json[j] == '-' || (json[j] >= '0' && json[j] <= '9'))) {
                char *end = NULL;
                long v = strtol(json + j, &end, 10);
                if (end != json + j) {
                    if (rid_out) *rid_out = v;
                    return true;
                }
            }
        }
    }
    return false;
}

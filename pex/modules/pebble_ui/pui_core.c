#include "pui_core.h"

#if defined(PEX_TARGET_h3) || defined(PEX_TARGET_m33) || defined(PEX_TARGET_c5) || \
    defined(PEX_TARGET_c6) || defined(PEX_TARGET_m0p)
#include "pex.h"
#define snprintf pex_snprintf
#else
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void *pui_host_alloc(size_t sz, void *ctx) { (void)ctx; return malloc(sz); }
static void  pui_host_free(void *p, void *ctx)    { (void)ctx; free(p); }
#endif

static char s_fmt_buf[PUI_SCHEMA_MAX + PUI_VALS_MAX + 96];

static inline const char *pui_s(const char *p) { return p ? p : ""; }
static inline const char *pui_vals_s(const char *p) { return (p && p[0]) ? p : "{}"; }

static int pui_str_set(pui_core_t *st, char **buf, uint16_t *cap,
                       const char *src, size_t max_buf) {
    if (!buf || !cap || max_buf == 0u) return -1;
    size_t n = src ? strlen(src) : 0u;
    if (n >= max_buf) n = max_buf - 1u;
    if (n == 0u) {
        if (*buf) (*buf)[0] = '\0';
        return 0;
    }
    if (n + 1u > (size_t)*cap) {
        size_t new_cap = (n + 1u + 63u) & ~(size_t)63u;
        if (new_cap > max_buf) new_cap = max_buf;
        if (!st || !st->alloc_fn) return -2;
        char *nb = (char *)st->alloc_fn(new_cap, st->alloc_ctx);
        if (!nb) return -2;
        memcpy(nb, src, n);
        nb[n] = '\0';
        if (*buf && st->free_fn) st->free_fn(*buf, st->alloc_ctx);
        *buf = nb;
        *cap = (uint16_t)new_cap;
        return 0;
    }
    memcpy(*buf, src, n);
    (*buf)[n] = '\0';
    return 0;
}

static int pui_vals_set(pui_core_t *st, char **buf, uint16_t *cap,
                        const char *src, size_t max_buf) {
    if (!src || !src[0] || (src[0] == '{' && src[1] == '}' && src[2] == '\0')) {
        return pui_str_set(st, buf, cap, "", max_buf);
    }
    return pui_str_set(st, buf, cap, src, max_buf);
}

static void pui_screen_free_bufs(pui_core_t *st, pui_screen_t *sc) {
    if (!st || !sc) return;
    if (sc->schema && st->free_fn) st->free_fn(sc->schema, st->alloc_ctx);
    if (sc->vals && st->free_fn) st->free_fn(sc->vals, st->alloc_ctx);
    sc->schema = NULL;
    sc->schema_cap = 0u;
    sc->vals = NULL;
    sc->vals_cap = 0u;
}

static void pui_widget_free_bufs(pui_core_t *st, pui_widget_t *w) {
    if (!st || !w) return;
    if (w->schema && st->free_fn) st->free_fn(w->schema, st->alloc_ctx);
    if (w->vals && st->free_fn) st->free_fn(w->vals, st->alloc_ctx);
    w->schema = NULL;
    w->schema_cap = 0u;
    w->vals = NULL;
    w->vals_cap = 0u;
}

static bool pui_is_digit(char c) { return c >= '0' && c <= '9'; }

static uint32_t pui_parse_u32(const char *s, const char **end_out) {
    uint32_t v = 0u;
    const char *p = s;
    while (p && pui_is_digit(*p)) {
        v = v * 10u + (uint32_t)(*p - '0');
        p++;
    }
    if (end_out) *end_out = p;
    return v;
}

static int32_t pui_parse_i32(const char *s, const char **end_out) {
    bool neg = false;
    const char *p = s;
    if (p && *p == '-') { neg = true; p++; }
    uint32_t mag = pui_parse_u32(p, end_out);
    return neg ? -(int32_t)mag : (int32_t)mag;
}

/* ---- Tiny freestanding JSON + base64 + FNV-1a helpers ---- */

uint32_t pui_fnv1a(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h >= 256u ? h : (h + 256u); /* reserve 0..255 for none / built-in IDs */
}

static const char B64_TAB[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t pui_b64_encode(const uint8_t *in, size_t len, char *out, size_t cap) {
    if (!out || cap == 0u) return 0u;
    size_t o = 0;
    for (size_t i = 0; i < len && o + 4u < cap; i += 3u) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1u < len) v |= ((uint32_t)in[i + 1u]) << 8;
        if (i + 2u < len) v |= (uint32_t)in[i + 2u];
        out[o++] = B64_TAB[(v >> 18) & 63u];
        out[o++] = B64_TAB[(v >> 12) & 63u];
        out[o++] = (i + 1u < len) ? B64_TAB[(v >> 6) & 63u] : '=';
        out[o++] = (i + 2u < len) ? B64_TAB[v & 63u] : '=';
    }
    out[o] = '\0';
    return o;
}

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
        return *p == '"' ? p + 1 : p;
    }
    if (*p == '{' || *p == '[') {
        char open = *p, close = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (*p && depth > 0) {
            if (*p == '"') { p = skip_val(p); continue; }
            if (*p == open) depth++;
            else if (*p == close) depth--;
            p++;
        }
        return p;
    }
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

static const char *json_find_key(const char *json, const char *key) {
    if (!json || !key) return NULL;
    const char *p = skip_ws(json);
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
        size_t len = (size_t)(p - ks);
        if (*p != '"') return NULL;
        p = skip_ws(p + 1);
        if (*p != ':') return NULL;
        const char *val = skip_ws(p + 1);
        if (len == klen && memcmp(ks, key, klen) == 0) return val;
        p = skip_val(val);
    }
    return NULL;
}

static bool json_get_str(const char *json, const char *key, char *out, size_t cap) {
    if (!out || cap == 0u) return false;
    out[0] = '\0';
    const char *v = json_find_key(json, key);
    if (!v || *v != '"') return false;
    v++;
    size_t o = 0;
    while (*v && *v != '"') {
        char ch = *v++;
        if (ch == '\\' && *v) {
            char esc = *v++;
            if (esc == 'n') ch = '\n';
            else if (esc == 'r') ch = '\r';
            else if (esc == 't') ch = '\t';
            else ch = esc;
        }
        if (o + 1u < cap) out[o++] = ch;
    }
    out[o] = '\0';
    return true;
}

static bool json_get_u32(const char *json, const char *key, uint32_t *out) {
    const char *v = json_find_key(json, key);
    if (!v || !pui_is_digit(*v)) return false;
    const char *end = NULL;
    uint32_t val = pui_parse_u32(v, &end);
    if (end == v) return false;
    if (out) *out = val;
    return true;
}

static bool json_get_i32(const char *json, const char *key, int32_t *out) {
    const char *v = json_find_key(json, key);
    if (!v || (!pui_is_digit(*v) && *v != '-')) return false;
    const char *end = NULL;
    int32_t val = pui_parse_i32(v, &end);
    if (end == v) return false;
    if (out) *out = val;
    return true;
}

static bool json_get_bool(const char *json, const char *key, bool *out) {
    const char *v = json_find_key(json, key);
    if (!v) return false;
    if (strncmp(v, "true", 4) == 0)  { if (out) *out = true;  return true; }
    if (strncmp(v, "false", 5) == 0) { if (out) *out = false; return true; }
    if (*v == '1') { if (out) *out = true;  return true; }
    if (*v == '0') { if (out) *out = false; return true; }
    return false;
}

static bool json_get_raw(const char *json, const char *key, char *out, size_t cap) {
    if (!out || cap == 0u) return false;
    out[0] = '\0';
    const char *v = json_find_key(json, key);
    if (!v) return false;
    const char *e = skip_val(v);
    size_t n = (size_t)(e - v);
    if (n == 0u || n >= cap) return false;
    memcpy(out, v, n);
    out[n] = '\0';
    return true;
}

static size_t append_s(char *dst, size_t cap, size_t off, const char *s) {
    if (!dst || !s || cap == 0u) return off;
    while (*s && off + 1u < cap) dst[off++] = *s++;
    dst[off] = '\0';
    return off;
}

static size_t append_jstr(char *dst, size_t cap, size_t off, const char *s) {
    off = append_s(dst, cap, off, "\"");
    if (s) {
        for (; *s && off + 3u < cap; s++) {
            unsigned char c = (unsigned char)*s;
            if (c == '"' || c == '\\') { dst[off++] = '\\'; dst[off++] = (char)c; }
            else if (c == '\n') { dst[off++] = '\\'; dst[off++] = 'n'; }
            else if (c == '\r') { dst[off++] = '\\'; dst[off++] = 'r'; }
            else if (c == '\t') { dst[off++] = '\\'; dst[off++] = 't'; }
            else if (c < 0x20u) { dst[off++] = ' '; }
            else { dst[off++] = (char)c; }
        }
    }
    return append_s(dst, cap, off, "\"");
}

/* ---- Built-in 24x24 1-bit icons (MSB-first rows, 3 bytes/row) ---- */

/* 24x24 pulse-graph icon */
static const uint8_t K_ICON_PULSE_24X24[72] = {
    0x00,0x00,0x00, 0x3F,0xFF,0xFC, 0x40,0x00,0x02, 0x40,0x00,0x02,
    0x40,0x08,0x02, 0x40,0x1C,0x02, 0x40,0x1C,0x02, 0x40,0x36,0x02,
    0x40,0x22,0x02, 0x40,0x63,0x02, 0x43,0xC1,0xC2, 0x5E,0x41,0x3A,
    0x40,0x80,0x82, 0x40,0x80,0x82, 0x40,0x00,0x02, 0x49,0x24,0x92,
    0x40,0x00,0x02, 0x45,0x55,0x52, 0x4A,0xAA,0xAA, 0x45,0x55,0x52,
    0x40,0x00,0x02, 0x3F,0xFF,0xFC, 0x00,0x00,0x00, 0x00,0x00,0x00,
};

/* 24x24 BTGW radio-node icon */
static const uint8_t K_ICON_RADIO_24X24[72] = {
    0x00,0x00,0x00, 0x03,0xC0,0x00, 0x0C,0x30,0x00, 0x10,0x08,0x00,
    0x23,0xC4,0x00, 0x24,0x24,0x00, 0x48,0x12,0x00, 0x49,0x92,0x00,
    0x49,0x92,0x00, 0x48,0x12,0x00, 0x24,0x24,0x00, 0x23,0xC4,0x00,
    0x10,0x08,0x00, 0x0C,0x30,0x00, 0x03,0xC0,0x00, 0x00,0x00,0x00,
    0x00,0x7E,0x00, 0x00,0xFF,0x00, 0x01,0x81,0x80, 0x01,0x81,0x80,
    0x00,0xFF,0x00, 0x00,0x7E,0x00, 0x00,0x00,0x00, 0x00,0x00,0x00,
};

/* ---- Core store helpers ---- */

uint32_t pui_core_reg_icon_b64(pui_core_t *st, uint8_t w, uint8_t h_px, const char *b64) {
    if (!st || !b64 || !b64[0] || w == 0u || h_px == 0u) return 0u;
    size_t blen = strlen(b64);
    if (blen >= PUI_ICON_B64_MAX) return 0u;
    uint32_t h = pui_fnv1a(b64, blen);
    int free_i = -1;
    for (int i = 0; i < (int)PUI_MAX_ICONS; i++) {
        if (st->icons[i].used && st->icons[i].hash == h) return h;
        if (!st->icons[i].used && free_i < 0) free_i = i;
    }
    if (free_i < 0) free_i = (int)(PUI_MAX_ICONS - 1u);
    st->icons[free_i].used = true;
    st->icons[free_i].hash = h;
    st->icons[free_i].w = w;
    st->icons[free_i].h_px = h_px;
    memcpy(st->icons[free_i].b64, b64, blen + 1u);
    return h;
}

uint32_t pui_core_reg_icon_raw(pui_core_t *st, const uint8_t raw[PUI_ICON_RAW_BYTES]) {
    if (!st || !raw) return 0u;
    char b64[PUI_ICON_B64_MAX];
    pui_b64_encode(raw, PUI_ICON_RAW_BYTES, b64, sizeof b64);
    return pui_core_reg_icon_b64(st, 24u, 24u, b64);
}

static pui_mount_t *find_mount(pui_core_t *st, const char *id) {
    for (size_t i = 0; i < PUI_MAX_MOUNTS; i++) {
        if (st->mounts[i].used && strcmp(st->mounts[i].id, id) == 0) return &st->mounts[i];
    }
    return NULL;
}

static pui_screen_t *find_screen(pui_core_t *st, const char *path) {
    if (!st || !st->screens || !path) return NULL;
    for (size_t i = 0; i < st->max_screens; i++) {
        if (st->screens[i].used && strcmp(st->screens[i].path, path) == 0) return &st->screens[i];
    }
    return NULL;
}

static pui_widget_t *find_widget(pui_core_t *st, const char *mod, const char *wid) {
    if (!st || !st->widgets || !mod || !wid) return NULL;
    for (size_t i = 0; i < st->max_widgets; i++) {
        if (st->widgets[i].used &&
            strcmp(st->widgets[i].mod, mod) == 0 &&
            strcmp(st->widgets[i].wid, wid) == 0) {
            return &st->widgets[i];
        }
    }
    return NULL;
}

static uint8_t count_device_widgets(const pui_core_t *st) {
    if (!st || !st->widgets) return 0u;
    uint8_t n = 0u;
    for (size_t i = 0; i < st->max_widgets; i++) {
        if (st->widgets[i].used && strcmp(st->widgets[i].mod, "sys") != 0) n++;
    }
    return n;
}

static void sync_auto_deck(pui_core_t *st) {
    if (!st || st->deck_custom) return;
    uint8_t n = 0u;
    for (size_t i = 0; st->widgets && i < st->max_widgets && n < PUI_MAX_DECK; i++) {
        const pui_widget_t *w = &st->widgets[i];
        if (!w->used) continue;
        if (strcmp(w->mod, "sys") == 0) continue;
        snprintf(st->deck[n].mod, sizeof st->deck[n].mod, "%s", w->mod);
        snprintf(st->deck[n].wid, sizeof st->deck[n].wid, "%s", w->wid);
        n++;
    }
    if (n == 0u) {
        pui_widget_t *sw = find_widget(st, "sys", "status");
        if (sw) {
            snprintf(st->deck[0].mod, sizeof st->deck[0].mod, "sys");
            snprintf(st->deck[0].wid, sizeof st->deck[0].wid, "status");
            n = 1u;
        }
    }
    st->deck_len = n;
}

static void emit_tree_changed(pui_core_t *st) {
    st->tree_rev++;
    if (st->emit) {
        char buf[64];
        snprintf(buf, sizeof buf, "{\"rev\":%lu}", (unsigned long)st->tree_rev);
        st->emit("pui.tree", buf, st->cb_ctx);
    }
}

int pui_core_mount(pui_core_t *st, const char *id, const char *title,
                   const char *sub, uint32_t icon, const char *path,
                   const char *badge, uint8_t badge_col) {
    if (!st || !id || !id[0] || !title || !title[0]) return -1;
    pui_mount_t *m = find_mount(st, id);
    if (!m) {
        for (size_t i = 0; i < PUI_MAX_MOUNTS; i++) {
            if (!st->mounts[i].used) { m = &st->mounts[i]; break; }
        }
    }
    if (!m) return -2;
    memset(m, 0, sizeof *m);
    m->used = true;
    snprintf(m->id, sizeof m->id, "%s", id);
    snprintf(m->title, sizeof m->title, "%s", title);
    if (sub) snprintf(m->sub, sizeof m->sub, "%s", sub);
    if (badge) snprintf(m->badge, sizeof m->badge, "%s", badge);
    m->badge_col = badge_col;
    m->icon = icon;
    if (path && path[0]) snprintf(m->path, sizeof m->path, "%s", path);
    else snprintf(m->path, sizeof m->path, "/%s", id);
    emit_tree_changed(st);
    return 0;
}

int pui_core_unmount(pui_core_t *st, const char *id) {
    if (!st || !id || !id[0]) return -1;
    pui_mount_t *m = find_mount(st, id);
    if (!m) return -11;
    m->used = false;
    /* Also release widgets belonging to this module */
    for (size_t i = 0; st->widgets && i < st->max_widgets; i++) {
        if (st->widgets[i].used && strcmp(st->widgets[i].mod, id) == 0) {
            pui_widget_free_bufs(st, &st->widgets[i]);
            st->widgets[i].used = false;
        }
    }
    sync_auto_deck(st);
    emit_tree_changed(st);
    return 0;
}

int pui_core_set_screen(pui_core_t *st, const char *path, const char *schema_json,
                        const char *vals_json) {
    if (!st || !st->screens || !path || !path[0] || !schema_json || !schema_json[0]) return -1;
    pui_screen_t *sc = find_screen(st, path);
    bool is_new = (sc == NULL);
    if (!sc) {
        for (size_t i = 0; i < st->max_screens; i++) {
            if (!st->screens[i].used) { sc = &st->screens[i]; break; }
        }
    }
    if (!sc) return -2;
    if (pui_str_set(st, &sc->schema, &sc->schema_cap, schema_json, PUI_SCHEMA_MAX) < 0) {
        if (is_new) pui_screen_free_bufs(st, sc);
        return -2;
    }
    if (pui_vals_set(st, &sc->vals, &sc->vals_cap, vals_json, PUI_VALS_MAX) < 0) {
        if (is_new) pui_screen_free_bufs(st, sc);
        return -2;
    }
    sc->used = true;
    snprintf(sc->path, sizeof sc->path, "%s", path);
    const char *s = pui_s(sc->schema);
    sc->hash = pui_fnv1a(s, strlen(s));
    sc->last_patch_hash = 0u;
    return 0;
}

int pui_core_remove_screen(pui_core_t *st, const char *path) {
    if (!st || !path || !path[0]) return -1;
    pui_screen_t *sc = find_screen(st, path);
    if (!sc) return -11;
    pui_screen_free_bufs(st, sc);
    sc->used = false;
    if (strcmp(st->active_path, path) == 0) {
        st->active_path[0] = '\0';
    }
    return 0;
}

int pui_core_set_widget(pui_core_t *st, const char *mod, const char *wid,
                        const char *title, const char *size, uint32_t icon,
                        const char *target, const char *schema_json,
                        const char *vals_json) {
    if (!st || !st->widgets || !mod || !mod[0] || !wid || !wid[0] || !schema_json) return -1;
    pui_widget_t *w = find_widget(st, mod, wid);
    bool is_new = (w == NULL);
    if (!w) {
        for (size_t i = 0; i < st->max_widgets; i++) {
            if (!st->widgets[i].used) { w = &st->widgets[i]; break; }
        }
    }
    if (!w) return -2;
    if (pui_str_set(st, &w->schema, &w->schema_cap, schema_json, PUI_W_SCHEMA_MAX) < 0) {
        if (is_new) pui_widget_free_bufs(st, w);
        return -2;
    }
    if (pui_vals_set(st, &w->vals, &w->vals_cap, vals_json, PUI_W_VALS_MAX) < 0) {
        if (is_new) pui_widget_free_bufs(st, w);
        return -2;
    }
    w->used = true;
    snprintf(w->mod, sizeof w->mod, "%s", mod);
    snprintf(w->wid, sizeof w->wid, "%s", wid);
    snprintf(w->title, sizeof w->title, "%s", title ? title : wid);
    snprintf(w->size, sizeof w->size, "%s", (size && size[0]) ? size : "compact");
    w->icon = icon;
    if (target && target[0]) snprintf(w->target, sizeof w->target, "%s", target);
    else snprintf(w->target, sizeof w->target, "/%s", mod);
    const char *ws = pui_s(w->schema);
    w->hash = pui_fnv1a(ws, strlen(ws));
    w->last_patch_hash = 0u;
    if (is_new) {
        sync_auto_deck(st);
        emit_tree_changed(st);
    }
    return 0;
}

int pui_core_remove_widget(pui_core_t *st, const char *mod, const char *wid) {
    if (!st || !mod || !mod[0] || !wid || !wid[0]) return -1;
    pui_widget_t *w = find_widget(st, mod, wid);
    if (!w) return -11;
    pui_widget_free_bufs(st, w);
    w->used = false;
    sync_auto_deck(st);
    emit_tree_changed(st);
    return 0;
}

/* ---- Multi-USB-Meter Engine (up to PUI_MAX_METERS = 4) ---- */

static pui_meter_slot_t *meter_slot_ptr(pui_core_t *st, uint8_t slot) {
    return (st && st->meters && slot < st->max_meters) ? &st->meters[slot] : NULL;
}

static const pui_meter_slot_t *meter_slot_cptr(const pui_core_t *st, uint8_t slot) {
    return (st && st->meters && slot < st->max_meters) ? &st->meters[slot] : NULL;
}

static void fmt_meter_path(uint8_t slot, const char *suffix, char *out, size_t cap) {
    if (suffix && suffix[0]) {
        snprintf(out, cap, "/meter/m_%u%s", (unsigned)slot, suffix);
    } else {
        snprintf(out, cap, "/meter/m_%u", (unsigned)slot);
    }
}

static bool parse_meter_path(const char *path, uint8_t *slot_out, const char **sub_out) {
    if (!path || strncmp(path, "/meter/m_", 9) != 0) return false;
    char d = path[9];
    if (d < '0' || (unsigned)(d - '0') >= PUI_MAX_METERS) return false;
    if (path[10] != '\0' && path[10] != '/') return false;
    if (slot_out) *slot_out = (uint8_t)(d - '0');
    if (sub_out) *sub_out = &path[10];
    return true;
}

typedef struct {
    char        name[8];
    char        unit[4];
    uint8_t     dec;
    uint8_t     icon;
    int32_t     def_min;
    int32_t     def_max;
    int32_t     lim_min;
    int32_t     lim_max;
    int32_t     step;
    uint8_t     def_style;
    uint8_t     def_color;
} meter_ch_spec_t;

static const meter_ch_spec_t K_METER_CH[PUI_DEMO_CHANS] = {
    { "VBUS",  "V", 1u,  1u, 0, 280, 0,  500,  5, 2u, 240u },
    { "IBUS",  "A", 2u,  9u, 0, 500, 0, 1200, 10, 3u, 207u },
    { "CC1",   "V", 1u,  4u, 0,  50, 0,   60,  2, 1u, 204u },
    { "CC2",   "V", 1u,  4u, 0,  50, 0,   60,  2, 4u, 252u },
    { "Power", "W", 0u, 10u, 0, 100, 0,  240,  5, 7u, 244u },
};

static const int32_t K_METER_SHARED_DEF_MIN = 0;
static const int32_t K_METER_SHARED_DEF_MAX = 280;
static const int32_t K_METER_SHARED_LIM_MIN = 0;
static const int32_t K_METER_SHARED_LIM_MAX = 2400;
static const int32_t K_METER_SHARED_STEP    = 10;

static void meter_init_scales(pui_meter_slot_t *ms) {
    if (!ms) return;
    ms->sep_y = false;
    ms->y_min = K_METER_SHARED_DEF_MIN;
    ms->y_max = K_METER_SHARED_DEF_MAX;
    for (uint8_t c = 0u; c < PUI_DEMO_CHANS; c++) {
        ms->ch_ymin[c]  = K_METER_CH[c].def_min;
        ms->ch_ymax[c]  = K_METER_CH[c].def_max;
        ms->ch_style[c] = K_METER_CH[c].def_style;
        ms->ch_color[c] = K_METER_CH[c].def_color;
    }
}

static void fmt_fixed_val(int32_t val, uint8_t dec, const char *unit, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    const char *u = unit ? unit : "";
    bool neg = (val < 0);
    uint32_t mag = neg ? (uint32_t)(-(int64_t)val) : (uint32_t)val;
    if (dec == 1u) {
        snprintf(out, cap, "%s%lu.%lu%s", neg ? "-" : "",
                 (unsigned long)(mag / 10u), (unsigned long)(mag % 10u), u);
    } else if (dec == 2u) {
        snprintf(out, cap, "%s%lu.%02lu%s", neg ? "-" : "",
                 (unsigned long)(mag / 100u), (unsigned long)(mag % 100u), u);
    } else {
        snprintf(out, cap, "%s%lu%s", neg ? "-" : "", (unsigned long)mag, u);
    }
}

static const char *pui_style_name(uint8_t st) {
    switch (st) {
    case 2u: return "Solid 2px";
    case 3u: return "Dashed";
    case 4u: return "Dotted";
    case 5u: return "Dots";
    case 6u: return "Line+Dots";
    case 7u: return "Bars";
    case 8u: return "Step";
    default: return "Solid 1px";
    }
}

static void pui_color_name(uint8_t col, char *out, size_t cap) {
    const char *name = NULL;
    switch (col) {
    case 240u: name = "Red";     break;
    case 244u: name = "Orange";  break;
    case 252u: name = "Yellow";  break;
    case 204u: name = "Green";   break;
    case 207u: name = "Cyan";    break;
    case 199u: name = "Cobalt";  break;
    case 195u: name = "Blue";    break;
    case 231u: name = "Purple";  break;
    case 243u: name = "Magenta"; break;
    case 255u: name = "White";   break;
    case 234u: name = "Gray";    break;
    default: break;
    }
    if (name) snprintf(out, cap, "%s", name);
    else snprintf(out, cap, "#%02X", (unsigned)col);
}

static bool parse_meter_scale_sub(const char *sub, int8_t *ch_out) {
    if (!sub) return false;
    if (strcmp(sub, "/y") == 0) {
        if (ch_out) *ch_out = -1;
        return true;
    }
    if (sub[0] == '/' && sub[1] == 'y' &&
        sub[2] >= '0' && sub[2] < (char)('0' + PUI_DEMO_CHANS) && sub[3] == '\0') {
        if (ch_out) *ch_out = (int8_t)(sub[2] - '0');
        return true;
    }
    return false;
}

static bool is_meter_live_preview_sub(const char *sub) {
    if (!sub) return false;
    return (sub[0] == '\0' || strcmp(sub, "/opts") == 0 || parse_meter_scale_sub(sub, NULL));
}

/* True if active_path equals path OR is a child /opts, /y, or /y<d> submenu of path */
static bool is_screen_or_graph_sub_active(const char *active, const char *path) {
    if (!active || !path || !active[0] || !path[0]) return false;
    if (strcmp(active, path) == 0) return true;
    size_t plen = strlen(path);
    if (strncmp(active, path, plen) != 0 || active[plen] != '/') return false;
    const char *sub = active + plen;
    if (strcmp(sub, "/opts") == 0 || strcmp(sub, "/y") == 0) return true;
    if (sub[0] == '/' && sub[1] == 'y' && sub[2] >= '0' && sub[2] <= '9' && sub[3] == '\0') return true;
    return false;
}

uint8_t pui_core_quant_meter_ch(uint8_t ch, uint32_t val) {
    static const uint32_t k_max[PUI_DEMO_CHANS] = {
        28000u,  /* 0: VBUS 0..28V (mV) */
        5000u,   /* 1: IBUS 0..5A  (mA) */
        5000u,   /* 2: CC1  0..5V  (mV) */
        5000u,   /* 3: CC2  0..5V  (mV) */
        100000u  /* 4: PWR  0..100W (mW) */
    };
    if (ch >= PUI_DEMO_CHANS) return 0u;
    uint32_t q = (uint32_t)(((uint64_t)val * 255ull) / k_max[ch]);
    return (uint8_t)(q > 255u ? 255u : q);
}

uint8_t pui_core_quant_meter_slot_raw(const pui_meter_slot_t *ms, uint8_t ch, uint32_t raw_eng) {
    if (!ms || ch >= PUI_DEMO_CHANS) return pui_core_quant_meter_ch(ch, raw_eng);
    int64_t lo = 0, hi = 28000;
    if (!ms->sep_y) {
        /* Shared scale in 0.1 units -> 100 mV / 100 mA / 100 mW per 0.1 unit */
        lo = (int64_t)ms->y_min * 100ll;
        hi = (int64_t)ms->y_max * 100ll;
    } else if (ch == 1u) {
        /* IBUS dec=2 (0.01 A = 10 mA) */
        lo = (int64_t)ms->ch_ymin[ch] * 10ll;
        hi = (int64_t)ms->ch_ymax[ch] * 10ll;
    } else if (ch == 4u) {
        /* PWR dec=0 (1 W = 1000 mW) */
        lo = (int64_t)ms->ch_ymin[ch] * 1000ll;
        hi = (int64_t)ms->ch_ymax[ch] * 1000ll;
    } else {
        /* VBUS / CC1 / CC2 dec=1 (0.1 V = 100 mV) */
        lo = (int64_t)ms->ch_ymin[ch] * 100ll;
        hi = (int64_t)ms->ch_ymax[ch] * 100ll;
    }
    if (hi <= lo) hi = lo + 100ll;
    int64_t v = (int64_t)raw_eng;
    if (v <= lo) return 0u;
    if (v >= hi) return 255u;
    uint64_t span = (uint64_t)(hi - lo);
    uint64_t q = ((uint64_t)(v - lo) * 255ull + (span / 2ull)) / span;
    return (uint8_t)(q > 255ull ? 255u : q);
}

static uint16_t meter_eng_to_raw16(uint8_t ch, uint32_t raw_eng) {
    uint32_t v = (ch == 4u) ? (raw_eng / 10u) : raw_eng;
    return (v > 65535u) ? 65535u : (uint16_t)v;
}

static uint32_t meter_raw16_to_eng(uint8_t ch, uint16_t raw16) {
    return (ch == 4u) ? ((uint32_t)raw16 * 10u) : (uint32_t)raw16;
}

static uint32_t effective_hist_total(const pui_meter_slot_t *m) {
    uint32_t ram_n = (uint32_t)m->hist_n;
    return (m->total_hist_s > ram_n) ? m->total_hist_s : ram_n;
}

static void meter_hist_push_eng(pui_meter_slot_t *m, uint32_t vbus_mv, uint32_t ibus_ma,
                                uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw) {
    uint16_t idx = m->hist_head;
    const uint32_t eng[PUI_DEMO_CHANS] = { vbus_mv, ibus_ma, cc1_mv, cc2_mv, pwr_mw };
    for (uint8_t c = 0u; c < PUI_DEMO_CHANS; c++) {
        m->hist[c][idx]     = pui_core_quant_meter_ch(c, eng[c]);
        m->hist_raw[c][idx] = meter_eng_to_raw16(c, eng[c]);
    }
    m->hist_head = (uint16_t)((idx + 1u) % PUI_DEMO_HIST_MAX);
    if (m->hist_n < PUI_DEMO_HIST_MAX) m->hist_n++;
}

static uint8_t meter_hist_at_age_default(const pui_meter_slot_t *m, uint8_t ch, uint16_t age) {
    if (m->hist_n == 0u || ch >= PUI_DEMO_CHANS) return 0u;
    if (age >= m->hist_n) age = (uint16_t)(m->hist_n - 1u);
    uint16_t idx = (uint16_t)((m->hist_head + PUI_DEMO_HIST_MAX - 1u - age) % PUI_DEMO_HIST_MAX);
    return m->hist[ch][idx];
}

static uint32_t meter_hist_raw_at_age(const pui_meter_slot_t *m, uint8_t ch, uint16_t age) {
    if (m->hist_n == 0u || ch >= PUI_DEMO_CHANS) return 0u;
    if (age >= m->hist_n) age = (uint16_t)(m->hist_n - 1u);
    uint16_t idx = (uint16_t)((m->hist_head + PUI_DEMO_HIST_MAX - 1u - age) % PUI_DEMO_HIST_MAX);
    return meter_raw16_to_eng(ch, m->hist_raw[ch][idx]);
}

/* Slice `out_n` decimated points ending at `end_age` raw samples behind LIVE with `stride` */
static uint8_t meter_slice_chan(const pui_meter_slot_t *m, uint8_t ch, uint32_t end_age,
                                uint16_t stride, uint8_t max_pts, uint8_t *out) {
    if (m->hist_n == 0u || max_pts == 0u) return 0u;
    if (stride == 0u) stride = 1u;
    if (end_age >= m->hist_n) return 0u;
    uint32_t avail = (uint32_t)m->hist_n - end_age;
    uint32_t n_pts = avail / stride;
    if (n_pts == 0u && avail > 0u) n_pts = 1u;
    if (n_pts > max_pts) n_pts = max_pts;
    for (uint8_t i = 0; i < (uint8_t)n_pts; i++) {
        uint32_t bucket_newest_age = end_age + (uint32_t)(n_pts - 1u - i) * stride;
        uint64_t sum = 0ull;
        uint16_t cnt = 0u;
        for (uint16_t k = 0; k < stride; k++) {
            uint32_t a = bucket_newest_age + k;
            if (a < m->hist_n) {
                sum += (uint64_t)meter_hist_raw_at_age(m, ch, (uint16_t)a);
                cnt++;
            }
        }
        uint32_t avg = cnt ? (uint32_t)(sum / cnt) : 0u;
        out[i] = pui_core_quant_meter_slot_raw(m, ch, avg);
    }
    return (uint8_t)n_pts;
}

/* Slice using default per-channel quantization for Home Deck mini-graph sparkline */
static uint8_t meter_slice_chan_default(const pui_meter_slot_t *m, uint8_t ch, uint32_t end_age,
                                        uint16_t stride, uint8_t max_pts, uint8_t *out) {
    if (m->hist_n == 0u || max_pts == 0u) return 0u;
    if (stride == 0u) stride = 1u;
    if (end_age >= m->hist_n) return 0u;
    uint32_t avail = (uint32_t)m->hist_n - end_age;
    uint32_t n_pts = avail / stride;
    if (n_pts == 0u && avail > 0u) n_pts = 1u;
    if (n_pts > max_pts) n_pts = max_pts;
    for (uint8_t i = 0; i < (uint8_t)n_pts; i++) {
        uint32_t bucket_newest_age = end_age + (uint32_t)(n_pts - 1u - i) * stride;
        uint32_t sum = 0u;
        uint16_t cnt = 0u;
        for (uint16_t k = 0; k < stride; k++) {
            uint32_t a = bucket_newest_age + k;
            if (a < m->hist_n) {
                sum += meter_hist_at_age_default(m, ch, (uint16_t)a);
                cnt++;
            }
        }
        out[i] = cnt ? (uint8_t)(sum / cnt) : 0u;
    }
    return (uint8_t)n_pts;
}

static size_t append_meter_scale_json(const pui_meter_slot_t *ms, uint8_t mask,
                                      bool all_ch_gsy, bool include_lbls,
                                      char *out, size_t cap, size_t o) {
    bool need_gsy = ms->sep_y;
    for (uint8_t c = 0u; c < PUI_DEMO_CHANS && !need_gsy; c++) {
        if (ms->ch_ymin[c] != K_METER_CH[c].def_min ||
            ms->ch_ymax[c] != K_METER_CH[c].def_max) {
            need_gsy = true;
        }
    }
    char tmp[128];
    if (include_lbls && (ms->y_min != 0 || ms->y_max != 280)) {
        char ymin_s[16], ymax_s[16];
        fmt_fixed_val(ms->y_min, 1u, "", ymin_s, sizeof ymin_s);
        fmt_fixed_val(ms->y_max, 1u, "", ymax_s, sizeof ymax_s);
        snprintf(tmp, sizeof tmp,
                 ",\"gsep\":%u,\"gy\":[%ld,%ld],\"ymin\":\"%s\",\"ymax\":\"%s\"",
                 ms->sep_y ? 1u : 0u, (long)ms->y_min, (long)ms->y_max, ymin_s, ymax_s);
    } else {
        snprintf(tmp, sizeof tmp,
                 ",\"gsep\":%u,\"gy\":[%ld,%ld]",
                 ms->sep_y ? 1u : 0u, (long)ms->y_min, (long)ms->y_max);
    }
    o = append_s(out, cap, o, tmp);
    if (need_gsy) {
        o = append_s(out, cap, o, ",\"gsy\":[");
        bool first = true;
        for (uint8_t c = 0u; c < PUI_DEMO_CHANS; c++) {
            if (!all_ch_gsy && !(mask & (1u << c))) continue;
            snprintf(tmp, sizeof tmp, "%s[%u,%ld,%ld]", first ? "" : ",",
                     (unsigned)c, (long)ms->ch_ymin[c], (long)ms->ch_ymax[c]);
            o = append_s(out, cap, o, tmp);
            first = false;
        }
        o = append_s(out, cap, o, "]");
    }

    bool any_custom = false;
    for (uint8_t c = 0u; c < PUI_DEMO_CHANS; c++) {
        if (ms->ch_style[c] != K_METER_CH[c].def_style ||
            ms->ch_color[c] != K_METER_CH[c].def_color) {
            any_custom = true;
            break;
        }
    }
    if (any_custom) {
        o = append_s(out, cap, o, ",\"gss\":[");
        bool first_s = true;
        for (uint8_t c = 0u; c < PUI_DEMO_CHANS; c++) {
            if (ms->ch_style[c] == K_METER_CH[c].def_style &&
                ms->ch_color[c] == K_METER_CH[c].def_color) continue;
            snprintf(tmp, sizeof tmp, "%s[%u,%u,%u]", first_s ? "" : ",",
                     (unsigned)c, (unsigned)ms->ch_style[c], (unsigned)ms->ch_color[c]);
            o = append_s(out, cap, o, tmp);
            first_s = false;
        }
        o = append_s(out, cap, o, "]");
    }
    return o;
}

static uint8_t count_mask_bits(uint8_t m) {
    uint8_t c = 0;
    for (uint8_t i = 0; i < PUI_DEMO_CHANS; i++) if (m & (1u << i)) c++;
    return c ? c : 1u;
}

static uint8_t graph_pts_per_ch(uint8_t mask, uint8_t max_pts) {
    uint8_t n_ch = count_mask_bits(mask);
    uint8_t per_ch = (n_ch <= 2u) ? max_pts : (n_ch == 3u ? 56u : (n_ch == 4u ? 48u : 40u));
    return (per_ch > max_pts) ? max_pts : per_ch;
}

static size_t build_meter_graph_series_json(const pui_meter_slot_t *m, uint32_t end_age,
                                            uint16_t stride, uint8_t max_pts,
                                            char *out, size_t cap) {
    uint8_t mask = m->gmask ? m->gmask : 0x03u;
    uint8_t per_ch = graph_pts_per_ch(mask, max_pts);

    size_t o = 0;
    o = append_s(out, cap, o, "[");
    bool first = true;
    uint8_t tmp[96];
    char b64[136];
    for (uint8_t ch = 0; ch < PUI_DEMO_CHANS; ch++) {
        if (!(mask & (1u << ch))) continue;
        uint8_t got = meter_slice_chan(m, ch, end_age, stride, per_ch, tmp);
        if (got == 0u) continue;
        pui_b64_encode(tmp, got, b64, sizeof b64);
        if (!first) o = append_s(out, cap, o, ",");
        first = false;
        char item[160];
        snprintf(item, sizeof item, "[2,%u,\"%s\",1]", (unsigned)ch, b64);
        o = append_s(out, cap, o, item);
    }
    o = append_s(out, cap, o, "]");
    return o;
}

void pui_core_fmt_elapsed_dhms(uint32_t secs, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    if (secs >= 86400u) {
        snprintf(out, cap, "%lud %02lu:%02lu:%02lu",
                 (unsigned long)(secs / 86400u),
                 (unsigned long)((secs % 86400u) / 3600u),
                 (unsigned long)((secs % 3600u) / 60u),
                 (unsigned long)(secs % 60u));
    } else if (secs >= 3600u) {
        snprintf(out, cap, "%luh%02lum%02lus",
                 (unsigned long)(secs / 3600u),
                 (unsigned long)((secs % 3600u) / 60u),
                 (unsigned long)(secs % 60u));
    } else if (secs >= 60u) {
        snprintf(out, cap, "%lum%02lus",
                 (unsigned long)(secs / 60u),
                 (unsigned long)(secs % 60u));
    } else {
        snprintf(out, cap, "%lus", (unsigned long)secs);
    }
}

void pui_core_fmt_wh(uint32_t mwh, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    if (mwh < 10000u) {
        snprintf(out, cap, "%lu.%02luWh",
                 (unsigned long)(mwh / 1000u), (unsigned long)((mwh % 1000u) / 10u));
    } else if (mwh < 1000000u) {
        snprintf(out, cap, "%lu.%01luWh",
                 (unsigned long)(mwh / 1000u), (unsigned long)((mwh % 1000u) / 100u));
    } else {
        snprintf(out, cap, "%luWh", (unsigned long)(mwh / 1000u));
    }
}

static void fmt_wh_hero(uint32_t mwh, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    if (mwh < 10000u) {
        snprintf(out, cap, "%lu.%02lu Wh",
                 (unsigned long)(mwh / 1000u), (unsigned long)((mwh % 1000u) / 10u));
    } else if (mwh < 1000000u) {
        snprintf(out, cap, "%lu.%01lu Wh",
                 (unsigned long)(mwh / 1000u), (unsigned long)((mwh % 1000u) / 100u));
    } else {
        snprintf(out, cap, "%lu Wh", (unsigned long)(mwh / 1000u));
    }
}

static void format_meter_hdr_sub(const pui_meter_slot_t *m, char *hdr, size_t hcap,
                                 char *sub, size_t scap) {
    if (m->archive_mode && m->hdr_label[0]) {
        snprintf(hdr, hcap, "%s", m->hdr_label);
    } else if (m->title[0]) {
        snprintf(hdr, hcap, "%s", m->title);
    } else if (m->model[0]) {
        snprintf(hdr, hcap, "%s", m->model);
    } else {
        snprintf(hdr, hcap, "USB METER");
    }

    if (m->archive_mode && m->hist_n == 0u) {
        snprintf(sub, scap, "Loading SD capture...");
    } else if (!m->ext_feed && m->hist_n == 0u && !m->archive_mode) {
        snprintf(sub, scap, "Waiting for meter...");
    } else {
        snprintf(sub, scap, "%u.%02uV %u.%02uA",
                 (unsigned)(m->vbus_mv / 1000u), (unsigned)((m->vbus_mv % 1000u) / 10u),
                 (unsigned)(m->ibus_ma / 1000u), (unsigned)((m->ibus_ma % 1000u) / 10u));
    }
}

static void refresh_meter_opts_vals(pui_core_t *st, uint8_t slot) {
    const pui_meter_slot_t *ms = meter_slot_cptr(st, slot);
    if (!ms) return;
    char p[40];
    fmt_meter_path(slot, "/opts", p, sizeof p);
    pui_screen_t *opt = find_screen(st, p);
    if (!opt) return;
    uint8_t m = ms->gmask ? ms->gmask : 0x03u;
    char wh_s[16], y_sub[24];
    pui_core_fmt_wh(ms->energy_mwh, wh_s, sizeof wh_s);
    if (ms->sep_y) {
        snprintf(y_sub, sizeof y_sub, "Per-Ch ON");
    } else {
        char lo_s[10], hi_s[10];
        fmt_fixed_val(ms->y_min, 1u, "", lo_s, sizeof lo_s);
        fmt_fixed_val(ms->y_max, 1u, "", hi_s, sizeof hi_s);
        snprintf(y_sub, sizeof y_sub, "%s-%s", lo_s, hi_s);
    }
    snprintf(s_fmt_buf, PUI_VALS_MAX,
             "{\"r\":["
             "[0,\"%u.%02uV\",\"%s\",%u],"
             "[1,\"%u.%02uA\",\"%s\",%u],"
             "[2,\"%u.%02uV\",\"%s\",%u],"
             "[3,\"%u.%02uV\",\"%s\",%u],"
             "[4,\"%u.%01uW\",\"%s\",%u],"
             "[5,\"Resume live scroll\",\"LIVE\",204],"
             "[6,\"%u.%01uW %s\",\"INFO\",207],"
             "[7,\"Browse SD\",\"%s\",%u],"
             "[8,\"%s\",\"Y\",207],"
             "[9,\"%s\",\"%s\",%u]]}",
             (unsigned)(ms->vbus_mv / 1000u), (unsigned)((ms->vbus_mv % 1000u) / 10u),
             (m & 0x01u) ? "ON" : "OFF", (unsigned)((m & 0x01u) ? ms->ch_color[0] : 213u),
             (unsigned)(ms->ibus_ma / 1000u), (unsigned)((ms->ibus_ma % 1000u) / 10u),
             (m & 0x02u) ? "ON" : "OFF", (unsigned)((m & 0x02u) ? ms->ch_color[1] : 213u),
             (unsigned)(ms->cc1_mv / 1000u), (unsigned)((ms->cc1_mv % 1000u) / 10u),
             (m & 0x04u) ? "ON" : "OFF", (unsigned)((m & 0x04u) ? ms->ch_color[2] : 213u),
             (unsigned)(ms->cc2_mv / 1000u), (unsigned)((ms->cc2_mv % 1000u) / 10u),
             (m & 0x08u) ? "ON" : "OFF", (unsigned)((m & 0x08u) ? ms->ch_color[3] : 213u),
             (unsigned)(ms->pwr_mw / 1000u), (unsigned)((ms->pwr_mw % 1000u) / 100u),
             (m & 0x10u) ? "ON" : "OFF", (unsigned)((m & 0x10u) ? ms->ch_color[4] : 213u),
             (unsigned)(ms->pwr_mw / 1000u), (unsigned)((ms->pwr_mw % 1000u) / 100u),
             wh_s,
             ms->archive_mode ? "ARCH" : "SD", (unsigned)(ms->archive_mode ? 252u : 207u),
             y_sub,
             ms->sep_y ? "Per-ch min/max" : "Shared Y-axis",
             ms->sep_y ? "ON" : "OFF", (unsigned)(ms->sep_y ? 204u : 213u));
    (void)pui_vals_set(st, &opt->vals, &opt->vals_cap, s_fmt_buf, PUI_VALS_MAX);
}

static void build_meter_scale_submenu(const pui_meter_slot_t *ms, uint8_t slot, int8_t ch,
                                      char *schema, size_t scap, char *vals, size_t vcap) {
    if (ch < 0) {
        /* Shared Y-Axis Scale submenu (/meter/m_<k>/y) — 8 rows */
        if (schema && scap > 0u) {
            size_t o = 0u;
            o = append_s(schema, scap, o,
                "{\"kind\":\"menu\",\"title\":\"Y-Axis Scale\",\"rows\":["
                "{\"id\":\"max\",\"t\":\"Y Max\",\"ic\":22,\"act\":\"max\"},"
                "{\"id\":\"min\",\"t\":\"Y Min\",\"ic\":22,\"act\":\"min\"}");
            for (uint8_t c = 0u; c < PUI_DEMO_CHANS; c++) {
                char row[80];
                snprintf(row, sizeof row,
                         ",{\"t\":\"%s Line\",\"ic\":%u,\"open\":\"/meter/m_%u/y%u\"}",
                         K_METER_CH[c].name, (unsigned)K_METER_CH[c].icon,
                         (unsigned)slot, (unsigned)c);
                o = append_s(schema, scap, o, row);
            }
            o = append_s(schema, scap, o,
                ",{\"id\":\"reset\",\"t\":\"Reset Default\",\"ic\":14,\"act\":\"reset\"}]}");
        }
        if (vals && vcap > 0u) {
            char hi_s[12], lo_s[12], dlo[12], dhi[12];
            fmt_fixed_val(ms->y_max, 1u, "", hi_s, sizeof hi_s);
            fmt_fixed_val(ms->y_min, 1u, "", lo_s, sizeof lo_s);
            fmt_fixed_val(K_METER_SHARED_DEF_MIN, 1u, "", dlo, sizeof dlo);
            fmt_fixed_val(K_METER_SHARED_DEF_MAX, 1u, "", dhi, sizeof dhi);
            size_t o = 0u;
            char head[96];
            snprintf(head, sizeof head,
                     "{\"r\":[[0,\"%s\",\"EDIT\",207],[1,\"%s\",\"EDIT\",207]",
                     hi_s, lo_s);
            o = append_s(vals, vcap, o, head);
            for (uint8_t c = 0u; c < PUI_DEMO_CHANS; c++) {
                char cname[12], row[72];
                pui_color_name(ms->ch_color[c], cname, sizeof cname);
                snprintf(row, sizeof row, ",[%u,\"%s \xC2\xB7 %s\",\"LINE\",%u]",
                         (unsigned)(2u + c), cname, pui_style_name(ms->ch_style[c]),
                         (unsigned)ms->ch_color[c]);
                o = append_s(vals, vcap, o, row);
            }
            char tail[48];
            snprintf(tail, sizeof tail, ",[%u,\"%s-%s\",\"RST\",252]]}",
                     (unsigned)(2u + PUI_DEMO_CHANS), dlo, dhi);
            o = append_s(vals, vcap, o, tail);
        }
    } else {
        /* Per-channel Scale & Line Appearance submenu (/meter/m_<k>/y<ch>) — 5 rows */
        uint8_t c = (uint8_t)ch;
        const meter_ch_spec_t *sp = &K_METER_CH[c];
        if (schema && scap > 0u) {
            snprintf(schema, scap,
                "{\"kind\":\"menu\",\"title\":\"%s Scale\",\"rows\":["
                "{\"id\":\"max\",\"t\":\"Y Max\",\"ic\":22,\"act\":\"max\"},"
                "{\"id\":\"min\",\"t\":\"Y Min\",\"ic\":22,\"act\":\"min\"},"
                "{\"id\":\"color\",\"t\":\"Line Color\",\"ic\":15,\"act\":\"color\"},"
                "{\"id\":\"style\",\"t\":\"Line Style\",\"ic\":10,\"act\":\"style\"},"
                "{\"id\":\"reset\",\"t\":\"Reset Default\",\"ic\":14,\"act\":\"reset\"}]}",
                sp->name);
        }
        if (vals && vcap > 0u) {
            char hi_s[14], lo_s[14], dlo[14], dhi[14], cname[12];
            fmt_fixed_val(ms->ch_ymax[c], sp->dec, sp->unit, hi_s, sizeof hi_s);
            fmt_fixed_val(ms->ch_ymin[c], sp->dec, sp->unit, lo_s, sizeof lo_s);
            fmt_fixed_val(sp->def_min, sp->dec, "", dlo, sizeof dlo);
            fmt_fixed_val(sp->def_max, sp->dec, sp->unit, dhi, sizeof dhi);
            pui_color_name(ms->ch_color[c], cname, sizeof cname);
            snprintf(vals, vcap,
                "{\"r\":[[0,\"%s\",\"EDIT\",207],[1,\"%s\",\"EDIT\",207],"
                "[2,\"%s\",\"EDIT\",%u],[3,\"%s\",\"EDIT\",207],"
                "[4,\"%s-%s\",\"RST\",252]]}",
                hi_s, lo_s, cname, (unsigned)ms->ch_color[c],
                pui_style_name(ms->ch_style[c]), dlo, dhi);
        }
    }
}

static void refresh_meter_info_vals(pui_core_t *st, uint8_t slot) {
    const pui_meter_slot_t *ms = meter_slot_cptr(st, slot);
    if (!ms) return;
    char p[40];
    fmt_meter_path(slot, "/info", p, sizeof p);
    pui_screen_t *is = find_screen(st, p);
    if (!is) return;
    char span[20], wh_hero[20];
    pui_core_fmt_elapsed_dhms(effective_hist_total(ms), span, sizeof span);
    fmt_wh_hero(ms->energy_mwh, wh_hero, sizeof wh_hero);
    snprintf(s_fmt_buf, PUI_VALS_MAX,
             "{\"t\":[[0,\"%s %s\",255],"
             "[1,\"%s\",252],"
             "[2,\"%u.%01uW\",\"%u SPS\"],"
             "[3,\"%lumAh\",\"%s\"],"
             "[4,\"%u.%02uV %u.%02uA\",255],"
             "[5,\"%u.%02uV / %u.%02uV\",255],"
             "[6,\"%s\",252],"
             "[7,\"SEL:Graph UP/DN:SD\",234]]}",
             ms->title[0] ? ms->title : (ms->model[0] ? ms->model : "USB METER"),
             ms->archive_mode ? "ARCH" : "LIVE",
             wh_hero,
             (unsigned)(ms->pwr_mw / 1000u), (unsigned)((ms->pwr_mw % 1000u) / 100u),
             (unsigned)(ms->sps ? ms->sps : 1u),
             (unsigned long)ms->charge_mah,
             ms->archive_mode ? "ARCH" : "LIVE",
             (unsigned)(ms->vbus_mv / 1000u), (unsigned)((ms->vbus_mv % 1000u) / 10u),
             (unsigned)(ms->ibus_ma / 1000u), (unsigned)((ms->ibus_ma % 1000u) / 10u),
             (unsigned)(ms->cc1_mv / 1000u), (unsigned)((ms->cc1_mv % 1000u) / 10u),
             (unsigned)(ms->cc2_mv / 1000u), (unsigned)((ms->cc2_mv % 1000u) / 10u),
             span);
    (void)pui_vals_set(st, &is->vals, &is->vals_cap, s_fmt_buf, PUI_VALS_MAX);
}

static void refresh_meter_widget_vals(pui_core_t *st, uint8_t slot) {
    const pui_meter_slot_t *ms = meter_slot_cptr(st, slot);
    if (!ms) return;
    char wid[16];
    snprintf(wid, sizeof wid, "m_%u", (unsigned)slot);
    pui_widget_t *wg = find_widget(st, "meter", wid);
    if (!wg) return;

    char hdr[28], sub[32], elapsed[20], wh_s[16];
    format_meter_hdr_sub(ms, hdr, sizeof hdr, sub, sizeof sub);
    pui_core_fmt_elapsed_dhms(effective_hist_total(ms), elapsed, sizeof elapsed);
    pui_core_fmt_wh(ms->energy_mwh, wh_s, sizeof wh_s);

    if (ms->hist_n == 0u) {
        snprintf(s_fmt_buf, PUI_W_VALS_MAX,
                 "{\"t\":[[0,\"%s\"],[1,\"%s\"],[2,\"%s\",252]],\"g\":[]}",
                 sub, elapsed, wh_s);
    } else {
        uint8_t s0[10], s1[10];
        uint8_t wn0 = meter_slice_chan_default(ms, 0u, 0u, 1u, 10u, s0);
        uint8_t wn1 = meter_slice_chan_default(ms, 1u, 0u, 1u, 10u, s1);
        char wb0[20], wb1[20];
        pui_b64_encode(s0, wn0, wb0, sizeof wb0);
        pui_b64_encode(s1, wn1, wb1, sizeof wb1);
        snprintf(s_fmt_buf, PUI_W_VALS_MAX,
                 "{\"t\":[[0,\"%s\"],[1,\"%s\"],[2,\"%s\",252]],"
                 "\"g\":[[1,0,\"%s\",1],[1,1,\"%s\",1]]}",
                 sub, elapsed, wh_s, wb0, wb1);
    }
    (void)pui_vals_set(st, &wg->vals, &wg->vals_cap, s_fmt_buf, PUI_W_VALS_MAX);
}

static void refresh_meter_graph_vals(pui_core_t *st, uint8_t slot) {
    const pui_meter_slot_t *ms = meter_slot_cptr(st, slot);
    if (!ms) return;
    uint8_t mask = ms->gmask ? ms->gmask : 0x03u;
    uint32_t tot_h = effective_hist_total(ms);

    char hdr[28], sub[32];
    format_meter_hdr_sub(ms, hdr, sizeof hdr, sub, sizeof sub);

    char gpath[40];
    fmt_meter_path(slot, "", gpath, sizeof gpath);
    pui_screen_t *sc = find_screen(st, gpath);
    if (sc) {
        char prefix[340];
        size_t po = 0u;
        uint8_t n_ch = count_mask_bits(mask);
        size_t sc_len = strlen(pui_s(sc->schema));
        bool inc_lbls = true;
        for (int pass = 0; pass < 2; pass++) {
            snprintf(prefix, sizeof prefix,
                     "{\"t\":[[0,\"%s\"],[1,\"%s\"]],"
                     "\"gm\":%u,\"gage\":0,\"gstr\":1,\"gtot\":%lu",
                     hdr, sub, (unsigned)mask, (unsigned long)tot_h);
            po = strlen(prefix);
            po = append_meter_scale_json(ms, mask, true, inc_lbls, prefix, sizeof prefix, po);
            po = append_s(prefix, sizeof prefix, po, ",\"g\":");
            if (64u + sc_len + po + (size_t)n_ch * 16u + 4u <= 916u || !inc_lbls) break;
            inc_lbls = false;
        }
        /* Compute per-ch cold-open points so full pui.open (envelope + schema + vals) < 916 B */
        size_t overhead = 64u + sc_len + po + 4u;
        uint8_t cold_pts = 3u;
        if (overhead < 912u) {
            size_t avail = 912u - overhead;
            size_t per_item = avail / n_ch;
            if (per_item > 13u) {
                size_t b64_avail = per_item - 13u; /* [2,c,"...",1], */
                size_t pts = (b64_avail / 4u) * 3u;
                if (pts < 3u) pts = 3u;
                if (pts > 48u) pts = 48u;
                cold_pts = (uint8_t)pts;
            }
        }
        char g_arr[420];
        build_meter_graph_series_json(ms, 0u, 1u, cold_pts, g_arr, sizeof g_arr);
        snprintf(s_fmt_buf, PUI_VALS_MAX, "%s%s}", prefix, g_arr);
        (void)pui_vals_set(st, &sc->vals, &sc->vals_cap, s_fmt_buf, PUI_VALS_MAX);
    }

    refresh_meter_opts_vals(st, slot);
    refresh_meter_info_vals(st, slot);
    refresh_meter_widget_vals(st, slot);
}

/* Disambiguate display titles when multiple attached meters share the same model */
static bool refresh_meter_titles(pui_core_t *st) {
    if (!st || !st->meters) return false;
    bool changed = false;
    for (uint8_t k = 0; k < st->max_meters; k++) {
        pui_meter_slot_t *mk = &st->meters[k];
        if (!mk->mounted) continue;
        const char *base = mk->model[0] ? mk->model : "USB Meter";
        uint8_t dup_before = 0u;
        for (uint8_t j = 0; j < k; j++) {
            if (!st->meters[j].mounted) continue;
            const char *b2 = st->meters[j].model[0] ? st->meters[j].model : "USB Meter";
            if (strcmp(base, b2) == 0) dup_before++;
        }
        char want[28];
        if (dup_before == 0u) {
            snprintf(want, sizeof want, "%s", base);
        } else {
            snprintf(want, sizeof want, "%.18s #%u", base, (unsigned)(dup_before + 1u));
        }
        if (strcmp(mk->title, want) != 0) {
            snprintf(mk->title, sizeof mk->title, "%s", want);
            changed = true;

            char mid[24], wid[16];
            snprintf(mid, sizeof mid, "meter_%u", (unsigned)k);
            snprintf(wid, sizeof wid, "m_%u", (unsigned)k);
            pui_mount_t *mt = find_mount(st, mid);
            if (mt) snprintf(mt->title, sizeof mt->title, "%s", mk->title);
            pui_widget_t *wg = find_widget(st, "meter", wid);
            if (wg) snprintf(wg->title, sizeof wg->title, "%s", mk->title);
        }
    }
    return changed;
}

void pui_core_refresh_graph_slot(pui_core_t *st, uint8_t slot, bool emit_patch) {
    pui_meter_slot_t *ms = meter_slot_ptr(st, slot);
    if (!ms) return;
    refresh_meter_graph_vals(st, slot);
    if (emit_patch && st->emit && ms->mounted) {
        uint8_t mask = ms->gmask ? ms->gmask : 0x03u;
        char gpath[40], g_arr[420], hdr[28], sub[32], patch[860];
        fmt_meter_path(slot, "", gpath, sizeof gpath);
        format_meter_hdr_sub(ms, hdr, sizeof hdr, sub, sizeof sub);
        build_meter_graph_series_json(ms, 0u, 1u, 48u, g_arr, sizeof g_arr);
        snprintf(patch, sizeof patch,
                 "{\"p\":\"%s\",\"t\":[[0,\"%s\"],[1,\"%s\"]],"
                 "\"gm\":%u,\"gage\":0,\"gstr\":1,\"gpan\":0,\"gtot\":%lu",
                 gpath, hdr, sub, (unsigned)mask,
                 (unsigned long)effective_hist_total(ms));
        size_t po = strlen(patch);
        po = append_meter_scale_json(ms, mask, true, true, patch, sizeof patch, po);
        po = append_s(patch, sizeof patch, po, ",\"g\":");
        po = append_s(patch, sizeof patch, po, g_arr);
        po = append_s(patch, sizeof patch, po, "}");
        st->patches_sent++;
        st->emit("pui.patch", patch, st->cb_ctx);
    }
}

void pui_core_reset_meter_hist_slot(pui_core_t *st, uint8_t slot) {
    pui_meter_slot_t *ms = meter_slot_ptr(st, slot);
    if (!ms) return;
    if (ms->gmask == 0u) ms->gmask = 0x03u;
    ms->ext_feed = true;
    ms->hist_head = 0u;
    ms->hist_n = 0u;
}

void pui_core_push_meter_hist_slot(pui_core_t *st, uint8_t slot,
                                   uint32_t vbus_mv, uint32_t ibus_ma,
                                   uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw) {
    pui_meter_slot_t *ms = meter_slot_ptr(st, slot);
    if (!ms) return;
    if (ms->gmask == 0u) ms->gmask = 0x03u;
    ms->ext_feed = true;
    ms->vbus_mv = vbus_mv;
    ms->ibus_ma = ibus_ma;
    ms->cc1_mv  = cc1_mv;
    ms->cc2_mv  = cc2_mv;
    ms->pwr_mw  = pwr_mw;
    meter_hist_push_eng(ms, vbus_mv, ibus_ma, cc1_mv, cc2_mv, pwr_mw);
}

void pui_core_prepend_meter_hist_raw_slot(pui_core_t *st, uint8_t slot,
                                          const uint16_t *ch0, const uint16_t *ch1,
                                          const uint16_t *ch2, const uint16_t *ch3,
                                          const uint16_t *ch4, uint16_t count) {
    pui_meter_slot_t *ms = meter_slot_ptr(st, slot);
    if (!ms || count == 0u || !ch0 || !ch1) return;
    uint16_t room = (ms->hist_n < PUI_DEMO_HIST_MAX)
                  ? (uint16_t)(PUI_DEMO_HIST_MAX - ms->hist_n) : 0u;
    if (room == 0u) return;
    uint16_t take = (count > room) ? room : count;
    uint16_t src_off = (uint16_t)(count - take);
    for (uint16_t i = 0; i < take; i++) {
        uint16_t src = (uint16_t)(src_off + take - 1u - i);
        uint16_t age = (uint16_t)(ms->hist_n + i);
        uint16_t idx = (uint16_t)((ms->hist_head + PUI_DEMO_HIST_MAX - 1u - age) % PUI_DEMO_HIST_MAX);
        uint16_t r0 = ch0[src];
        uint16_t r1 = ch1[src];
        uint16_t r2 = ch2 ? ch2[src] : 0u;
        uint16_t r3 = ch3 ? ch3[src] : 0u;
        uint16_t r4 = ch4 ? ch4[src] : 0u;
        ms->hist_raw[0][idx] = r0;
        ms->hist_raw[1][idx] = r1;
        ms->hist_raw[2][idx] = r2;
        ms->hist_raw[3][idx] = r3;
        ms->hist_raw[4][idx] = r4;
        ms->hist[0][idx] = pui_core_quant_meter_ch(0u, r0);
        ms->hist[1][idx] = pui_core_quant_meter_ch(1u, r1);
        ms->hist[2][idx] = pui_core_quant_meter_ch(2u, r2);
        ms->hist[3][idx] = pui_core_quant_meter_ch(3u, r3);
        ms->hist[4][idx] = pui_core_quant_meter_ch(4u, (uint32_t)r4 * 10u);
    }
    ms->hist_n = (uint16_t)(ms->hist_n + take);
    if (ms->mounted) refresh_meter_graph_vals(st, slot);
}

void pui_core_prepend_meter_hist_slot(pui_core_t *st, uint8_t slot,
                                      const uint8_t *ch0, const uint8_t *ch1,
                                      const uint8_t *ch2, const uint8_t *ch3,
                                      const uint8_t *ch4, uint16_t count) {
    static const uint32_t k_max_raw[PUI_DEMO_CHANS] = {
        28000u, 5000u, 5000u, 5000u, 10000u /* ch4 in 10mW units -> 100W */
    };
    pui_meter_slot_t *ms = meter_slot_ptr(st, slot);
    if (!ms || count == 0u || !ch0 || !ch1) return;
    uint16_t room = (ms->hist_n < PUI_DEMO_HIST_MAX)
                  ? (uint16_t)(PUI_DEMO_HIST_MAX - ms->hist_n) : 0u;
    if (room == 0u) return;
    uint16_t take = (count > room) ? room : count;
    uint16_t src_off = (uint16_t)(count - take);
    for (uint16_t i = 0; i < take; i++) {
        uint16_t src = (uint16_t)(src_off + take - 1u - i);
        uint16_t age = (uint16_t)(ms->hist_n + i);
        uint16_t idx = (uint16_t)((ms->hist_head + PUI_DEMO_HIST_MAX - 1u - age) % PUI_DEMO_HIST_MAX);
        uint8_t q[PUI_DEMO_CHANS] = {
            ch0[src], ch1[src],
            ch2 ? ch2[src] : 0u,
            ch3 ? ch3[src] : 0u,
            ch4 ? ch4[src] : 0u
        };
        for (uint8_t c = 0u; c < PUI_DEMO_CHANS; c++) {
            ms->hist[c][idx] = q[c];
            ms->hist_raw[c][idx] = (uint16_t)(((uint32_t)q[c] * k_max_raw[c] + 127u) / 255u);
        }
    }
    ms->hist_n = (uint16_t)(ms->hist_n + take);
    if (ms->mounted) refresh_meter_graph_vals(st, slot);
}

int pui_core_set_sessions_menu_page_slot(pui_core_t *st, uint8_t slot, uint8_t page,
                                         const pui_sess_row_t *rows, uint8_t count) {
    if (!meter_slot_cptr(st, slot)) return -1;
    char schema[PUI_SCHEMA_MAX];
    char title[28];
    if (page == 0u) {
        snprintf(title, sizeof title, "SD Captures");
    } else {
        snprintf(title, sizeof title, "SD Captures p%u", (unsigned)(page + 1u));
    }
    size_t o = 0;
    o = append_s(schema, sizeof schema, o, "{\"kind\":\"menu\",\"title\":\"");
    o = append_s(schema, sizeof schema, o, title);
    o = append_s(schema, sizeof schema, o, "\",\"rows\":[");
    bool first = true;
    for (uint8_t i = 0; i < count && i < 10u; i++) {
        char item[200];
        size_t io = 0;
        char head[32];
        snprintf(head, sizeof head, "{\"id\":%u,\"t\":", (unsigned)i);
        io = append_s(item, sizeof item, io, head);
        io = append_jstr(item, sizeof item, io, rows[i].title);
        if (rows[i].sub[0]) {
            io = append_s(item, sizeof item, io, ",\"s\":");
            io = append_jstr(item, sizeof item, io, rows[i].sub);
        }
        if (rows[i].badge[0]) {
            io = append_s(item, sizeof item, io, ",\"b\":");
            io = append_jstr(item, sizeof item, io, rows[i].badge);
            char bc[24];
            snprintf(bc, sizeof bc, ",\"bc\":%u", (unsigned)(rows[i].badge_col ? rows[i].badge_col : 207u));
            io = append_s(item, sizeof item, io, bc);
        }
        if (rows[i].open_path[0]) {
            io = append_s(item, sizeof item, io, ",\"icon\":21,\"open\":");
            io = append_jstr(item, sizeof item, io, rows[i].open_path);
            io = append_s(item, sizeof item, io, "}");
        } else {
            char tail[40];
            snprintf(tail, sizeof tail, ",\"icon\":%u,\"act\":%ld}",
                     (unsigned)(rows[i].act_id == 30 ? 1u : 21u), (long)rows[i].act_id);
            io = append_s(item, sizeof item, io, tail);
        }
        /* Keep cold-open BLE frame strictly < PUI_CHAN_MAX_MSG (1024 B) including envelope */
        if (o + io + (first ? 0u : 1u) + 4u >= 740u) break;
        if (!first) o = append_s(schema, sizeof schema, o, ",");
        first = false;
        o = append_s(schema, sizeof schema, o, item);
    }
    o = append_s(schema, sizeof schema, o, "]}");
    char spath[40];
    if (page == 0u) {
        fmt_meter_path(slot, "/sessions", spath, sizeof spath);
    } else {
        char suf[24];
        snprintf(suf, sizeof suf, "/sessions/p%u", (unsigned)page);
        fmt_meter_path(slot, suf, spath, sizeof spath);
    }
    return pui_core_set_screen(st, spath, schema, "{}");
}

int pui_core_set_sessions_menu_slot(pui_core_t *st, uint8_t slot,
                                    const pui_sess_row_t *rows, uint8_t count) {
    return pui_core_set_sessions_menu_page_slot(st, slot, 0u, rows, count);
}

void pui_core_set_meter_meta_slot(pui_core_t *st, uint8_t slot,
                                  const char *model, const char *serial,
                                  uint32_t total_hist_s, uint16_t sps, bool streaming,
                                  uint32_t energy_mwh, uint32_t charge_mah) {
    pui_meter_slot_t *ms = meter_slot_ptr(st, slot);
    if (!ms) return;
    bool first_mount = !ms->mounted;
    if (ms->gmask == 0u) ms->gmask = 0x03u;
    if (ms->y_max <= ms->y_min) meter_init_scales(ms);
    if (model && model[0]) snprintf(ms->model, sizeof ms->model, "%s", model);
    if (serial && serial[0]) snprintf(ms->serial, sizeof ms->serial, "%s", serial);
    if (!ms->archive_mode) {
        ms->total_hist_s = total_hist_s;
    }
    ms->sps = sps;
    ms->streaming = streaming;
    ms->energy_mwh = energy_mwh;
    ms->charge_mah = charge_mah;
    ms->ext_feed = true;

    if (first_mount) {
        pui_emit_fn saved_emit = st->emit;
        st->emit = NULL;

        ms->mounted = true;
        (void)refresh_meter_titles(st);

        char mid[24], wid[16], sub[48];
        char p_graph[40], p_opts[40], p_info[40];
        snprintf(mid, sizeof mid, "meter_%u", (unsigned)slot);
        snprintf(wid, sizeof wid, "m_%u", (unsigned)slot);
        fmt_meter_path(slot, "", p_graph, sizeof p_graph);
        fmt_meter_path(slot, "/opts", p_opts, sizeof p_opts);
        fmt_meter_path(slot, "/info", p_info, sizeof p_info);
        snprintf(sub, sizeof sub, "%s live & SD",
                 ms->model[0] ? ms->model : "USB Meter");

        /* Root Tree Mount -> opens interactive graph directly */
        (void)pui_core_mount(st, mid, ms->title[0] ? ms->title : "USB Meter",
                             sub, 1u, p_graph, "LIVE", 204u);

        /* Reuse one schema buffer across all 3 screens to keep PEX stack depth < 1.3 KB */
        char schema[PUI_SCHEMA_MAX];

        /* Screen 1: Live + Historical Interactive Graph (/meter/m_<k>) */
        snprintf(schema, sizeof schema,
            "{\"kind\":\"canvas\",\"title\":\"%s\",\"el\":["
            "{\"id\":0,\"type\":\"header\",\"bg\":195},"
            "{\"id\":1,\"type\":\"text\",\"font\":2,\"align\":1},"
            "{\"id\":2,\"type\":\"graph\",\"box\":{\"h_pct\":54},"
            "\"nav\":1,\"view\":32,\"mask\":3,\"dt\":1000,\"opt\":\"%s\","
            "\"y_dec\":1,\"grid\":{\"c\":213,\"d\":[1,4]},"
            "\"series\":["
              "{\"st\":2,\"c\":240,\"u\":\"V\",\"dec\":1,\"tag\":\"V\"},"
              "{\"st\":3,\"d\":[4,3],\"fill\":1,\"c\":207,\"fc\":199,\"u\":\"A\",\"dec\":2,\"tag\":\"I\"},"
              "{\"st\":1,\"c\":204,\"u\":\"V\",\"dec\":1,\"tag\":\"C1\"},"
              "{\"st\":4,\"c\":252,\"u\":\"V\",\"dec\":1,\"tag\":\"C2\"},"
              "{\"st\":7,\"c\":244,\"u\":\"W\",\"tag\":\"W\"}"
            "]},"
            "{\"id\":3,\"type\":\"footer\",\"fg\":234,\"t\":\"SEL:Mode HOLD:Opts\"}]}",
            ms->title[0] ? ms->title : "USB Meter", p_opts);
        (void)pui_core_set_screen(st, p_graph, schema, "{}");

        /* Screen 2: Graph Options Menu (/meter/m_<k>/opts) — 10 rows, < 920 B cold-open */
        snprintf(schema, sizeof schema,
            "{\"kind\":\"menu\",\"title\":\"Graph Options\",\"rows\":["
            "{\"t\":\"VBUS (V)\",\"ic\":1,\"act\":20,\"lo\":\"/meter/m_%u/y0\"},"
            "{\"t\":\"IBUS (A)\",\"ic\":9,\"act\":21,\"lo\":\"/meter/m_%u/y1\"},"
            "{\"t\":\"CC1 (V)\",\"ic\":4,\"act\":22,\"lo\":\"/meter/m_%u/y2\"},"
            "{\"t\":\"CC2 (V)\",\"ic\":4,\"act\":23,\"lo\":\"/meter/m_%u/y3\"},"
            "{\"t\":\"Power (W)\",\"ic\":10,\"act\":24,\"lo\":\"/meter/m_%u/y4\"},"
            "{\"t\":\"Follow Live\",\"ic\":14,\"act\":25},"
            "{\"t\":\"Meter Details\",\"ic\":22,\"open\":\"%s\"},"
            "{\"t\":\"SD Captures\",\"ic\":21,\"open\":\"/meter/m_%u/sessions\"},"
            "{\"t\":\"Y-Axis Scale\",\"ic\":22,\"open\":\"/meter/m_%u/y\"},"
            "{\"t\":\"Separate Y-Axes\",\"ic\":22,\"act\":26,\"toggle\":true}]}",
            (unsigned)slot, (unsigned)slot, (unsigned)slot, (unsigned)slot, (unsigned)slot,
            p_info, (unsigned)slot, (unsigned)slot);
        (void)pui_core_set_screen(st, p_opts, schema, "{}");

        /* Screen 3: Meter Details (/meter/m_<k>/info) */
        snprintf(schema, sizeof schema,
            "{\"kind\":\"canvas\",\"title\":\"Meter Details\","
            "\"btn\":{\"sel\":\"%s\",\"up\":\"/meter/m_%u/sessions\",\"dn\":\"/meter/m_%u/sessions\"},"
            "\"el\":["
            "{\"id\":0,\"type\":\"header\",\"bg\":195,\"fg\":255},"
            "{\"id\":1,\"type\":\"text\",\"font\":\"lg\",\"align\":\"c\",\"fg\":252},"
            "{\"id\":2,\"type\":\"card\",\"span\":\"half\",\"label\":\"POWER\",\"fg\":207,\"bg\":193},"
            "{\"id\":3,\"type\":\"card\",\"span\":\"half\",\"label\":\"CHARGE\",\"fg\":204,\"bg\":193},"
            "{\"id\":4,\"type\":\"kv\",\"k\":\"VBUS/I\",\"fg\":255},"
            "{\"id\":5,\"type\":\"kv\",\"k\":\"CC1/2\",\"fg\":255},"
            "{\"id\":6,\"type\":\"kv\",\"k\":\"TIME\",\"fg\":252},"
            "{\"id\":7,\"type\":\"footer\",\"fg\":234}]}",
            p_graph, (unsigned)slot, (unsigned)slot);
        (void)pui_core_set_screen(st, p_info, schema, "{}");

        /* Screen 4: SD Captures (/meter/m_<k>/sessions) */
        {
            pui_sess_row_t def_row;
            memset(&def_row, 0, sizeof def_row);
            snprintf(def_row.title, sizeof def_row.title, "Live Capture");
            snprintf(def_row.sub, sizeof def_row.sub, "%s",
                     ms->model[0] ? ms->model : "USB Meter");
            snprintf(def_row.badge, sizeof def_row.badge, "ON");
            def_row.badge_col = 204u;
            def_row.act_id = 30;
            (void)pui_core_set_sessions_menu_slot(st, slot, &def_row, 1u);
        }

        /* Home Deck Widget: mod="meter", wid="m_<k>", ultra-compact mini-graph */
        (void)pui_core_set_widget(st, "meter", wid,
            ms->title[0] ? ms->title : "USB Meter", "graph", 1u, p_graph,
            "{\"el\":[{\"type\":\"graph\","
            "\"series\":[{\"st\":2,\"c\":240},{\"st\":3,\"d\":50,\"fill\":1,\"c\":207,\"fc\":199}]}]}",
            "{}");

        refresh_meter_graph_vals(st, slot);
        sync_auto_deck(st);
        st->emit = saved_emit;
        emit_tree_changed(st);
        return;
    }

    bool title_changed = refresh_meter_titles(st);
    refresh_meter_info_vals(st, slot);
    refresh_meter_opts_vals(st, slot);
    refresh_meter_widget_vals(st, slot);
    if (title_changed) {
        emit_tree_changed(st);
    }
}

void pui_core_unmount_meter_slot(pui_core_t *st, uint8_t slot) {
    pui_meter_slot_t *ms = meter_slot_ptr(st, slot);
    if (!ms) return;
    bool was_mounted = ms->mounted;

    pui_emit_fn saved_emit = st->emit;
    st->emit = NULL;

    char mid[24], wid[16], p[40];
    snprintf(mid, sizeof mid, "meter_%u", (unsigned)slot);
    snprintf(wid, sizeof wid, "m_%u", (unsigned)slot);

    pui_mount_t *mt = find_mount(st, mid);
    if (mt) mt->used = false;
    (void)pui_core_remove_widget(st, "meter", wid);

    fmt_meter_path(slot, "", p, sizeof p);          (void)pui_core_remove_screen(st, p);
    fmt_meter_path(slot, "/opts", p, sizeof p);     (void)pui_core_remove_screen(st, p);
    fmt_meter_path(slot, "/info", p, sizeof p);     (void)pui_core_remove_screen(st, p);
    fmt_meter_path(slot, "/sessions", p, sizeof p);    (void)pui_core_remove_screen(st, p);
    fmt_meter_path(slot, "/sessions/p1", p, sizeof p); (void)pui_core_remove_screen(st, p);
    fmt_meter_path(slot, "/sessions/p2", p, sizeof p); (void)pui_core_remove_screen(st, p);
    fmt_meter_path(slot, "/sessions/p3", p, sizeof p); (void)pui_core_remove_screen(st, p);

    memset(ms, 0, sizeof *ms);
    ms->gmask = 0x03u;
    meter_init_scales(ms);

    (void)refresh_meter_titles(st);
    sync_auto_deck(st);

    st->emit = saved_emit;
    if (was_mounted) {
        emit_tree_changed(st);
    }
}

void pui_core_set_archive_mode_slot(pui_core_t *st, uint8_t slot, bool archive,
                                    const char *label, uint32_t total_hist_s) {
    pui_meter_slot_t *ms = meter_slot_ptr(st, slot);
    if (!ms) return;
    ms->archive_mode = archive;
    if (archive && label && label[0]) {
        snprintf(ms->hdr_label, sizeof ms->hdr_label, "%s", label);
    } else {
        ms->hdr_label[0] = '\0';
    }
    ms->total_hist_s = total_hist_s;
    ms->has_last_tx = false;
    if (ms->mounted) refresh_meter_graph_vals(st, slot);
}

void pui_core_deliver_hist_window_slot(pui_core_t *st, uint8_t slot,
                                       uint32_t end_age_s, uint16_t stride_s,
                                       uint8_t mask, uint8_t n_pts,
                                       const uint8_t *ch0, const uint8_t *ch1,
                                       const uint8_t *ch2, const uint8_t *ch3,
                                       const uint8_t *ch4) {
    const pui_meter_slot_t *ms = meter_slot_cptr(st, slot);
    if (!ms || !st->emit || n_pts == 0u) return;
    if (mask == 0u) mask = ms->gmask ? ms->gmask : 0x03u;
    if (stride_s == 0u) stride_s = 1u;
    const uint8_t *src[PUI_DEMO_CHANS] = { ch0, ch1, ch2, ch3, ch4 };
    uint8_t per_ch = graph_pts_per_ch(mask, n_pts);
    if (per_ch > 80u) per_ch = 80u;
    uint8_t off = (n_pts > per_ch) ? (uint8_t)(n_pts - per_ch) : 0u;

    char g_arr[580];
    size_t o = 0;
    o = append_s(g_arr, sizeof g_arr, o, "[");
    bool first = true;
    char b64[136];
    for (uint8_t ch = 0; ch < PUI_DEMO_CHANS; ch++) {
        if (!(mask & (1u << ch)) || !src[ch]) continue;
        pui_b64_encode(src[ch] + off, per_ch, b64, sizeof b64);
        if (!first) o = append_s(g_arr, sizeof g_arr, o, ",");
        first = false;
        char item[160];
        snprintf(item, sizeof item, "[2,%u,\"%s\",1]", (unsigned)ch, b64);
        o = append_s(g_arr, sizeof g_arr, o, item);
    }
    o = append_s(g_arr, sizeof g_arr, o, "]");

    char gpath[40], patch[896];
    fmt_meter_path(slot, "", gpath, sizeof gpath);
    snprintf(patch, sizeof patch,
             "{\"p\":\"%s\",\"gm\":%u,\"gage\":%lu,\"gstr\":%u,\"gtot\":%lu",
             gpath, (unsigned)mask, (unsigned long)end_age_s, (unsigned)stride_s,
             (unsigned long)effective_hist_total(ms));
    size_t po = strlen(patch);
    po = append_meter_scale_json(ms, mask, true, true, patch, sizeof patch, po);
    po = append_s(patch, sizeof patch, po, ",\"g\":");
    po = append_s(patch, sizeof patch, po, g_arr);
    po = append_s(patch, sizeof patch, po, "}");
    st->patches_sent++;
    st->emit("pui.patch", patch, st->cb_ctx);
}

void pui_core_feed_meter_slot(pui_core_t *st, uint8_t slot,
                              uint32_t vbus_mv, uint32_t ibus_ma,
                              uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw) {
    pui_meter_slot_t *ms = meter_slot_ptr(st, slot);
    if (!ms) return;
    if (ms->gmask == 0u) ms->gmask = 0x03u;
    ms->ext_feed = true;
    ms->vbus_mv = vbus_mv;
    ms->ibus_ma = ibus_ma;
    ms->cc1_mv  = cc1_mv;
    ms->cc2_mv  = cc2_mv;
    ms->pwr_mw  = pwr_mw;
}

/* ---- Slot-0 Backward-Compatible Wrappers ---- */

void pui_core_reset_meter_hist(pui_core_t *st) {
    pui_core_reset_meter_hist_slot(st, 0u);
}

void pui_core_push_meter_hist(pui_core_t *st, uint32_t vbus_mv, uint32_t ibus_ma,
                              uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw) {
    pui_core_push_meter_hist_slot(st, 0u, vbus_mv, ibus_ma, cc1_mv, cc2_mv, pwr_mw);
}

void pui_core_prepend_meter_hist(pui_core_t *st,
                                 const uint8_t *ch0, const uint8_t *ch1,
                                 const uint8_t *ch2, const uint8_t *ch3,
                                 const uint8_t *ch4, uint16_t count) {
    pui_core_prepend_meter_hist_slot(st, 0u, ch0, ch1, ch2, ch3, ch4, count);
}

void pui_core_set_meter_meta(pui_core_t *st, const char *model, const char *serial,
                             uint32_t total_hist_s, uint16_t sps, bool streaming,
                             uint32_t energy_mwh, uint32_t charge_mah) {
    pui_core_set_meter_meta_slot(st, 0u, model, serial, total_hist_s, sps,
                                 streaming, energy_mwh, charge_mah);
}

void pui_core_deliver_hist_window(pui_core_t *st, uint32_t end_age_s, uint16_t stride_s,
                                  uint8_t mask, uint8_t n_pts,
                                  const uint8_t *ch0, const uint8_t *ch1,
                                  const uint8_t *ch2, const uint8_t *ch3,
                                  const uint8_t *ch4) {
    pui_core_deliver_hist_window_slot(st, 0u, end_age_s, stride_s, mask, n_pts,
                                      ch0, ch1, ch2, ch3, ch4);
}

void pui_core_feed_meter(pui_core_t *st, uint32_t vbus_mv, uint32_t ibus_ma,
                         uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw) {
    pui_core_feed_meter_slot(st, 0u, vbus_mv, ibus_ma, cc1_mv, cc2_mv, pwr_mw);
}

int pui_core_set_sessions_menu(pui_core_t *st, const pui_sess_row_t *rows, uint8_t count) {
    return pui_core_set_sessions_menu_slot(st, 0u, rows, count);
}

void pui_core_set_archive_mode(pui_core_t *st, bool archive, const char *label,
                               uint32_t total_hist_s) {
    pui_core_set_archive_mode_slot(st, 0u, archive, label, total_hist_s);
}

void pui_core_refresh_graph(pui_core_t *st, bool emit_patch) {
    pui_core_refresh_graph_slot(st, 0u, emit_patch);
}

/* ---- Defaults & Initialization (Strict Attached-Only: ONLY built-in sys) ---- */

static void seed_defaults(pui_core_t *st) {
    st->ico_pulse = pui_core_reg_icon_raw(st, K_ICON_PULSE_24X24);
    st->ico_radio = pui_core_reg_icon_raw(st, K_ICON_RADIO_24X24);

    for (uint8_t k = 0; st->meters && k < st->max_meters; k++) {
        st->meters[k].gmask = 0x03u;
        meter_init_scales(&st->meters[k]);
    }

    /* Built-in Root Tree mount ONLY for sys (zero fake/demo mounts or widgets) */
    pui_emit_fn saved_emit = st->emit;
    st->emit = NULL;

    (void)pui_core_mount(st, "sys", "System", "Board & BLE Status",
                         st->ico_radio, "/sys", "OK", 204u);

    /* /sys canvas screen */
    (void)pui_core_set_screen(st, "/sys",
        "{\"kind\":\"canvas\",\"title\":\"System\",\"btn\":{\"sel\":\"/\"},\"el\":["
        "{\"id\":0,\"type\":\"header\",\"bg\":195,\"fg\":255},"
        "{\"id\":1,\"type\":\"text\",\"font\":\"lg\",\"align\":\"l\",\"fg\":255},"
        "{\"id\":2,\"type\":\"bar\",\"label\":\"RAM\",\"h\":11,\"radial\":1,\"fg\":207,\"warn_lo\":15,\"warn_hi\":85},"
        "{\"id\":3,\"type\":\"card\",\"span\":\"half\",\"label\":\"UPTIME\",\"fg\":204,\"bg\":193},"
        "{\"id\":4,\"type\":\"card\",\"span\":\"half\",\"label\":\"LINK\",\"fg\":252,\"bg\":193},"
        "{\"id\":5,\"type\":\"footer\",\"fg\":234}]}",
        "{\"t\":[[0,\"BTGW READY\",255],[1,\"Gateway\",255],[3,\"0m\",\"BLE PUI\"],[4,\"IDLE\",\"0x0000\"],[5,\"SEL:Root  UP/DN:Nav\",234]],"
        "\"b\":[[2,42,207,\"42%\"]]}");

    /* Fallback Home Deck widget shown ONLY when zero device widgets are attached */
    (void)pui_core_set_widget(st, "sys", "status", "BTGW RAM", "bar",
        st->ico_radio, "/sys",
        "{\"el\":[{\"id\":0,\"type\":\"bar\",\"fg\":207}]}",
        "{\"b\":[[0,42,207,\"42% No devices\"]]}");

    st->deck_custom = false;
    sync_auto_deck(st);

    st->emit = saved_emit;
    st->tree_rev = 1u;
}

void pui_core_deinit(pui_core_t *st) {
    if (!st) return;
    for (size_t i = 0; st->screens && i < st->max_screens; i++) {
        pui_screen_free_bufs(st, &st->screens[i]);
        st->screens[i].used = false;
    }
    for (size_t i = 0; st->widgets && i < st->max_widgets; i++) {
        pui_widget_free_bufs(st, &st->widgets[i]);
        st->widgets[i].used = false;
    }
#if !(defined(PEX_TARGET_h3) || defined(PEX_TARGET_m33) || defined(PEX_TARGET_c5) || \
      defined(PEX_TARGET_c6) || defined(PEX_TARGET_m0p))
    if (st->own_bufs) {
        free(st->screens);
        free(st->widgets);
        free(st->meters);
    }
#endif
    st->screens = NULL;
    st->widgets = NULL;
    st->meters = NULL;
    st->max_screens = 0u;
    st->max_widgets = 0u;
    st->max_meters = 0u;
    st->own_bufs = false;
    st->alloc_fn = NULL;
    st->free_fn = NULL;
    st->alloc_ctx = NULL;
}

void pui_core_init_ext(pui_core_t *st, const pui_core_bufs_t *bufs,
                       pui_emit_fn emit, pui_deck_save_fn on_deck_save, void *ctx) {
    if (!st) return;
    memset(st, 0, sizeof *st);
    if (bufs) {
        st->screens     = bufs->screens;
        st->max_screens = bufs->screens ? bufs->max_screens : 0u;
        st->widgets     = bufs->widgets;
        st->max_widgets = bufs->widgets ? bufs->max_widgets : 0u;
        uint8_t mm = bufs->meters ? bufs->max_meters : 0u;
        if (mm > PUI_MAX_METERS) mm = PUI_MAX_METERS;
        st->meters     = (mm > 0u) ? bufs->meters : NULL;
        st->max_meters = mm;
        st->alloc_fn   = bufs->alloc_fn;
        st->free_fn    = bufs->free_fn;
        st->alloc_ctx  = bufs->alloc_ctx;
        if (st->screens && st->max_screens > 0u) {
            memset(st->screens, 0, (size_t)st->max_screens * sizeof(*st->screens));
        }
        if (st->widgets && st->max_widgets > 0u) {
            memset(st->widgets, 0, (size_t)st->max_widgets * sizeof(*st->widgets));
        }
        if (st->meters && st->max_meters > 0u) {
            memset(st->meters, 0, (size_t)st->max_meters * sizeof(*st->meters));
        }
    }
#if !(defined(PEX_TARGET_h3) || defined(PEX_TARGET_m33) || defined(PEX_TARGET_c5) || \
      defined(PEX_TARGET_c6) || defined(PEX_TARGET_m0p))
    if (!st->alloc_fn) {
        st->alloc_fn  = pui_host_alloc;
        st->free_fn   = pui_host_free;
        st->alloc_ctx = NULL;
    }
#endif
    st->emit = emit;
    st->on_deck_save = on_deck_save;
    st->cb_ctx = ctx;
    st->ble_mtu = 23u;
    seed_defaults(st);
}

void pui_core_init(pui_core_t *st, pui_emit_fn emit, pui_deck_save_fn on_deck_save, void *ctx) {
    if (!st) return;
#if defined(PEX_TARGET_h3) || defined(PEX_TARGET_m33) || defined(PEX_TARGET_c5) || \
    defined(PEX_TARGET_c6) || defined(PEX_TARGET_m0p)
    pui_core_init_ext(st, NULL, emit, on_deck_save, ctx);
#else
    pui_core_bufs_t bufs;
    memset(&bufs, 0, sizeof bufs);
    bufs.screens     = (pui_screen_t *)calloc(PUI_MAX_SCREENS, sizeof(pui_screen_t));
    bufs.max_screens = bufs.screens ? PUI_MAX_SCREENS : 0u;
    bufs.widgets     = (pui_widget_t *)calloc(PUI_MAX_WIDGETS, sizeof(pui_widget_t));
    bufs.max_widgets = bufs.widgets ? PUI_MAX_WIDGETS : 0u;
    bufs.meters      = (pui_meter_slot_t *)calloc(PUI_MAX_METERS, sizeof(pui_meter_slot_t));
    bufs.max_meters  = bufs.meters ? PUI_MAX_METERS : 0u;
    bufs.alloc_fn    = pui_host_alloc;
    bufs.free_fn     = pui_host_free;
    pui_core_init_ext(st, &bufs, emit, on_deck_save, ctx);
    st->own_bufs = true;
#endif
}

void pui_core_set_act_handler(pui_core_t *st, pui_act_fn on_act, void *ctx) {
    if (!st) return;
    st->on_act = on_act;
    st->act_ctx = ctx;
}

void pui_core_set_hist_req_handler(pui_core_t *st, pui_hist_req_fn fn, void *ctx) {
    if (!st) return;
    st->hist_req = fn;
    st->hist_req_ctx = ctx;
}

void pui_core_set_hist_req_slot_handler(pui_core_t *st, pui_hist_req_slot_fn fn, void *ctx) {
    if (!st) return;
    st->hist_req_slot = fn;
    st->hist_req_ctx = ctx;
}

void pui_core_set_sessions_req_handler(pui_core_t *st, pui_sessions_req_fn req_fn,
                                       pui_session_sel_fn sel_fn, void *ctx) {
    if (!st) return;
    st->sessions_req = req_fn;
    st->session_sel = sel_fn;
    st->sessions_ctx = ctx;
}

void pui_core_set_sessions_req_slot_handler(pui_core_t *st, pui_sessions_req_slot_fn req_fn,
                                            pui_session_sel_slot_fn sel_fn, void *ctx) {
    if (!st) return;
    st->sessions_req_slot = req_fn;
    st->session_sel_slot = sel_fn;
    st->sessions_ctx = ctx;
}

void pui_core_set_watch_diag_handler(pui_core_t *st, pui_watch_diag_fn fn, void *ctx) {
    if (!st) return;
    st->on_watch_diag = fn;
    st->watch_diag_ctx = ctx;
}

size_t pui_core_format_watch_diag(const pui_watch_diag_t *diag, char *out, size_t cap) {
    if (!out || cap == 0u) return 0u;
    out[0] = '\0';
    if (!diag) return append_s(out, cap, 0u, "{}");
    size_t o = 0u;
    char num[192];
    snprintf(num, sizeof num, "{\"reports\":%lu,\"tr\":", (unsigned long)diag->reports);
    o = append_s(out, cap, o, num);
    o = append_jstr(out, cap, o, diag->tr);
    snprintf(num, sizeof num,
             ",\"rtt_avg_ms\":%u,\"rtt_max_ms\":%u,\"rtt_n\":%u,"
             "\"draw_max_ms\":%u,\"heap_free\":%lu,"
             "\"err_parse\":%u,\"err_tx\":%u,\"err_timeout\":%u,\"last_err\":",
             (unsigned)diag->rtt_avg_ms,
             (unsigned)diag->rtt_max_ms,
             (unsigned)diag->rtt_n,
             (unsigned)diag->draw_max_ms,
             (unsigned long)diag->heap_free,
             (unsigned)diag->err_parse,
             (unsigned)diag->err_tx,
             (unsigned)diag->err_timeout);
    o = append_s(out, cap, o, num);
    o = append_jstr(out, cap, o, diag->last_err);
    o = append_s(out, cap, o, "}");
    return o;
}

/* ---- Root Menu & Home Deck Serialization ---- */

static size_t build_root_menu_schema(const pui_core_t *st, char *out, size_t cap) {
    size_t o = 0;
    o = append_s(out, cap, o, "{\"kind\":\"menu\",\"title\":\"BTGW Root\",\"icon_mode\":\"left\",\"rows\":[");
    bool first = true;
    uint32_t row_id = 0;
    for (size_t i = 0; i < PUI_MAX_MOUNTS; i++) {
        const pui_mount_t *m = &st->mounts[i];
        if (!m->used) continue;
        char item[200];
        size_t io = 0;
        char head[48];
        snprintf(head, sizeof head, "{\"id\":%lu,\"title\":", (unsigned long)row_id++);
        io = append_s(item, sizeof item, io, head);
        io = append_jstr(item, sizeof item, io, m->title);
        if (m->sub[0]) {
            io = append_s(item, sizeof item, io, ",\"sub\":");
            io = append_jstr(item, sizeof item, io, m->sub);
        }
        char mid[64];
        snprintf(mid, sizeof mid, ",\"icon\":%lu,\"open\":", (unsigned long)m->icon);
        io = append_s(item, sizeof item, io, mid);
        io = append_jstr(item, sizeof item, io, m->path);
        if (m->badge[0]) {
            io = append_s(item, sizeof item, io, ",\"badge\":");
            io = append_jstr(item, sizeof item, io, m->badge);
            char bc[24];
            snprintf(bc, sizeof bc, ",\"bc\":%u", (unsigned)m->badge_col);
            io = append_s(item, sizeof item, io, bc);
        }
        io = append_s(item, sizeof item, io, "}");
        if (o + io + (first ? 0u : 1u) + 4u >= cap) break;
        if (!first) o = append_s(out, cap, o, ",");
        first = false;
        o = append_s(out, cap, o, item);
    }
    o = append_s(out, cap, o, "]}");
    return o;
}

static size_t format_deck_items_json(const pui_deck_item_t *items, uint8_t len,
                                     char *out, size_t cap) {
    size_t o = 0;
    o = append_s(out, cap, o, "[");
    for (uint8_t i = 0; i < len; i++) {
        if (i > 0u) o = append_s(out, cap, o, ",");
        o = append_s(out, cap, o, "[");
        o = append_jstr(out, cap, o, items[i].mod);
        o = append_s(out, cap, o, ",");
        o = append_jstr(out, cap, o, items[i].wid);
        o = append_s(out, cap, o, "]");
    }
    o = append_s(out, cap, o, "]");
    return o;
}

bool pui_core_load_deck_json(pui_core_t *st, const char *deck_json) {
    if (!st || !deck_json) return false;
    const char *p = skip_ws(deck_json);
    if (*p != '[') return false;
    p++;
    pui_deck_item_t next[PUI_MAX_DECK];
    uint8_t n = 0;
    while (*p && n < PUI_MAX_DECK) {
        p = skip_ws(p);
        if (*p == ']') break;
        if (*p == ',') { p++; continue; }
        if (*p != '[') return false;
        p = skip_ws(p + 1);
        if (*p != '"') return false;
        const char *ms = ++p;
        while (*p && *p != '"') p++;
        size_t ml = (size_t)(p - ms);
        if (*p != '"') return false;
        p = skip_ws(p + 1);
        if (*p != ',') return false;
        p = skip_ws(p + 1);
        if (*p != '"') return false;
        const char *ws = ++p;
        while (*p && *p != '"') p++;
        size_t wl = (size_t)(p - ws);
        if (*p != '"') return false;
        p = skip_ws(p + 1);
        if (*p != ']') return false;
        p++;
        if (ml > 0u && wl > 0u) {
            size_t cm = ml < sizeof(next[n].mod) - 1u ? ml : sizeof(next[n].mod) - 1u;
            size_t cw = wl < sizeof(next[n].wid) - 1u ? wl : sizeof(next[n].wid) - 1u;
            memcpy(next[n].mod, ms, cm);
            next[n].mod[cm] = '\0';
            memcpy(next[n].wid, ws, cw);
            next[n].wid[cw] = '\0';
            n++;
        }
    }
    if (n == 0u) {
        /* Empty deck restores automatic attached-only mode */
        st->deck_custom = false;
        sync_auto_deck(st);
        return true;
    }
    memcpy(st->deck, next, sizeof(next[0]) * n);
    st->deck_len = n;
    st->deck_custom = true;
    return true;
}

/* Parse optional have: [["mod","wid",hash], ...] lookup */
static uint32_t find_have_widget_hash(const char *params, const char *mod, const char *wid) {
    const char *arr = json_find_key(params, "have");
    if (!arr || *arr != '[') return 0u;
    const char *p = arr + 1;
    while (*p) {
        p = skip_ws(p);
        if (*p == ']') break;
        if (*p == ',') { p++; continue; }
        if (*p != '[') { p = skip_val(p); continue; }
        p = skip_ws(p + 1);
        char m[24] = {0}, w[24] = {0};
        uint32_t h = 0;
        if (*p == '"') {
            const char *s = ++p;
            while (*p && *p != '"') p++;
            size_t n = (size_t)(p - s);
            if (n >= sizeof m) n = sizeof m - 1u;
            memcpy(m, s, n);
            if (*p == '"') p++;
        }
        p = skip_ws(p);
        if (*p == ',') p = skip_ws(p + 1);
        if (*p == '"') {
            const char *s = ++p;
            while (*p && *p != '"') p++;
            size_t n = (size_t)(p - s);
            if (n >= sizeof w) n = sizeof w - 1u;
            memcpy(w, s, n);
            if (*p == '"') p++;
        }
        p = skip_ws(p);
        if (*p == ',') {
            p = skip_ws(p + 1);
            h = pui_parse_u32(p, NULL);
        }
        while (*p && *p != ']') p++;
        if (*p == ']') p++;
        if (strcmp(m, mod) == 0 && strcmp(w, wid) == 0) return h;
    }
    return 0u;
}

/* Freestanding substring search (PEX modules link with -nostdlib) */
static const char *pui_find_sub(const char *hay, const char *ndl) {
    if (!hay || !ndl || !ndl[0]) return NULL;
    size_t nlen = strlen(ndl);
    for (const char *p = hay; *p; p++) {
        if (*p == ndl[0] && strncmp(p, ndl, nlen) == 0) return p;
    }
    return NULL;
}

/* Strip ,"g":[...] sparkline array from widget vals JSON when cold-boot pui.home is tight */
static void strip_widget_graph_vals(const char *vals, char *out, size_t cap) {
    if (!vals || !out || cap == 0u) return;
    const char *gk = pui_find_sub(vals, ",\"g\":");
    if (!gk) {
        snprintf(out, cap, "%s", vals);
        return;
    }
    const char *gval_end = skip_val(gk + 5);
    size_t pre = (size_t)(gk - vals);
    size_t post = strlen(gval_end);
    if (pre + post + 1u >= cap) {
        snprintf(out, cap, "%s", vals);
        return;
    }
    memcpy(out, vals, pre);
    memcpy(out + pre, gval_end, post + 1u);
}

static size_t format_home_item(const pui_widget_t *w, bool hit, bool compact_g, bool omit_s,
                               char *out, size_t cap) {
    size_t o = 0;
    o = append_s(out, cap, o, "{\"mod\":");
    o = append_jstr(out, cap, o, w->mod);
    o = append_s(out, cap, o, ",\"wid\":");
    o = append_jstr(out, cap, o, w->wid);
    o = append_s(out, cap, o, ",\"title\":");
    o = append_jstr(out, cap, o, w->title);
    o = append_s(out, cap, o, ",\"target\":");
    o = append_jstr(out, cap, o, w->target);
    char meta[72];
    if (hit) {
        snprintf(meta, sizeof meta, ",\"icon\":%lu,\"hit\":true,\"hash\":%lu",
                 (unsigned long)w->icon, (unsigned long)w->hash);
    } else if (omit_s) {
        snprintf(meta, sizeof meta, ",\"icon\":%lu", (unsigned long)w->icon);
    } else {
        snprintf(meta, sizeof meta, ",\"icon\":%lu,\"hash\":%lu",
                 (unsigned long)w->icon, (unsigned long)w->hash);
    }
    o = append_s(out, cap, o, meta);
    if (!hit && !omit_s) {
        o = append_s(out, cap, o, ",\"s\":");
        o = append_s(out, cap, o, pui_s(w->schema));
    }
    char vbuf[PUI_W_VALS_MAX];
    const char *vptr = pui_vals_s(w->vals);
    if (compact_g) {
        strip_widget_graph_vals(vptr, vbuf, sizeof vbuf);
        vptr = vbuf;
    }
    if (vptr && vptr[0] && strcmp(vptr, "{}") != 0) {
        o = append_s(out, cap, o, ",\"v\":");
        o = append_s(out, cap, o, vptr);
    } else {
        o = append_s(out, cap, o, ",\"v\":{}");
    }
    o = append_s(out, cap, o, "}");
    return o;
}

static size_t build_home_response(pui_core_t *st, const char *params,
                                  const pui_deck_item_t *eff, uint8_t eff_n,
                                  bool compact_g, bool enforce_budget, size_t budget_cap,
                                  char *reply, size_t cap, bool count_stats) {
    char deck_str[256];
    format_deck_items_json(eff, eff_n, deck_str, sizeof deck_str);
    size_t o = 0;
    o = append_s(reply, cap, o, "{\"deck\":");
    o = append_s(reply, cap, o, deck_str);
    o = append_s(reply, cap, o, ",\"items\":[");
    bool first = true;
    size_t limit = (enforce_budget && budget_cap < cap) ? budget_cap : cap;

    for (uint8_t i = 0; i < eff_n; i++) {
        pui_widget_t *w = find_widget(st, eff[i].mod, eff[i].wid);
        if (!w) continue;
        uint32_t have = find_have_widget_hash(params, w->mod, w->wid);
        bool hit = (have != 0u && have == w->hash);

        char item[768];
        size_t ilen = format_home_item(w, hit, compact_g, false, item, sizeof item);
        size_t sep = first ? 0u : 1u;
        size_t rem_items = (size_t)(eff_n - 1u - i);
        size_t reserve = rem_items * 120u;

        if (enforce_budget && !hit && (o + sep + ilen + reserve + 3u > limit)) {
            /* Budget tight with remaining devices: omit large schema on overflow item */
            ilen = format_home_item(w, false, true, true, item, sizeof item);
        }
        if (enforce_budget && (o + sep + ilen + 3u > limit)) {
            break;
        }
        if (count_stats) {
            if (hit) st->cache_hits++;
            else st->cache_misses++;
        }
        if (!first) o = append_s(reply, cap, o, ",");
        first = false;
        o = append_s(reply, cap, o, item);
    }
    o = append_s(reply, cap, o, "]}");
    return o;
}

/* ---- Focus Lease, Delta Hash Dedup & Meter Deadband Helpers ---- */

void pui_core_set_now_ms(pui_core_t *st, uint32_t now_ms) {
    if (!st) return;
    st->now_ms = now_ms;
    st->has_now_ms = true;
}

static void focus_arm(pui_core_t *st, uint32_t ttl_s) {
    if (!st) return;
    if (ttl_s == 0u) ttl_s = PUI_FOCUS_DEFAULT_TTL_S;
    if (ttl_s > 3600u) ttl_s = 3600u;
    st->stream_armed = true;
    st->focus_ttl_ms = ttl_s * 1000u;
    if (st->has_now_ms) {
        st->focus_expire_ms = st->now_ms + st->focus_ttl_ms;
        st->focus_pending_anchor = false;
    } else {
        st->focus_pending_anchor = true;
    }
}

static void focus_refresh(pui_core_t *st) {
    if (!st || !st->stream_armed) return;
    if (st->focus_ttl_ms == 0u) st->focus_ttl_ms = PUI_FOCUS_DEFAULT_TTL_S * 1000u;
    if (st->has_now_ms) {
        st->focus_expire_ms = st->now_ms + st->focus_ttl_ms;
        st->focus_pending_anchor = false;
    } else {
        st->focus_pending_anchor = true;
    }
}

static void focus_clear(pui_core_t *st) {
    if (!st) return;
    st->stream_armed = false;
    st->focus_pending_anchor = false;
    st->focus_expire_ms = 0u;
}

static bool focus_is_active_tick(pui_core_t *st, uint32_t uptime_ms) {
    if (!st || !st->stream_armed) return false;
    if (st->ble_peer[0] != '\0') return true;
    if (st->focus_pending_anchor) {
        uint32_t ttl = st->focus_ttl_ms ? st->focus_ttl_ms : (PUI_FOCUS_DEFAULT_TTL_S * 1000u);
        st->focus_expire_ms = uptime_ms + ttl;
        st->focus_pending_anchor = false;
        return true;
    }
    if ((int32_t)(uptime_ms - st->focus_expire_ms) >= 0) {
        st->stream_armed = false;
        return false;
    }
    return true;
}

static bool focus_is_armed(const pui_core_t *st) {
    if (!st || !st->stream_armed) return false;
    if (st->ble_peer[0] != '\0') return true;
    if (!st->focus_pending_anchor && st->has_now_ms &&
        (int32_t)(st->now_ms - st->focus_expire_ms) >= 0) {
        return false;
    }
    return true;
}

static bool emit_patch_dedup(pui_core_t *st, uint32_t *hash_slot, const char *patch) {
    if (!st || !st->emit || !patch) return false;
    uint32_t h = pui_fnv1a(patch, strlen(patch));
    if (hash_slot && *hash_slot == h) return false;
    if (hash_slot) *hash_slot = h;
    st->patches_sent++;
    st->emit("pui.patch", patch, st->cb_ctx);
    return true;
}

static bool meter_should_emit(const pui_meter_slot_t *ms, uint32_t now_ms) {
    if (!ms) return false;
    if (!ms->has_last_tx) return true;
    uint32_t dv = (ms->vbus_mv >= ms->last_tx_vbus_mv)
                ? (ms->vbus_mv - ms->last_tx_vbus_mv)
                : (ms->last_tx_vbus_mv - ms->vbus_mv);
    uint32_t di = (ms->ibus_ma >= ms->last_tx_ibus_ma)
                ? (ms->ibus_ma - ms->last_tx_ibus_ma)
                : (ms->last_tx_ibus_ma - ms->ibus_ma);
    if (dv >= PUI_METER_DEADBAND_MV || di >= PUI_METER_DEADBAND_MA) return true;
    if ((uint32_t)(now_ms - ms->last_tx_ms) >= PUI_METER_HEARTBEAT_MS) return true;
    return false;
}

static void meter_mark_tx(pui_meter_slot_t *ms, uint32_t now_ms) {
    if (!ms) return;
    ms->last_tx_vbus_mv = ms->vbus_mv;
    ms->last_tx_ibus_ma = ms->ibus_ma;
    ms->last_tx_ms = now_ms;
    ms->has_last_tx = true;
}

/* ---- Periodic 1 Hz Tick ---- */

void pui_core_tick(pui_core_t *st, uint32_t uptime_ms, uint32_t heap_pct,
                   const char *wifi_label, bool emit_patches) {
    if (!st) return;
    st->tick_count++;
    if (st->has_now_ms) st->now_ms = uptime_ms;
    if (heap_pct > 100u) heap_pct = 100u;

    /* Advance 5-channel circular history ONLY for mounted live meters feeding real telemetry */
    bool pushed[PUI_MAX_METERS] = { false };
    uint8_t qpts_g[PUI_MAX_METERS][PUI_DEMO_CHANS];
    uint8_t qpts_w[PUI_MAX_METERS][PUI_DEMO_CHANS];
    for (uint8_t k = 0; st->meters && k < st->max_meters; k++) {
        pui_meter_slot_t *ms = &st->meters[k];
        if (ms->mounted && ms->ext_feed && !ms->archive_mode) {
            qpts_g[k][0] = pui_core_quant_meter_slot_raw(ms, 0u, ms->vbus_mv);
            qpts_g[k][1] = pui_core_quant_meter_slot_raw(ms, 1u, ms->ibus_ma);
            qpts_g[k][2] = pui_core_quant_meter_slot_raw(ms, 2u, ms->cc1_mv);
            qpts_g[k][3] = pui_core_quant_meter_slot_raw(ms, 3u, ms->cc2_mv);
            qpts_g[k][4] = pui_core_quant_meter_slot_raw(ms, 4u, ms->pwr_mw);
            qpts_w[k][0] = pui_core_quant_meter_ch(0u, ms->vbus_mv);
            qpts_w[k][1] = pui_core_quant_meter_ch(1u, ms->ibus_ma);
            qpts_w[k][2] = pui_core_quant_meter_ch(2u, ms->cc1_mv);
            qpts_w[k][3] = pui_core_quant_meter_ch(3u, ms->cc2_mv);
            qpts_w[k][4] = pui_core_quant_meter_ch(4u, ms->pwr_mw);
            if (ms->total_hist_s > 0u) ms->total_hist_s++;
            meter_hist_push_eng(ms, ms->vbus_mv, ms->ibus_ma, ms->cc1_mv, ms->cc2_mv, ms->pwr_mw);
            refresh_meter_graph_vals(st, k);
            pushed[k] = true;
        }
    }

    /* Update /sys and sys/status widget */
    unsigned mins = (unsigned)(uptime_ms / 60000u);
    unsigned secs = (unsigned)((uptime_ms / 1000u) % 60u);
    uint8_t hcol = (heap_pct >= 85u) ? 240u : (heap_pct >= 65u) ? 252u : 207u;
    const char *wlbl = (wifi_label && wifi_label[0]) ? wifi_label : "OK";
    uint8_t n_devs = count_device_widgets(st);

    pui_screen_t *sys_sc = find_screen(st, "/sys");
    if (sys_sc) {
        snprintf(s_fmt_buf, PUI_VALS_MAX,
                 "{\"t\":[[0,\"BTGW %s\",255],[1,\"%um %02us\",255],"
                 "[3,\"%um\",\"Uptime\"],[4,\"%s\",\"%s\"],"
                 "[5,\"SEL:Root  UP/DN:Nav\",234]],"
                 "\"b\":[[2,%u,%u,\"%u%%\"]]}",
                 wlbl, mins, secs, mins,
                 st->ble_peer[0] ? "BLE" : "WS",
                 st->ble_peer[0] ? "Peer" : "Ready",
                 (unsigned)heap_pct, (unsigned)hcol, (unsigned)heap_pct);
        (void)pui_vals_set(st, &sys_sc->vals, &sys_sc->vals_cap, s_fmt_buf, PUI_VALS_MAX);
    }
    pui_widget_t *sys_w = find_widget(st, "sys", "status");
    if (sys_w) {
        if (n_devs == 0u) {
            snprintf(s_fmt_buf, PUI_W_VALS_MAX,
                     "{\"b\":[[0,%u,%u,\"%u%% No devices\"]]}",
                     (unsigned)heap_pct, (unsigned)hcol, (unsigned)heap_pct);
        } else {
            snprintf(s_fmt_buf, PUI_W_VALS_MAX,
                     "{\"b\":[[0,%u,%u,\"%u%% · %s\"]]}",
                     (unsigned)heap_pct, (unsigned)hcol, (unsigned)heap_pct, wlbl);
        }
        (void)pui_vals_set(st, &sys_w->vals, &sys_w->vals_cap, s_fmt_buf, PUI_W_VALS_MAX);
    }

    if (!emit_patches || !st->emit || !focus_is_active_tick(st, uptime_ms)) return;

    uint8_t mslot = 0u;
    const char *msub = NULL;
    if (parse_meter_path(st->active_path, &mslot, &msub) &&
        st->meters && mslot < st->max_meters && pushed[mslot]) {
        pui_meter_slot_t *ms = &st->meters[mslot];
        if (is_meter_live_preview_sub(msub)) {
            if (meter_should_emit(ms, uptime_ms)) {
                uint8_t m = ms->gmask ? ms->gmask : 0x03u;
                char g_part[140];
                size_t o = 0;
                o = append_s(g_part, sizeof g_part, o, "[");
                bool first = true;
                for (uint8_t ch = 0; ch < PUI_DEMO_CHANS; ch++) {
                    if (!(m & (1u << ch))) continue;
                    char b[8], item[24];
                    pui_b64_encode(&qpts_g[mslot][ch], 1u, b, sizeof b);
                    snprintf(item, sizeof item, "%s[2,%u,\"%s\"]", first ? "" : ",", (unsigned)ch, b);
                    o = append_s(g_part, sizeof g_part, o, item);
                    first = false;
                }
                o = append_s(g_part, sizeof g_part, o, "]");
                char patch[280];
                snprintf(patch, sizeof patch,
                         "{\"p\":\"/meter/m_%u\",\"t\":[[1,\"%u.%02uV %u.%02uA\",255]],"
                         "\"gtot\":%lu,\"g\":%s}",
                         (unsigned)mslot,
                         (unsigned)(ms->vbus_mv / 1000u), (unsigned)((ms->vbus_mv % 1000u) / 10u),
                         (unsigned)(ms->ibus_ma / 1000u), (unsigned)((ms->ibus_ma % 1000u) / 10u),
                         (unsigned long)effective_hist_total(ms), g_part);
                pui_screen_t *gsc = find_screen(st, st->active_path);
                if (emit_patch_dedup(st, gsc ? &gsc->last_patch_hash : NULL, patch)) {
                    meter_mark_tx(ms, uptime_ms);
                }
            }
        } else if (strcmp(msub, "/info") == 0) {
            if (meter_should_emit(ms, uptime_ms)) {
                pui_screen_t *is = find_screen(st, st->active_path);
                const char *iv = is ? pui_vals_s(is->vals) : "";
                if (is && iv[0] == '{' && iv[1] != '}') {
                    char patch[PUI_VALS_MAX + 48];
                    snprintf(patch, sizeof patch, "{\"p\":\"%s\",%s", is->path, iv + 1);
                    if (emit_patch_dedup(st, &is->last_patch_hash, patch)) {
                        meter_mark_tx(ms, uptime_ms);
                    }
                }
            }
        }
    } else if (strcmp(st->active_path, "/sys") == 0) {
        char patch[220];
        snprintf(patch, sizeof patch,
                 "{\"p\":\"/sys\",\"t\":[[1,\"%um %02us\",255],[3,\"%um\",\"Uptime\"]],"
                 "\"b\":[[2,%u,%u,\"%u%%\"]]}",
                 mins, secs, mins,
                 (unsigned)heap_pct, (unsigned)hcol, (unsigned)heap_pct);
        (void)emit_patch_dedup(st, sys_sc ? &sys_sc->last_patch_hash : NULL, patch);
    } else if (st->home_active) {
        if (!st->deck_custom) sync_auto_deck(st);
        char patch[260];
        for (uint8_t i = 0; i < st->deck_len; i++) {
            const char *mod = st->deck[i].mod;
            const char *wid = st->deck[i].wid;
            if (strcmp(mod, "meter") == 0 && wid[0] == 'm' && wid[1] == '_' &&
                wid[2] >= '0' && st->meters &&
                (unsigned)(wid[2] - '0') < st->max_meters && wid[3] == '\0') {
                uint8_t k = (uint8_t)(wid[2] - '0');
                if (pushed[k]) {
                    pui_meter_slot_t *ms = &st->meters[k];
                    if (!meter_should_emit(ms, uptime_ms)) continue;
                    char b0[8], b1[8], elapsed[20], wh_s[16];
                    pui_b64_encode(&qpts_w[k][0], 1u, b0, sizeof b0);
                    pui_b64_encode(&qpts_w[k][1], 1u, b1, sizeof b1);
                    pui_core_fmt_elapsed_dhms(effective_hist_total(ms), elapsed, sizeof elapsed);
                    pui_core_fmt_wh(ms->energy_mwh, wh_s, sizeof wh_s);
                    snprintf(patch, sizeof patch,
                             "{\"w\":[\"meter\",\"m_%u\"],"
                             "\"t\":[[0,\"%u.%02uV %u.%02uA\",255],[1,\"%s\"],[2,\"%s\",252]],"
                             "\"g\":[[1,0,\"%s\"],[1,1,\"%s\"]]}",
                             (unsigned)k,
                             (unsigned)(ms->vbus_mv / 1000u), (unsigned)((ms->vbus_mv % 1000u) / 10u),
                             (unsigned)(ms->ibus_ma / 1000u), (unsigned)((ms->ibus_ma % 1000u) / 10u),
                             elapsed, wh_s, b0, b1);
                    pui_widget_t *mw = find_widget(st, mod, wid);
                    if (emit_patch_dedup(st, mw ? &mw->last_patch_hash : NULL, patch)) {
                        meter_mark_tx(ms, uptime_ms);
                    }
                }
            } else if (strcmp(mod, "sys") == 0 && strcmp(wid, "status") == 0 && sys_w) {
                const char *swv = pui_vals_s(sys_w->vals);
                if (swv[0] == '{' && swv[1] != '}') {
                    snprintf(patch, sizeof patch,
                             "{\"w\":[\"sys\",\"status\"],%s", swv + 1);
                    (void)emit_patch_dedup(st, &sys_w->last_patch_hash, patch);
                }
            }
        }
    }
}

/* ---- RPC Dispatch ---- */

int pui_core_dispatch(pui_core_t *st, const char *op, const char *params,
                      char *reply, size_t cap) {
    if (!st || !op || !reply || cap < 64u) return -1;
    if (!params || !params[0]) params = "{}";

    if (strcmp(op, "pui.status") == 0) {
        int nm = 0, nw = 0, ni = 0, ns = 0;
        for (size_t i = 0; i < PUI_MAX_MOUNTS; i++) if (st->mounts[i].used) nm++;
        for (size_t i = 0; st->widgets && i < st->max_widgets; i++) if (st->widgets[i].used) nw++;
        for (size_t i = 0; i < PUI_MAX_ICONS; i++) if (st->icons[i].used) ni++;
        for (size_t i = 0; st->screens && i < st->max_screens; i++) if (st->screens[i].used) ns++;
        char wjson[288];
        pui_core_format_watch_diag(&st->watch_diag, wjson, sizeof wjson);
        int sn = snprintf(reply, cap,
            "{\"proto\":1,\"ble_registered\":%s,\"ble_peer\":\"%s\",\"ble_mtu\":%u,"
            "\"ble_sub_mode\":%d,\"ble_rx_msgs\":%lu,\"ble_tx_msgs\":%lu,"
            "\"mounts\":%d,\"screens\":%d,\"widgets\":%d,\"deck_len\":%u,\"icons\":%d,"
            "\"tree_rev\":%lu,\"active_path\":\"%s\",\"home_active\":%s,"
            "\"cache_hits\":%lu,\"cache_misses\":%lu,\"patches_sent\":%lu,"
            "\"watch\":%s}",
            st->ble_registered ? "true" : "false",
            st->ble_peer,
            (unsigned)st->ble_mtu,
            st->ble_sub_mode,
            (unsigned long)st->ble_rx_msgs,
            (unsigned long)st->ble_tx_msgs,
            nm, ns, nw, (unsigned)st->deck_len, ni,
            (unsigned long)st->tree_rev,
            st->active_path,
            st->home_active ? "true" : "false",
            (unsigned long)st->cache_hits,
            (unsigned long)st->cache_misses,
            (unsigned long)st->patches_sent,
            wjson);
        if (sn < 0 || (size_t)sn >= cap) return -2;
        return sn;
    }

    if (strcmp(op, "pui.open") == 0) {
        char path[40] = "/";
        (void)json_get_str(params, "path", path, sizeof path);
        if (!path[0]) snprintf(path, sizeof path, "/");
        uint32_t have = 0u;
        (void)json_get_u32(params, "have", &have);
        bool stream = true;
        (void)json_get_bool(params, "stream", &stream);
        uint32_t ttl_s = PUI_FOCUS_DEFAULT_TTL_S;
        (void)json_get_u32(params, "ttl_s", &ttl_s);

        if (stream) {
            st->home_active = false;
            snprintf(st->active_path, sizeof st->active_path, "%s", path);
            focus_arm(st, ttl_s);
            pui_screen_t *asc = find_screen(st, path);
            if (asc) asc->last_patch_hash = 0u;
            uint8_t ms_open = 0u;
            if (parse_meter_path(path, &ms_open, NULL) &&
                st->meters && ms_open < st->max_meters) {
                st->meters[ms_open].has_last_tx = false;
            }
        }

        if (strcmp(path, "/") == 0) {
            char root_schema[PUI_SCHEMA_MAX];
            build_root_menu_schema(st, root_schema, sizeof root_schema);
            uint32_t hash = pui_fnv1a(root_schema, strlen(root_schema));
            bool hit = (have != 0u && have == hash);
            if (hit) {
                st->cache_hits++;
                return snprintf(reply, cap,
                    "{\"hit\":true,\"path\":\"/\",\"hash\":%lu,\"v\":{}}",
                    (unsigned long)hash);
            }
            st->cache_misses++;
            return snprintf(reply, cap,
                "{\"hit\":false,\"path\":\"/\",\"hash\":%lu,\"s\":%s,\"v\":{}}",
                (unsigned long)hash, root_schema);
        }

        uint8_t mslot = 0u;
        const char *msub = NULL;
        int8_t ych = -1;
        if (parse_meter_path(path, &mslot, &msub)) {
            if (parse_meter_scale_sub(msub, &ych)) {
                const pui_meter_slot_t *ms = meter_slot_cptr(st, mslot);
                if (!ms || !ms->mounted) return -11;
                char dyn_schema[640], dyn_vals[320];
                build_meter_scale_submenu(ms, mslot, ych, dyn_schema, sizeof dyn_schema,
                                          dyn_vals, sizeof dyn_vals);
                uint32_t hash = pui_fnv1a(dyn_schema, strlen(dyn_schema));
                bool hit = (have != 0u && have == hash);
                if (hit) {
                    st->cache_hits++;
                    return snprintf(reply, cap,
                        "{\"hit\":true,\"path\":\"%s\",\"hash\":%lu,\"v\":%s}",
                        path, (unsigned long)hash, dyn_vals);
                }
                st->cache_misses++;
                return snprintf(reply, cap,
                    "{\"hit\":false,\"path\":\"%s\",\"hash\":%lu,\"s\":%s,\"v\":%s}",
                    path, (unsigned long)hash, dyn_schema, dyn_vals);
            }
            if (strcmp(msub, "/sessions") == 0 || strncmp(msub, "/sessions/p", 11) == 0) {
                if (st->sessions_req_slot) {
                    st->sessions_req_slot(st, mslot, st->sessions_ctx);
                } else if (mslot == 0u && st->sessions_req) {
                    st->sessions_req(st, st->sessions_ctx);
                }
            }
        }

        pui_screen_t *sc = find_screen(st, path);
        if (!sc) return -11;
        bool hit = (have != 0u && have == sc->hash);
        if (hit) {
            st->cache_hits++;
            return snprintf(reply, cap,
                "{\"hit\":true,\"path\":\"%s\",\"hash\":%lu,\"v\":%s}",
                sc->path, (unsigned long)sc->hash, pui_vals_s(sc->vals));
        }
        st->cache_misses++;
        return snprintf(reply, cap,
            "{\"hit\":false,\"path\":\"%s\",\"hash\":%lu,\"s\":%s,\"v\":%s}",
            sc->path, (unsigned long)sc->hash, pui_s(sc->schema), pui_vals_s(sc->vals));
    }

    if (strcmp(op, "pui.home") == 0) {
        bool stream = true;
        (void)json_get_bool(params, "stream", &stream);
        uint32_t ttl_s = PUI_FOCUS_DEFAULT_TTL_S;
        (void)json_get_u32(params, "ttl_s", &ttl_s);
        if (stream) {
            st->home_active = true;
            st->active_path[0] = '\0';
            focus_arm(st, ttl_s);
            for (size_t i = 0; st->widgets && i < st->max_widgets; i++) st->widgets[i].last_patch_hash = 0u;
            for (size_t i = 0; st->meters && i < st->max_meters; i++) st->meters[i].has_last_tx = false;
        }

        if (!st->deck_custom) sync_auto_deck(st);

        pui_deck_item_t eff[PUI_MAX_DECK];
        uint8_t eff_n = 0u;
        for (uint8_t i = 0; i < st->deck_len && eff_n < PUI_MAX_DECK; i++) {
            if (find_widget(st, st->deck[i].mod, st->deck[i].wid)) {
                eff[eff_n++] = st->deck[i];
            }
        }
        /* Fallback to sys/status if custom deck has zero currently-attached widgets */
        if (eff_n == 0u && find_widget(st, "sys", "status")) {
            snprintf(eff[0].mod, sizeof eff[0].mod, "sys");
            snprintf(eff[0].wid, sizeof eff[0].wid, "status");
            eff_n = 1u;
        }

        size_t soft_max = (cap > 920u) ? 920u : (cap > 2u ? cap - 1u : cap);
        size_t hard_max = (cap > 948u) ? 948u : (cap > 2u ? cap - 1u : cap);

        /* Pass 1: full schemas + 10-pt sparklines if within 920 B */
        size_t n = build_home_response(st, params, eff, eff_n, false, false, hard_max,
                                       reply, cap, false);
        if (n <= soft_max && n + 1u < cap) {
            return (int)build_home_response(st, params, eff, eff_n, false, false, hard_max,
                                            reply, cap, true);
        }

        /* Pass 2: strip sparklines from cold-boot vals so 4+ simultaneous devices fit < 948 B */
        n = build_home_response(st, params, eff, eff_n, true, false, hard_max,
                                reply, cap, false);
        if (n <= hard_max && n + 1u < cap) {
            return (int)build_home_response(st, params, eff, eff_n, true, false, hard_max,
                                            reply, cap, true);
        }

        /* Pass 3: hard-budgeted compact fallback (never truncates JSON) */
        return (int)build_home_response(st, params, eff, eff_n, true, true, hard_max,
                                        reply, cap, true);
    }

    if (strcmp(op, "pui.home_set") == 0) {
        focus_refresh(st);
        char deck_raw[256];
        if (!json_get_raw(params, "deck", deck_raw, sizeof deck_raw)) return -1;
        if (!pui_core_load_deck_json(st, deck_raw)) return -1;
        char norm[256];
        if (st->deck_custom) {
            format_deck_items_json(st->deck, st->deck_len, norm, sizeof norm);
        } else {
            snprintf(norm, sizeof norm, "[]");
        }
        if (st->on_deck_save) st->on_deck_save(norm, st->cb_ctx);
        emit_tree_changed(st);
        char eff_str[256];
        format_deck_items_json(st->deck, st->deck_len, eff_str, sizeof eff_str);
        return snprintf(reply, cap, "{\"ok\":true,\"deck\":%s}", eff_str);
    }

    if (strcmp(op, "pui.widgets") == 0) {
        focus_refresh(st);
        size_t o = 0;
        o = append_s(reply, cap, o, "{\"widgets\":[");
        bool first = true;
        for (size_t i = 0; st->widgets && i < st->max_widgets; i++) {
            const pui_widget_t *w = &st->widgets[i];
            if (!w->used) continue;
            if (!first) o = append_s(reply, cap, o, ",");
            first = false;
            o = append_s(reply, cap, o, "{\"mod\":");
            o = append_jstr(reply, cap, o, w->mod);
            o = append_s(reply, cap, o, ",\"wid\":");
            o = append_jstr(reply, cap, o, w->wid);
            o = append_s(reply, cap, o, ",\"title\":");
            o = append_jstr(reply, cap, o, w->title);
            o = append_s(reply, cap, o, ",\"target\":");
            o = append_jstr(reply, cap, o, w->target);
            char tail[48];
            snprintf(tail, sizeof tail, ",\"icon\":%lu,\"hash\":%lu}",
                     (unsigned long)w->icon, (unsigned long)w->hash);
            o = append_s(reply, cap, o, tail);
        }
        o = append_s(reply, cap, o, "]}");
        return (int)o;
    }

    if (strcmp(op, "pui.icons") == 0) {
        focus_refresh(st);
        const char *arr = json_find_key(params, "hashes");
        size_t o = 0;
        o = append_s(reply, cap, o, "{\"icons\":[");
        bool first = true;
        if (arr && *arr == '[') {
            const char *p = arr + 1;
            while (*p) {
                p = skip_ws(p);
                if (*p == ']') break;
                if (*p == ',') { p++; continue; }
                const char *end = NULL;
                uint32_t want = pui_parse_u32(p, &end);
                if (end == p) break;
                p = end;
                for (size_t i = 0; i < PUI_MAX_ICONS; i++) {
                    if (st->icons[i].used && st->icons[i].hash == want) {
                        if (!first) o = append_s(reply, cap, o, ",");
                        first = false;
                        char item[196];
                        snprintf(item, sizeof item,
                                 "{\"h\":%lu,\"w\":%u,\"h_px\":%u,\"fmt\":\"1b\",\"d\":\"%s\"}",
                                 (unsigned long)st->icons[i].hash,
                                 (unsigned)st->icons[i].w,
                                 (unsigned)st->icons[i].h_px,
                                 st->icons[i].b64);
                        o = append_s(reply, cap, o, item);
                        break;
                    }
                }
            }
        } else {
            for (size_t i = 0; i < PUI_MAX_ICONS; i++) {
                if (!st->icons[i].used) continue;
                if (!first) o = append_s(reply, cap, o, ",");
                first = false;
                char item[196];
                snprintf(item, sizeof item,
                         "{\"h\":%lu,\"w\":%u,\"h_px\":%u,\"fmt\":\"1b\",\"d\":\"%s\"}",
                         (unsigned long)st->icons[i].hash,
                         (unsigned)st->icons[i].w,
                         (unsigned)st->icons[i].h_px,
                         st->icons[i].b64);
                o = append_s(reply, cap, o, item);
            }
        }
        o = append_s(reply, cap, o, "]}");
        return (int)o;
    }

    if (strcmp(op, "pui.close") == 0) {
        char path[40] = {0};
        (void)json_get_str(params, "path", path, sizeof path);
        if (!path[0] || strcmp(path, st->active_path) == 0) {
            st->active_path[0] = '\0';
        }
        st->home_active = false;
        focus_clear(st);
        for (size_t i = 0; st->screens && i < st->max_screens; i++) st->screens[i].last_patch_hash = 0u;
        for (size_t i = 0; st->widgets && i < st->max_widgets; i++) st->widgets[i].last_patch_hash = 0u;
        return snprintf(reply, cap, "{\"closed\":true}");
    }

    if (strcmp(op, "pui.act") == 0) {
        focus_refresh(st);
        char path[40] = {0};
        int32_t act_id = 0, val = 0;
        (void)json_get_str(params, "path", path, sizeof path);
        (void)json_get_i32(params, "id", &act_id);
        bool has_val = json_get_i32(params, "val", &val);

        /* Watch latency & error telemetry report (/sys, id=99) */
        if (strcmp(path, "/sys") == 0 && act_id == 99) {
            pui_watch_diag_t *d = &st->watch_diag;
            uint32_t v = 0u;
            d->rtt_avg_ms  = json_get_u32(params, "ra",  &v) ? (uint16_t)(v > 65535u ? 65535u : v) : 0u;
            d->rtt_max_ms  = json_get_u32(params, "rx",  &v) ? (uint16_t)(v > 65535u ? 65535u : v) : 0u;
            d->rtt_n       = json_get_u32(params, "rn",  &v) ? (uint16_t)(v > 65535u ? 65535u : v) : 0u;
            d->draw_max_ms = json_get_u32(params, "dm",  &v) ? (uint16_t)(v > 65535u ? 65535u : v) : 0u;
            d->heap_free   = json_get_u32(params, "hf",  &v) ? v : 0u;
            d->err_parse   = json_get_u32(params, "ep",  &v) ? (uint16_t)(v > 65535u ? 65535u : v) : 0u;
            d->err_tx      = json_get_u32(params, "et",  &v) ? (uint16_t)(v > 65535u ? 65535u : v) : 0u;
            d->err_timeout = json_get_u32(params, "eto", &v) ? (uint16_t)(v > 65535u ? 65535u : v) : 0u;
            char tr_buf[8];
            if (json_get_str(params, "tr", tr_buf, sizeof tr_buf)) {
                snprintf(d->tr, sizeof d->tr, "%s", tr_buf);
            }
            (void)json_get_str(params, "err", d->last_err, sizeof d->last_err);
            d->reports++;
            if (st->on_watch_diag) {
                st->on_watch_diag(d, st->watch_diag_ctx);
            }
            return snprintf(reply, cap, "{\"ok\":true}");
        }

        /* Built-in Multi-USB-Meter interactive actions (/meter/m_<k> and subpaths) */
        uint8_t mslot = 0u;
        const char *msub = NULL;
        if (parse_meter_path(path, &mslot, &msub)) {
            pui_meter_slot_t *ms = meter_slot_ptr(st, mslot);
            if (!ms) return -11;
            int8_t ych = -1;
            if (parse_meter_scale_sub(msub, &ych)) {
                char id_s[16] = {0}, act_s[16] = {0};
                (void)json_get_str(params, "id", id_s, sizeof id_s);
                (void)json_get_str(params, "act", act_s, sizeof act_s);
                if (!id_s[0] && act_s[0] && strcmp(act_s, "set") != 0 && strcmp(act_s, "tap") != 0) {
                    snprintf(id_s, sizeof id_s, "%s", act_s);
                }
                bool is_set = (strcmp(act_s, "set") == 0) || has_val;
                char gpath[40];
                fmt_meter_path(mslot, "", gpath, sizeof gpath);

                int32_t lim_lo = (ych < 0) ? K_METER_SHARED_LIM_MIN : K_METER_CH[ych].lim_min;
                int32_t lim_hi = (ych < 0) ? K_METER_SHARED_LIM_MAX : K_METER_CH[ych].lim_max;
                int32_t step   = (ych < 0) ? K_METER_SHARED_STEP    : K_METER_CH[ych].step;
                uint8_t dec    = (ych < 0) ? 1u                     : K_METER_CH[ych].dec;
                const char *unit = (ych < 0) ? ""                   : K_METER_CH[ych].unit;
                const char *ch_lbl = (ych < 0) ? "Y"                : K_METER_CH[ych].name;

                if (strcmp(id_s, "max") == 0 || strcmp(id_s, "min") == 0) {
                    bool is_max = (strcmp(id_s, "max") == 0);
                    int32_t *cur_p = (ych < 0) ? (is_max ? &ms->y_max : &ms->y_min)
                                               : (is_max ? &ms->ch_ymax[ych] : &ms->ch_ymin[ych]);
                    int32_t other  = (ych < 0) ? (is_max ? ms->y_min : ms->y_max)
                                               : (is_max ? ms->ch_ymin[ych] : ms->ch_ymax[ych]);
                    if (!is_set) {
                        return snprintf(reply, cap,
                            "{\"ok\":true,\"modal\":{\"kind\":\"graph_adjust\","
                            "\"path\":\"%s\",\"gpath\":\"%s\",\"id\":\"%s\","
                            "\"t\":\"%s %s\",\"ch\":%d,\"bound\":\"%s\",\"sep\":%u,"
                            "\"min\":%ld,\"max\":%ld,\"step\":%ld,\"v\":%ld,"
                            "\"other\":%ld,\"dec\":%u,\"unit\":\"%s\"}}",
                            path, gpath, id_s,
                            ch_lbl, is_max ? "Max" : "Min", (int)ych, id_s,
                            (ych >= 0) ? 1u : 0u,
                            (long)lim_lo, (long)lim_hi, (long)step, (long)*cur_p,
                            (long)other, (unsigned)dec, unit);
                    }
                    int32_t nv = val;
                    if (is_max) {
                        if (nv < other + step) nv = other + step;
                        if (nv > lim_hi) nv = lim_hi;
                    } else {
                        if (nv > other - step) nv = other - step;
                        if (nv < lim_lo) nv = lim_lo;
                    }
                    *cur_p = nv;
                    if (ych >= 0) ms->sep_y = true;
                    pui_core_refresh_graph_slot(st, mslot, true);
                    char vals_s[320], vstr[16];
                    build_meter_scale_submenu(ms, mslot, ych, NULL, 0u, vals_s, sizeof vals_s);
                    fmt_fixed_val(nv, dec, unit, vstr, sizeof vstr);
                    return snprintf(reply, cap,
                        "{\"ok\":true,\"toast\":\"%s %s %s\",\"vibe\":\"short\","
                        "\"patch\":{\"p\":\"%s\",%s}",
                        ch_lbl, is_max ? "Max" : "Min", vstr, path, vals_s + 1);
                }

                if (ych >= 0 && strcmp(id_s, "color") == 0) {
                    if (!is_set) {
                        return snprintf(reply, cap,
                            "{\"ok\":true,\"modal\":{\"kind\":\"graph_adjust\","
                            "\"path\":\"%s\",\"gpath\":\"%s\",\"id\":\"color\","
                            "\"t\":\"%s Color\",\"ch\":%d,\"bound\":\"color\",\"sep\":%u,"
                            "\"min\":0,\"max\":255,\"step\":1,\"v\":%u,\"dec\":0,\"unit\":\"\"}}",
                            path, gpath, ch_lbl, (int)ych, ms->sep_y ? 1u : 0u,
                            (unsigned)ms->ch_color[ych]);
                    }
                    if (val >= 192 && val <= 255) {
                        ms->ch_color[ych] = (uint8_t)val;
                    }
                    pui_core_refresh_graph_slot(st, mslot, true);
                    char vals_s[320], cname[12];
                    build_meter_scale_submenu(ms, mslot, ych, NULL, 0u, vals_s, sizeof vals_s);
                    pui_color_name(ms->ch_color[ych], cname, sizeof cname);
                    return snprintf(reply, cap,
                        "{\"ok\":true,\"toast\":\"%s Color %s\",\"vibe\":\"short\","
                        "\"patch\":{\"p\":\"%s\",%s}",
                        ch_lbl, cname, path, vals_s + 1);
                }

                if (ych >= 0 && strcmp(id_s, "style") == 0) {
                    if (!is_set) {
                        return snprintf(reply, cap,
                            "{\"ok\":true,\"modal\":{\"kind\":\"graph_adjust\","
                            "\"path\":\"%s\",\"gpath\":\"%s\",\"id\":\"style\","
                            "\"t\":\"%s Style\",\"ch\":%d,\"bound\":\"style\",\"sep\":%u,"
                            "\"min\":1,\"max\":8,\"step\":1,\"v\":%u,\"dec\":0,\"unit\":\"\"}}",
                            path, gpath, ch_lbl, (int)ych, ms->sep_y ? 1u : 0u,
                            (unsigned)ms->ch_style[ych]);
                    }
                    int32_t ns = val;
                    if (ns < 1) ns = 1;
                    if (ns > 8) ns = 8;
                    ms->ch_style[ych] = (uint8_t)ns;
                    pui_core_refresh_graph_slot(st, mslot, true);
                    char vals_s[320];
                    build_meter_scale_submenu(ms, mslot, ych, NULL, 0u, vals_s, sizeof vals_s);
                    return snprintf(reply, cap,
                        "{\"ok\":true,\"toast\":\"%s Style %s\",\"vibe\":\"short\","
                        "\"patch\":{\"p\":\"%s\",%s}",
                        ch_lbl, pui_style_name(ms->ch_style[ych]), path, vals_s + 1);
                }

                if (strcmp(id_s, "reset") == 0) {
                    if (ych < 0) {
                        ms->y_min = K_METER_SHARED_DEF_MIN;
                        ms->y_max = K_METER_SHARED_DEF_MAX;
                    } else {
                        ms->ch_ymin[ych]  = K_METER_CH[ych].def_min;
                        ms->ch_ymax[ych]  = K_METER_CH[ych].def_max;
                        ms->ch_style[ych] = K_METER_CH[ych].def_style;
                        ms->ch_color[ych] = K_METER_CH[ych].def_color;
                    }
                    pui_core_refresh_graph_slot(st, mslot, true);
                    char vals_s[320];
                    build_meter_scale_submenu(ms, mslot, ych, NULL, 0u, vals_s, sizeof vals_s);
                    return snprintf(reply, cap,
                        "{\"ok\":true,\"toast\":\"%s Reset\",\"vibe\":\"short\","
                        "\"patch\":{\"p\":\"%s\",%s}",
                        ch_lbl, path, vals_s + 1);
                }
                return snprintf(reply, cap, "{\"ok\":true}");
            }
            if (act_id == 26) {
                ms->sep_y = !ms->sep_y;
                pui_core_refresh_graph_slot(st, mslot, true);
                char opath[40];
                fmt_meter_path(mslot, "/opts", opath, sizeof opath);
                pui_screen_t *opt = find_screen(st, opath);
                const char *ov = opt ? pui_vals_s(opt->vals) : "";
                if (opt && ov[0] == '{' && ov[1] != '}') {
                    return snprintf(reply, cap,
                        "{\"ok\":true,\"toast\":\"Separate Y %s\",\"vibe\":\"short\","
                        "\"patch\":{\"p\":\"%s\",%s}",
                        ms->sep_y ? "ON" : "OFF", opath, ov + 1);
                }
                return snprintf(reply, cap,
                    "{\"ok\":true,\"toast\":\"Separate Y %s\",\"vibe\":\"short\"}",
                    ms->sep_y ? "ON" : "OFF");
            }
            if (act_id >= 30 && act_id <= 69) {
                if (st->session_sel_slot) {
                    int rc = st->session_sel_slot(st, mslot, act_id, reply, cap, st->sessions_ctx);
                    if (rc > 0) return rc;
                } else if (mslot == 0u && st->session_sel) {
                    int rc = st->session_sel(st, act_id, reply, cap, st->sessions_ctx);
                    if (rc > 0) return rc;
                }
                if (act_id == 30) {
                    pui_core_set_archive_mode_slot(st, mslot, false, NULL, ms->hist_n);
                    return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Live Capture\",\"vibe\":\"short\"}");
                }
                return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"No capture\"}");
            }
            if (act_id >= 20 && act_id <= 24) {
                uint8_t ch = (uint8_t)(act_id - 20);
                uint8_t cur_m = ms->gmask ? ms->gmask : 0x03u;
                uint8_t next_mask = (uint8_t)(cur_m ^ (1u << ch));
                if (next_mask == 0u) next_mask = (uint8_t)(1u << ch); /* keep >= 1 channel on */
                ms->gmask = next_mask;
                refresh_meter_graph_vals(st, mslot);
                char opath[40];
                fmt_meter_path(mslot, "/opts", opath, sizeof opath);
                pui_screen_t *opt = find_screen(st, opath);
                const char *ov = opt ? pui_vals_s(opt->vals) : "";
                if (opt && ov[0] == '{' && ov[1] != '}') {
                    return snprintf(reply, cap,
                        "{\"ok\":true,\"toast\":\"%s %s\",\"vibe\":\"short\","
                        "\"patch\":{\"p\":\"%s\",%s}",
                        K_METER_CH[ch].name, (ms->gmask & (1u << ch)) ? "ON" : "OFF",
                        opath, ov + 1);
                }
                return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"%s %s\",\"vibe\":\"short\"}",
                                K_METER_CH[ch].name, (ms->gmask & (1u << ch)) ? "ON" : "OFF");
            }
            if (act_id == 25) {
                refresh_meter_graph_vals(st, mslot);
                if (st->emit) {
                    char gpath[40], g_arr[420], patch[600];
                    fmt_meter_path(mslot, "", gpath, sizeof gpath);
                    build_meter_graph_series_json(ms, 0u, 1u, 64u, g_arr, sizeof g_arr);
                    snprintf(patch, sizeof patch,
                             "{\"p\":\"%s\",\"gage\":0,\"gstr\":1,\"gpan\":0,\"gview\":32,\"gtot\":%lu,\"g\":%s}",
                             gpath, (unsigned long)effective_hist_total(ms), g_arr);
                    st->patches_sent++;
                    st->emit("pui.patch", patch, st->cb_ctx);
                }
                return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Following LIVE\",\"vibe\":\"short\"}");
            }
            if (act_id == 91 && has_val) {
                /* Preemptive Zoom / Pan lookahead window slice (RAM instant + SD multi-hour) */
                uint32_t uval = (uint32_t)val;
                uint32_t req_end = 0u;
                uint16_t stride = 1u;
                uint8_t  dir = 0u;
                bool     holding = false;
                if (uval & (1u << 23)) {
                    static const uint16_t k_str2[7] = { 1u, 2u, 4u, 10u, 30u, 60u, 300u };
                    req_end = uval & 0x1FFFFu;
                    uint8_t scode = (uint8_t)((uval >> 17) & 7u);
                    if (scode >= 7u) scode = 6u;
                    stride  = k_str2[scode];
                    dir     = (uint8_t)((uval >> 20) & 3u);
                    holding = (((uval >> 22) & 1u) != 0u);
                } else {
                    static const uint16_t k_str1[4] = { 1u, 2u, 4u, 8u };
                    req_end = uval & 0x3FFFu;
                    stride  = k_str1[(uval >> 14) & 3u];
                    dir     = (uint8_t)((uval >> 16) & 3u);
                    holding = (((uval >> 18) & 1u) != 0u);
                }
                uint8_t mask = ms->gmask ? ms->gmask : 0x03u;
                uint8_t win_pts = graph_pts_per_ch(mask, 80u);
                if (holding && dir == 1u) {
                    req_end += 16u * (uint32_t)stride;
                } else if (holding && dir == 2u) {
                    uint32_t bias = 16u * (uint32_t)stride;
                    req_end = (req_end > bias) ? (req_end - bias) : 0u;
                }
                uint32_t tot_h = effective_hist_total(ms);
                uint32_t max_end = (tot_h > 8u * (uint32_t)stride)
                                 ? (tot_h - 8u * (uint32_t)stride) : 0u;
                if (req_end > max_end) req_end = max_end;

                /* Check if requested window lies beyond our 1024s in-RAM ring -> async SD rollup fetch */
                uint32_t need_left = req_end + (uint32_t)win_pts * (uint32_t)stride;
                if (need_left > (uint32_t)ms->hist_n) {
                    int launched = 0;
                    if (st->hist_req_slot) {
                        launched = st->hist_req_slot(mslot, req_end, stride, win_pts, mask, st->hist_req_ctx);
                    } else if (mslot == 0u && st->hist_req) {
                        launched = st->hist_req(req_end, stride, win_pts, mask, st->hist_req_ctx);
                    }
                    if (launched > 0) {
                        return snprintf(reply, cap, "{\"ok\":true,\"loading\":true}");
                    }
                }

                /* Serve synchronously from in-RAM 1s ring (0 ms latency) */
                uint32_t ram_max_end = (ms->hist_n > (uint16_t)(8u * stride))
                                     ? ((uint32_t)ms->hist_n - 8u * (uint32_t)stride) : 0u;
                if (req_end > ram_max_end) req_end = ram_max_end;
                char gpath[40], g_arr[560];
                fmt_meter_path(mslot, "", gpath, sizeof gpath);
                build_meter_graph_series_json(ms, req_end, stride, win_pts, g_arr, sizeof g_arr);
                snprintf(reply, cap,
                    "{\"ok\":true,\"patch\":{\"p\":\"%s\","
                    "\"gm\":%u,\"gage\":%lu,\"gstr\":%u,\"gtot\":%lu",
                    gpath, (unsigned)mask, (unsigned long)req_end, (unsigned)stride,
                    (unsigned long)tot_h);
                size_t ro = strlen(reply);
                ro = append_meter_scale_json(ms, mask, true, true, reply, cap, ro);
                ro = append_s(reply, cap, ro, ",\"g\":");
                ro = append_s(reply, cap, ro, g_arr);
                ro = append_s(reply, cap, ro, "}}");
                return (int)ro;
            }
            return snprintf(reply, cap, "{\"ok\":true}");
        }

        if (st->on_act && path[0] == '/') {
            char mod[24] = {0};
            const char *p = path + 1;
            size_t ml = 0;
            while (*p && *p != '/' && ml + 1u < sizeof mod) mod[ml++] = *p++;
            mod[ml] = '\0';
            if (mod[0]) {
                int rc = st->on_act(mod, path, params, reply, cap, st->act_ctx);
                if (rc > 0) return rc;
            }
        }
        return snprintf(reply, cap, "{\"ok\":true}");
    }

    /* Authoring ops for sibling PEX modules / Lua / Webapp */
    if (strcmp(op, "pui.mount") == 0) {
        char id[24], title[32], sub[48] = {0}, path[40] = {0}, badge[20] = {0};
        uint32_t icon = 0, bc = 207u;
        if (!json_get_str(params, "id", id, sizeof id) ||
            !json_get_str(params, "title", title, sizeof title)) return -1;
        (void)json_get_str(params, "sub", sub, sizeof sub);
        (void)json_get_str(params, "path", path, sizeof path);
        (void)json_get_str(params, "badge", badge, sizeof badge);
        (void)json_get_u32(params, "icon", &icon);
        (void)json_get_u32(params, "bc", &bc);
        int rc = pui_core_mount(st, id, title, sub, icon, path, badge, (uint8_t)bc);
        if (rc < 0) return rc;
        return snprintf(reply, cap, "{\"mounted\":true,\"rev\":%lu}", (unsigned long)st->tree_rev);
    }

    if (strcmp(op, "pui.unmount") == 0) {
        char id[24];
        if (!json_get_str(params, "id", id, sizeof id)) return -1;
        int rc = pui_core_unmount(st, id);
        if (rc < 0) return rc;
        return snprintf(reply, cap, "{\"unmounted\":true,\"rev\":%lu}", (unsigned long)st->tree_rev);
    }

    if (strcmp(op, "pui.screen") == 0 || strcmp(op, "pui.replace") == 0) {
        char path[40], schema[PUI_SCHEMA_MAX], vals[PUI_VALS_MAX] = "{}";
        if (!json_get_str(params, "path", path, sizeof path)) return -1;
        bool do_rem = false;
        if (json_get_bool(params, "remove", &do_rem) && do_rem) {
            int rc = pui_core_remove_screen(st, path);
            if (rc < 0) return rc;
            return snprintf(reply, cap, "{\"removed\":true}");
        }
        bool has_s = json_get_raw(params, "s", schema, sizeof schema);
        bool has_v = json_get_raw(params, "v", vals, sizeof vals);
        if (!has_s) {
            /* Values-only live update: keep cached schema & hash intact, emit patch only if active */
            if (!has_v) return -1;
            pui_screen_t *sc = find_screen(st, path);
            if (!sc) return -11;
            int rc = pui_vals_set(st, &sc->vals, &sc->vals_cap, vals, PUI_VALS_MAX);
            if (rc < 0) return rc;
            const char *sv = pui_vals_s(sc->vals);
            if (st->emit && focus_is_armed(st) &&
                is_screen_or_graph_sub_active(st->active_path, path) &&
                sv[0] == '{' && sv[1] != '}') {
                int pn = snprintf(s_fmt_buf, PUI_VALS_MAX + 64u, "{\"p\":\"%s\",%s", sc->path, sv + 1);
                if (pn > 0 && (size_t)pn < PUI_VALS_MAX + 64u) {
                    (void)emit_patch_dedup(st, &sc->last_patch_hash, s_fmt_buf);
                }
            }
            return snprintf(reply, cap, "{\"ok\":true,\"hash\":%lu}", (unsigned long)sc->hash);
        }
        int rc = pui_core_set_screen(st, path, schema, vals);
        if (rc < 0) return rc;
        pui_screen_t *sc = find_screen(st, path);
        /* Real-time hot-replace on connected watch if requested or actively viewed */
        if (sc && st->emit &&
            (strcmp(op, "pui.replace") == 0 || strcmp(st->active_path, path) == 0)) {
            snprintf(s_fmt_buf, sizeof s_fmt_buf,
                     "{\"path\":\"%s\",\"hash\":%lu,\"s\":%s,\"v\":%s}",
                     sc->path, (unsigned long)sc->hash, pui_s(sc->schema), pui_vals_s(sc->vals));
            st->emit("pui.replace", s_fmt_buf, st->cb_ctx);
        }
        return snprintf(reply, cap, "{\"ok\":true,\"hash\":%lu}",
                        (unsigned long)(sc ? sc->hash : 0u));
    }

    if (strcmp(op, "pui.widget") == 0) {
        char mod[24], wid[24], title[32] = {0}, size[12] = "compact", target[40] = {0};
        char schema[PUI_W_SCHEMA_MAX], vals[PUI_W_VALS_MAX] = "{}";
        uint32_t icon = 0;
        if (!json_get_str(params, "mod", mod, sizeof mod) ||
            !json_get_str(params, "wid", wid, sizeof wid)) return -1;
        bool do_rem = false;
        if (json_get_bool(params, "remove", &do_rem) && do_rem) {
            int rc = pui_core_remove_widget(st, mod, wid);
            if (rc < 0) return rc;
            return snprintf(reply, cap, "{\"removed\":true,\"rev\":%lu}", (unsigned long)st->tree_rev);
        }
        bool has_s = json_get_raw(params, "s", schema, sizeof schema);
        bool has_v = json_get_raw(params, "v", vals, sizeof vals);
        if (!has_s) {
            /* Values-only widget update: keep schema & hash intact, push patch only if on active Home Deck */
            if (!has_v) return -1;
            pui_widget_t *w = find_widget(st, mod, wid);
            if (!w) return -11;
            int rc = pui_vals_set(st, &w->vals, &w->vals_cap, vals, PUI_W_VALS_MAX);
            if (rc < 0) return rc;
            const char *wv = pui_vals_s(w->vals);
            if (st->emit && st->home_active && focus_is_armed(st) &&
                wv[0] == '{' && wv[1] != '}') {
                if (!st->deck_custom) sync_auto_deck(st);
                bool pinned = false;
                for (uint8_t i = 0; i < st->deck_len; i++) {
                    if (strcmp(st->deck[i].mod, mod) == 0 && strcmp(st->deck[i].wid, wid) == 0) {
                        pinned = true;
                        break;
                    }
                }
                if (pinned) {
                    int wn = snprintf(s_fmt_buf, PUI_W_VALS_MAX + 64u,
                                      "{\"w\":[\"%s\",\"%s\"],%s", mod, wid, wv + 1);
                    if (wn > 0 && (size_t)wn < PUI_W_VALS_MAX + 64u) {
                        (void)emit_patch_dedup(st, &w->last_patch_hash, s_fmt_buf);
                    }
                }
            }
            return snprintf(reply, cap, "{\"ok\":true,\"hash\":%lu}", (unsigned long)w->hash);
        }
        (void)json_get_str(params, "title", title, sizeof title);
        (void)json_get_str(params, "size", size, sizeof size);
        (void)json_get_str(params, "target", target, sizeof target);
        (void)json_get_u32(params, "icon", &icon);
        int rc = pui_core_set_widget(st, mod, wid, title[0] ? title : wid, size,
                                     icon, target, schema, vals);
        if (rc < 0) return rc;
        pui_widget_t *w = find_widget(st, mod, wid);
        return snprintf(reply, cap, "{\"ok\":true,\"hash\":%lu}",
                        (unsigned long)(w ? w->hash : 0u));
    }

    if (strcmp(op, "pui.icon") == 0) {
        uint32_t w = 24u, h_px = 24u;
        char b64[PUI_ICON_B64_MAX];
        (void)json_get_u32(params, "w", &w);
        (void)json_get_u32(params, "h_px", &h_px);
        if (!json_get_str(params, "d", b64, sizeof b64)) return -1;
        uint32_t h = pui_core_reg_icon_b64(st, (uint8_t)w, (uint8_t)h_px, b64);
        if (!h) return -1;
        return snprintf(reply, cap, "{\"h\":%lu}", (unsigned long)h);
    }

    if (strcmp(op, "pui.patch") == 0) {
        st->patches_sent++;
        if (st->emit) st->emit("pui.patch", params, st->cb_ctx);
        return snprintf(reply, cap, "{\"ok\":true}");
    }

    if (strcmp(op, "pui.toast") == 0) {
        if (st->emit) st->emit("pui.toast", params, st->cb_ctx);
        return snprintf(reply, cap, "{\"ok\":true}");
    }

    if (strcmp(op, "pui.vibe") == 0) {
        if (st->emit) st->emit("pui.vibe", params, st->cb_ctx);
        return snprintf(reply, cap, "{\"ok\":true}");
    }

    return -11;
}

int pui_core_handle_rpc_frame(pui_core_t *st, const char *req_json,
                              char *out_frame, size_t cap) {
    if (!st || !req_json || !out_frame || cap < 64u) return -1;
    int32_t id = 0;
    char op[32] = {0};
    char params[768] = "{}";
    (void)json_get_i32(req_json, "id", &id);
    if (!json_get_str(req_json, "op", op, sizeof op)) {
        return snprintf(out_frame, cap,
                        "{\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"bad_request\"}}",
                        (long)id);
    }
    (void)json_get_raw(req_json, "params", params, sizeof params);

    /* Minimal Pipe v2 compat inside direct PUI BLE channel */
    if (strcmp(op, "sys.sub") == 0) {
        return snprintf(out_frame, cap,
                        "{\"id\":%ld,\"ok\":true,\"result\":{\"proto\":2,\"pui\":true}}",
                        (long)id);
    }
    if (strcmp(op, "sys.ping") == 0) {
        focus_refresh(st);
        return snprintf(out_frame, cap,
                        "{\"id\":%ld,\"ok\":true,\"result\":{\"rev\":%lu}}",
                        (long)id, (unsigned long)st->tree_rev);
    }

    char res[992];
    int rc = pui_core_dispatch(st, op, params, res, sizeof res);
    if (rc < 0) {
        return snprintf(out_frame, cap,
                        "{\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\"}}",
                        (long)id, rc == -11 ? "not_found" : "bad_request");
    }
    return snprintf(out_frame, cap, "{\"id\":%ld,\"ok\":true,\"result\":%s}",
                    (long)id, res);
}

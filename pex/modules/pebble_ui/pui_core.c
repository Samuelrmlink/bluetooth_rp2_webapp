#include "pui_core.h"

#if defined(PEX_TARGET_h3) || defined(PEX_TARGET_m33) || defined(PEX_TARGET_c5) || \
    defined(PEX_TARGET_c6) || defined(PEX_TARGET_m0p)
#include "pex.h"
#define snprintf pex_snprintf
#else
#include <stdio.h>
#endif
#include <string.h>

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
        for (; *s && off + 2u < cap; s++) {
            if (*s == '"' || *s == '\\') dst[off++] = '\\';
            else if (*s == '\n') { dst[off++] = '\\'; dst[off++] = 'n'; continue; }
            dst[off++] = *s;
        }
    }
    return append_s(dst, cap, off, "\"");
}

/* ---- Built-in 24x24 1-bit custom demo icons (MSB-first rows, 3 bytes/row) ---- */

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
    for (size_t i = 0; i < PUI_MAX_SCREENS; i++) {
        if (st->screens[i].used && strcmp(st->screens[i].path, path) == 0) return &st->screens[i];
    }
    return NULL;
}

static pui_widget_t *find_widget(pui_core_t *st, const char *mod, const char *wid) {
    for (size_t i = 0; i < PUI_MAX_WIDGETS; i++) {
        if (st->widgets[i].used &&
            strcmp(st->widgets[i].mod, mod) == 0 &&
            strcmp(st->widgets[i].wid, wid) == 0) {
            return &st->widgets[i];
        }
    }
    return NULL;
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
    for (size_t i = 0; i < PUI_MAX_WIDGETS; i++) {
        if (st->widgets[i].used && strcmp(st->widgets[i].mod, id) == 0) {
            st->widgets[i].used = false;
        }
    }
    emit_tree_changed(st);
    return 0;
}

int pui_core_set_screen(pui_core_t *st, const char *path, const char *schema_json,
                        const char *vals_json) {
    if (!st || !path || !path[0] || !schema_json || !schema_json[0]) return -1;
    pui_screen_t *sc = find_screen(st, path);
    if (!sc) {
        for (size_t i = 0; i < PUI_MAX_SCREENS; i++) {
            if (!st->screens[i].used) { sc = &st->screens[i]; break; }
        }
    }
    if (!sc) return -2;
    sc->used = true;
    snprintf(sc->path, sizeof sc->path, "%s", path);
    snprintf(sc->schema, sizeof sc->schema, "%s", schema_json);
    sc->hash = pui_fnv1a(sc->schema, strlen(sc->schema));
    if (vals_json && vals_json[0]) snprintf(sc->vals, sizeof sc->vals, "%s", vals_json);
    else snprintf(sc->vals, sizeof sc->vals, "{}");
    return 0;
}

int pui_core_set_widget(pui_core_t *st, const char *mod, const char *wid,
                        const char *title, const char *size, uint32_t icon,
                        const char *target, const char *schema_json,
                        const char *vals_json) {
    if (!st || !mod || !mod[0] || !wid || !wid[0] || !schema_json) return -1;
    pui_widget_t *w = find_widget(st, mod, wid);
    if (!w) {
        for (size_t i = 0; i < PUI_MAX_WIDGETS; i++) {
            if (!st->widgets[i].used) { w = &st->widgets[i]; break; }
        }
    }
    if (!w) return -2;
    w->used = true;
    snprintf(w->mod, sizeof w->mod, "%s", mod);
    snprintf(w->wid, sizeof w->wid, "%s", wid);
    snprintf(w->title, sizeof w->title, "%s", title ? title : wid);
    snprintf(w->size, sizeof w->size, "%s", (size && size[0]) ? size : "compact");
    w->icon = icon;
    if (target && target[0]) snprintf(w->target, sizeof w->target, "%s", target);
    else snprintf(w->target, sizeof w->target, "/%s", mod);
    snprintf(w->schema, sizeof w->schema, "%s", schema_json);
    w->hash = pui_fnv1a(w->schema, strlen(w->schema));
    if (vals_json && vals_json[0]) snprintf(w->vals, sizeof w->vals, "%s", vals_json);
    else snprintf(w->vals, sizeof w->vals, "{}");
    return 0;
}

static void demo_hist_push(pui_core_t *st, uint8_t s0, uint8_t s1, uint8_t s2, uint8_t s3, uint8_t s4) {
    uint16_t idx = st->demo_hist_head;
    st->demo_hist[0][idx] = s0;
    st->demo_hist[1][idx] = s1;
    st->demo_hist[2][idx] = s2;
    st->demo_hist[3][idx] = s3;
    st->demo_hist[4][idx] = s4;
    st->demo_hist_head = (uint16_t)((idx + 1u) % PUI_DEMO_HIST_MAX);
    if (st->demo_hist_n < PUI_DEMO_HIST_MAX) st->demo_hist_n++;
}

static uint8_t demo_hist_at_age(const pui_core_t *st, uint8_t ch, uint16_t age) {
    if (st->demo_hist_n == 0u || ch >= PUI_DEMO_CHANS) return 0u;
    if (age >= st->demo_hist_n) age = (uint16_t)(st->demo_hist_n - 1u);
    uint16_t idx = (uint16_t)((st->demo_hist_head + PUI_DEMO_HIST_MAX - 1u - age) % PUI_DEMO_HIST_MAX);
    return st->demo_hist[ch][idx];
}

/* Slice `out_n` decimated points ending at `end_age` raw samples behind LIVE with `stride` (1,2,4,8) */
static uint8_t demo_slice_chan(const pui_core_t *st, uint8_t ch, uint16_t end_age,
                               uint8_t stride, uint8_t max_pts, uint8_t *out) {
    if (st->demo_hist_n == 0u || max_pts == 0u) return 0u;
    if (stride == 0u) stride = 1u;
    uint16_t avail = (st->demo_hist_n > end_age) ? (uint16_t)(st->demo_hist_n - end_age) : 0u;
    uint16_t n_pts = avail / stride;
    if (n_pts == 0u && avail > 0u) n_pts = 1u;
    if (n_pts > max_pts) n_pts = max_pts;
    for (uint8_t i = 0; i < n_pts; i++) {
        /* Oldest point at i=0, newest (age=end_age) at i=n_pts-1 */
        uint16_t bucket_newest_age = (uint16_t)(end_age + (uint16_t)(n_pts - 1u - i) * stride);
        uint32_t sum = 0u;
        uint8_t cnt = 0u;
        for (uint8_t k = 0; k < stride; k++) {
            uint16_t a = (uint16_t)(bucket_newest_age + k);
            if (a < st->demo_hist_n) {
                sum += demo_hist_at_age(st, ch, a);
                cnt++;
            }
        }
        out[i] = cnt ? (uint8_t)(sum / cnt) : 0u;
    }
    return (uint8_t)n_pts;
}

static uint8_t count_mask_bits(uint8_t m) {
    uint8_t c = 0;
    for (uint8_t i = 0; i < PUI_DEMO_CHANS; i++) if (m & (1u << i)) c++;
    return c ? c : 1u;
}

static size_t build_demo_graph_series_json(const pui_core_t *st, uint16_t end_age,
                                           uint8_t stride, uint8_t max_pts,
                                           char *out, size_t cap) {
    uint8_t mask = st->demo_gmask ? st->demo_gmask : 0x03u;
    /* Cap points per channel so even 5 simultaneous channels stay well under 950 B frame */
    uint8_t n_ch = count_mask_bits(mask);
    uint8_t per_ch = (n_ch <= 2u) ? max_pts : (n_ch == 3u ? 56u : (n_ch == 4u ? 48u : 40u));
    if (per_ch > max_pts) per_ch = max_pts;

    size_t o = 0;
    o = append_s(out, cap, o, "[");
    bool first = true;
    uint8_t tmp[96];
    char b64[136];
    for (uint8_t ch = 0; ch < PUI_DEMO_CHANS; ch++) {
        if (!(mask & (1u << ch))) continue;
        uint8_t got = demo_slice_chan(st, ch, end_age, stride, per_ch, tmp);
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

static void refresh_demo_graph_opts_vals(pui_core_t *st) {
    pui_screen_t *opt = find_screen(st, "/demo/graph/opts");
    if (!opt) return;
    uint8_t m = st->demo_gmask;
    snprintf(opt->vals, sizeof opt->vals,
             "{\"r\":["
             "[0,\"%u.%02uV\",\"%s\",%u],"
             "[1,\"%u.%02uA\",\"%s\",%u],"
             "[2,\"%u.%02uV\",\"%s\",%u],"
             "[3,\"%u.%02uV\",\"%s\",%u],"
             "[4,\"%u.%01uW\",\"%s\",%u],"
             "[5,\"Jump to live\",\"LIVE\",204],"
             "[6,\"Move ref line\",\"REF\",252],"
             "[7,\"Alert banner\",\"%s\",%u]]}",
             (unsigned)(st->demo_vbus_mv / 1000u), (unsigned)((st->demo_vbus_mv % 1000u) / 10u),
             (m & 0x01u) ? "ON" : "OFF", (unsigned)((m & 0x01u) ? 240u : 213u),
             (unsigned)(st->demo_ibus_ma / 1000u), (unsigned)((st->demo_ibus_ma % 1000u) / 10u),
             (m & 0x02u) ? "ON" : "OFF", (unsigned)((m & 0x02u) ? 207u : 213u),
             (unsigned)(st->demo_cc1_mv / 1000u), (unsigned)((st->demo_cc1_mv % 1000u) / 10u),
             (m & 0x04u) ? "ON" : "OFF", (unsigned)((m & 0x04u) ? 204u : 213u),
             (unsigned)(st->demo_cc2_mv / 1000u), (unsigned)((st->demo_cc2_mv % 1000u) / 10u),
             (m & 0x08u) ? "ON" : "OFF", (unsigned)((m & 0x08u) ? 252u : 213u),
             (unsigned)(st->demo_pwr_mw / 1000u), (unsigned)((st->demo_pwr_mw % 1000u) / 100u),
             (m & 0x10u) ? "ON" : "OFF", (unsigned)((m & 0x10u) ? 244u : 213u),
             st->demo_alert_on ? "ON" : "OFF", (unsigned)(st->demo_alert_on ? 240u : 213u));
}

static void refresh_demo_graph_vals(pui_core_t *st) {
    char g_arr[420];
    /* Cold-open sends 48 pts per active channel so schema + vals fits comfortably < 920 B */
    build_demo_graph_series_json(st, 0u, 1u, 48u, g_arr, sizeof g_arr);

    char vals[PUI_VALS_MAX];
    snprintf(vals, sizeof vals,
             "{\"t\":[[0,\"LIVE GRAPH\"],[1,\"%u.%02uV %u.%02uA\"]],"
             "\"gm\":%u,\"gage\":0,\"gstr\":1,\"gtot\":%u,"
             "\"g\":%s,"
             "\"y\":[[2,0,%u,3,%u,\"REF\",0,[%u,%u]]]%s}",
             (unsigned)(st->demo_vbus_mv / 1000u), (unsigned)((st->demo_vbus_mv % 1000u) / 10u),
             (unsigned)(st->demo_ibus_ma / 1000u), (unsigned)((st->demo_ibus_ma % 1000u) / 10u),
             (unsigned)st->demo_gmask, (unsigned)st->demo_hist_n,
             g_arr,
             (unsigned)st->demo_yline_y, (unsigned)st->demo_yline_col,
             (unsigned)st->demo_yline_dash_on, (unsigned)st->demo_yline_dash_gap,
             st->demo_alert_on ? ",\"a\":[[3,1,\"HIGH\",240]]" : "");
    pui_screen_t *sc = find_screen(st, "/demo/graph");
    if (sc) snprintf(sc->vals, sizeof sc->vals, "%s", vals);

    refresh_demo_graph_opts_vals(st);

    /* Keep live_graph home widget in sync too (12 recent points) */
    pui_widget_t *wg = find_widget(st, "demo", "live_graph");
    if (wg) {
        uint8_t s0[12], s1[12];
        uint8_t wn0 = demo_slice_chan(st, 0u, 0u, 1u, 12u, s0);
        uint8_t wn1 = demo_slice_chan(st, 1u, 0u, 1u, 12u, s1);
        char wb0[24], wb1[24];
        pui_b64_encode(s0, wn0, wb0, sizeof wb0);
        pui_b64_encode(s1, wn1, wb1, sizeof wb1);
        snprintf(wg->vals, sizeof wg->vals,
                 "{\"t\":[[0,\"%u.%02uV %u.%02uA\"]],"
                 "\"g\":[[1,0,\"%s\",1],[1,1,\"%s\",1]]}",
                 (unsigned)(st->demo_vbus_mv / 1000u), (unsigned)((st->demo_vbus_mv % 1000u) / 10u),
                 (unsigned)(st->demo_ibus_ma / 1000u), (unsigned)((st->demo_ibus_ma % 1000u) / 10u),
                 wb0, wb1);
    }
}

void pui_core_feed_meter(pui_core_t *st, uint32_t vbus_mv, uint32_t ibus_ma,
                         uint32_t cc1_mv, uint32_t cc2_mv, uint32_t pwr_mw) {
    if (!st) return;
    st->demo_ext_feed = true;
    st->demo_vbus_mv = vbus_mv;
    st->demo_ibus_ma = ibus_ma;
    st->demo_cc1_mv  = cc1_mv;
    st->demo_cc2_mv  = cc2_mv;
    st->demo_pwr_mw  = pwr_mw;
}

static void refresh_demo_bars_vals(pui_core_t *st) {
    int pct = (int)((st->demo_limit_w * 100) / 1300);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    uint8_t col = (pct <= 20) ? 240u : (pct <= 45) ? 252u : 204u;
    pui_screen_t *sc = find_screen(st, "/demo/bars");
    if (sc) {
        snprintf(sc->vals, sizeof sc->vals,
                 "{\"t\":[[0,\"POWER DEMO\",255],[1,\"%ldW\",255],[3,\"%s\",%u,\"Tap UP/DN\"],"
                 "[4,\"%d%%\",%u,\"Limit\"]],\"b\":[[2,%d,%u,\"%d%%\"]]}",
                 (long)st->demo_limit_w,
                 st->demo_output_on ? "ON" : "OFF",
                 st->demo_output_on ? 204u : 240u,
                 pct, (unsigned)col,
                 pct, (unsigned)col, pct);
    }
    pui_widget_t *wb = find_widget(st, "demo", "power_bar");
    if (wb) {
        snprintf(wb->vals, sizeof wb->vals,
                 "{\"b\":[[0,%d,%u,\"%ldW (%s)\"]]}",
                 pct, (unsigned)col, (long)st->demo_limit_w,
                 st->demo_output_on ? "ON" : "OFF");
    }
}

static void seed_defaults(pui_core_t *st) {
    uint32_t ico_pulse = pui_core_reg_icon_raw(st, K_ICON_PULSE_24X24);
    uint32_t ico_radio = pui_core_reg_icon_raw(st, K_ICON_RADIO_24X24);

    /* Built-in Root Tree mounts (no emit during init) */
    pui_emit_fn saved_emit = st->emit;
    st->emit = NULL;

    pui_core_mount(st, "sys", "System", "Board & BLE Status", ico_radio, "/sys", "OK", 204u);
    pui_core_mount(st, "demo", "PUI Showcase", "Graphs, Bars & Menus", ico_pulse, "/demo", "v1", 207u);

    /* /sys canvas screen */
    pui_core_set_screen(st, "/sys",
        "{\"kind\":\"canvas\",\"title\":\"System\",\"el\":["
        "{\"id\":0,\"type\":\"header\",\"bg\":195,\"fg\":255},"
        "{\"id\":1,\"type\":\"text\",\"font\":\"lg\",\"align\":\"l\",\"fg\":255},"
        "{\"id\":2,\"type\":\"bar\",\"label\":\"RAM\",\"h\":11,\"radial\":1,\"fg\":207,\"warn_lo\":15,\"warn_hi\":85},"
        "{\"id\":3,\"type\":\"card\",\"span\":\"half\",\"label\":\"UPTIME\",\"fg\":204,\"bg\":193},"
        "{\"id\":4,\"type\":\"card\",\"span\":\"half\",\"label\":\"LINK\",\"fg\":252,\"bg\":193},"
        "{\"id\":5,\"type\":\"footer\",\"fg\":234}]}",
        "{\"t\":[[0,\"BTGW READY\",255],[1,\"Gateway\",255],[3,\"0m\",\"BLE PUI\"],[4,\"IDLE\",\"0x0000\"],[5,\"SEL:Root  UP/DN:Nav\",234]],"
        "\"b\":[[2,42,207,\"42%\"]]}");

    /* /demo menu with optional left-side 24x24 icons (mix of custom + built-in) */
    char demo_menu[PUI_SCHEMA_MAX];
    snprintf(demo_menu, sizeof demo_menu,
        "{\"kind\":\"menu\",\"title\":\"PUI Showcase\",\"icon_mode\":\"left\",\"rows\":["
        "{\"id\":0,\"title\":\"Live Graph\",\"sub\":\"ForecasWatch2 + WarnWeather\",\"icon\":%lu,\"badge\":\"LIVE\",\"bc\":204,\"open\":\"/demo/graph\"},"
        "{\"id\":1,\"title\":\"Bar & Adjust\",\"sub\":\"Fill bar, radial & +/ok/-\",\"icon\":2,\"badge\":\"500W\",\"bc\":207,\"open\":\"/demo/bars\"},"
        "{\"id\":2,\"title\":\"Plain Menu\",\"sub\":\"No-icon full-width rows\",\"icon\":0,\"open\":\"/demo/plain\"},"
        "{\"id\":3,\"title\":\"Cycle Y-Line\",\"sub\":\"Move & re-dash ref line\",\"icon\":20,\"act\":1},"
        "{\"id\":4,\"title\":\"Toggle Alert\",\"sub\":\"Test conditional badge\",\"icon\":15,\"act\":2}]}",
        (unsigned long)ico_pulse);
    pui_core_set_screen(st, "/demo", demo_menu, "{}");

    /* /demo/plain iconless menu */
    pui_core_set_screen(st, "/demo/plain",
        "{\"kind\":\"menu\",\"title\":\"Plain Menu\",\"icon_mode\":\"none\",\"rows\":["
        "{\"id\":0,\"title\":\"Full Width Row\",\"sub\":\"Icons are optional per menu/row\",\"icon\":0,\"badge\":\"OK\",\"bc\":204,\"act\":3},"
        "{\"id\":1,\"title\":\"Test Toast\",\"sub\":\"Push watch toast message\",\"icon\":0,\"act\":4},"
        "{\"id\":2,\"title\":\"Test Double Buzz\",\"sub\":\"Trigger haptic alert\",\"icon\":0,\"act\":5}]}",
        "{}");

    /* /demo/graph ForecasWatch2 & WarnWeather interactive multi-series graph
     * SELECT: ZOOM <-> PAN | UP/DN (hold): adjust/scroll | HOLD SEL (1s): /demo/graph/opts */
    pui_core_set_screen(st, "/demo/graph",
        "{\"kind\":\"canvas\",\"title\":\"Live Graph\",\"el\":["
        "{\"id\":0,\"type\":\"header\",\"bg\":195},"
        "{\"id\":1,\"type\":\"text\",\"font\":\"md\",\"align\":\"c\"},"
        "{\"id\":2,\"type\":\"graph\",\"box\":{\"h_pct\":54},"
        "\"nav\":1,\"view\":32,\"mask\":3,\"dt\":1000,\"opt\":\"/demo/graph/opts\","
        "\"y_min\":\"0V\",\"y_max\":\"24V\","
        "\"grid\":{\"c\":213,\"d\":[1,4]},"
        "\"series\":["
          "{\"st\":2,\"c\":240},"
          "{\"st\":3,\"d\":[4,3],\"fill\":1,\"c\":207,\"fc\":199},"
          "{\"st\":1,\"c\":204},"
          "{\"st\":4,\"c\":252},"
          "{\"st\":7,\"c\":244}"
        "],"
        "\"y_lines\":[{\"id\":0,\"y\":180,\"st\":3,\"d\":[4,3],\"c\":252,\"lbl\":\"REF\"}]},"
        "{\"id\":3,\"type\":\"alert\",\"c\":240},"
        "{\"id\":4,\"type\":\"footer\",\"fg\":234,\"t\":\"SEL:Mode HOLD:Opts\"}]}",
        "{}");

    /* /demo/graph/opts — Long-Select menu for toggling Y-axis channels & graph tools */
    pui_core_set_screen(st, "/demo/graph/opts",
        "{\"kind\":\"menu\",\"title\":\"Graph Options\",\"rows\":["
        "{\"id\":0,\"t\":\"VBUS (V)\",\"icon\":1,\"act\":20},"
        "{\"id\":1,\"t\":\"IBUS (A)\",\"icon\":9,\"act\":21},"
        "{\"id\":2,\"t\":\"CC1 (V)\",\"icon\":4,\"act\":22},"
        "{\"id\":3,\"t\":\"CC2 (V)\",\"icon\":4,\"act\":23},"
        "{\"id\":4,\"t\":\"Power (W)\",\"icon\":10,\"act\":24},"
        "{\"id\":5,\"t\":\"Reset Live\",\"icon\":14,\"act\":25},"
        "{\"id\":6,\"t\":\"Cycle Ref Line\",\"icon\":22,\"act\":1},"
        "{\"id\":7,\"t\":\"Toggle Alert\",\"icon\":12,\"act\":2}]}",
        "{}");

    /* /demo/bars pebble_ble_anker-style Fill Bar + Radial + Adjuster + Confirm */
    pui_core_set_screen(st, "/demo/bars",
        "{\"kind\":\"canvas\",\"title\":\"Power Demo\",\"btn\":{\"up\":10,\"sel\":11,\"dn\":10},\"el\":["
        "{\"id\":0,\"type\":\"header\",\"bg\":195,\"fg\":255},"
        "{\"id\":1,\"type\":\"text\",\"font\":\"lg\",\"align\":\"c\",\"fg\":255},"
        "{\"id\":2,\"type\":\"bar\",\"label\":\"Limit\",\"h\":12,\"radial\":1,\"fg\":207,\"warn_lo\":20,\"warn_hi\":85},"
        "{\"id\":3,\"type\":\"card\",\"span\":\"half\",\"label\":\"OUTPUT\",\"fg\":204,\"bg\":193},"
        "{\"id\":4,\"type\":\"card\",\"span\":\"half\",\"label\":\"SCALE\",\"fg\":252,\"bg\":193},"
        "{\"id\":5,\"type\":\"footer\",\"fg\":234}]}",
        "{}");

    /* Relocatable Main-Page Widgets (compact schemas so pui.home fits < 900B on cold boot) */
    pui_core_set_widget(st, "sys", "status", "Board Status", "bar", ico_radio, "/sys",
        "{\"el\":[{\"id\":0,\"type\":\"bar\",\"fg\":207}]}",
        "{\"b\":[[0,42,207,\"42% OK\"]]}");

    pui_core_set_widget(st, "demo", "live_graph", "Live Telemetry", "graph", ico_pulse, "/demo/graph",
        "{\"el\":[{\"id\":0,\"type\":\"text\"},"
        "{\"id\":1,\"type\":\"graph\","
        "\"series\":[{\"st\":2,\"c\":240},{\"st\":3,\"d\":[3,2],\"fill\":1,\"c\":207,\"fc\":199}],"
        "\"y_lines\":[{\"id\":0,\"y\":180,\"st\":3,\"d\":[4,3],\"c\":252}]}]}",
        "{}");

    pui_core_set_widget(st, "demo", "power_bar", "Output Limit", "bar", 2u, "/demo/bars",
        "{\"el\":[{\"id\":0,\"type\":\"bar\",\"fg\":204}]}",
        "{}");

    /* Initial waveform seed (192 samples across 5 channels so zoom & pan have deep history!) */
    st->demo_limit_w = 500;
    st->demo_output_on = true;
    st->demo_yline_y = 180u;
    st->demo_yline_dash_on = 4u;
    st->demo_yline_dash_gap = 3u;
    st->demo_yline_col = 252u;
    st->demo_alert_on = false;
    st->demo_gmask = 0x03u; /* VBUS + IBUS enabled by default; CC1/CC2/PWR toggleable */
    st->demo_hist_head = 0u;
    st->demo_hist_n = 0u;
    for (uint16_t i = 0; i < 192u; i++) {
        int wave = (int)((i * 7u) % 64u);
        if (wave > 32) wave = 64 - wave;
        int slow = (int)((i * 3u) % 80u);
        if (slow > 40) slow = 80 - slow;
        uint8_t s0 = (uint8_t)(160 + wave * 2);                          /* VBUS ~15..21V */
        uint8_t s1 = (uint8_t)(48 + slow * 3 + ((i * 11u) % 24u));       /* IBUS ~0.7..2.8A */
        uint8_t s2 = (uint8_t)(52 + ((i * 5u) % 28u));                   /* CC1 ~1.0..1.7V */
        uint8_t s3 = (uint8_t)(95 + ((i * 9u) % 30u));                   /* CC2 ~2.0..2.9V */
        uint8_t s4 = (uint8_t)(((uint32_t)s0 * s1) / 260u);              /* PWR */
        demo_hist_push(st, s0, s1, s2, s3, s4);
    }
    st->demo_vbus_mv = 20120u;
    st->demo_ibus_ma = 1450u;
    st->demo_cc1_mv  = 1700u;
    st->demo_cc2_mv  = 2990u;
    st->demo_pwr_mw  = 29174u;
    refresh_demo_graph_vals(st);
    refresh_demo_bars_vals(st);

    /* Default Main-Page relocatable widget deck:
     * Battery SoC Gauge first (auto-visible when anker/soc is mounted), Live Graph, Board Status */
    st->deck_len = 3u;
    snprintf(st->deck[0].mod, sizeof st->deck[0].mod, "anker");
    snprintf(st->deck[0].wid, sizeof st->deck[0].wid, "soc");
    snprintf(st->deck[1].mod, sizeof st->deck[1].mod, "demo");
    snprintf(st->deck[1].wid, sizeof st->deck[1].wid, "live_graph");
    snprintf(st->deck[2].mod, sizeof st->deck[2].mod, "sys");
    snprintf(st->deck[2].wid, sizeof st->deck[2].wid, "status");

    st->emit = saved_emit;
    st->tree_rev = 1u;
}

void pui_core_init(pui_core_t *st, pui_emit_fn emit, pui_deck_save_fn on_deck_save, void *ctx) {
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->emit = emit;
    st->on_deck_save = on_deck_save;
    st->cb_ctx = ctx;
    st->ble_mtu = 23u;
    seed_defaults(st);
}

void pui_core_set_act_handler(pui_core_t *st, pui_act_fn on_act, void *ctx) {
    if (!st) return;
    st->on_act = on_act;
    st->act_ctx = ctx;
}

/* Build Root Menu "/" dynamically from st->mounts[] */
static size_t build_root_menu_schema(const pui_core_t *st, char *out, size_t cap) {
    size_t o = 0;
    o = append_s(out, cap, o, "{\"kind\":\"menu\",\"title\":\"BTGW Root\",\"icon_mode\":\"left\",\"rows\":[");
    bool first = true;
    uint32_t row_id = 0;
    for (size_t i = 0; i < PUI_MAX_MOUNTS; i++) {
        const pui_mount_t *m = &st->mounts[i];
        if (!m->used) continue;
        if (!first) o = append_s(out, cap, o, ",");
        first = false;
        char head[64];
        snprintf(head, sizeof head, "{\"id\":%lu,\"title\":", (unsigned long)row_id++);
        o = append_s(out, cap, o, head);
        o = append_jstr(out, cap, o, m->title);
        o = append_s(out, cap, o, ",\"sub\":");
        o = append_jstr(out, cap, o, m->sub);
        char mid[64];
        snprintf(mid, sizeof mid, ",\"icon\":%lu,\"open\":", (unsigned long)m->icon);
        o = append_s(out, cap, o, mid);
        o = append_jstr(out, cap, o, m->path);
        if (m->badge[0]) {
            o = append_s(out, cap, o, ",\"badge\":");
            o = append_jstr(out, cap, o, m->badge);
            char bc[24];
            snprintf(bc, sizeof bc, ",\"bc\":%u", (unsigned)m->badge_col);
            o = append_s(out, cap, o, bc);
        }
        o = append_s(out, cap, o, "}");
    }
    o = append_s(out, cap, o, "]}");
    return o;
}

static size_t format_deck_json(const pui_core_t *st, char *out, size_t cap) {
    size_t o = 0;
    o = append_s(out, cap, o, "[");
    for (uint8_t i = 0; i < st->deck_len; i++) {
        if (i > 0u) o = append_s(out, cap, o, ",");
        o = append_s(out, cap, o, "[");
        o = append_jstr(out, cap, o, st->deck[i].mod);
        o = append_s(out, cap, o, ",");
        o = append_jstr(out, cap, o, st->deck[i].wid);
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
    memcpy(st->deck, next, sizeof(next[0]) * n);
    st->deck_len = n;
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

void pui_core_tick(pui_core_t *st, uint32_t uptime_ms, uint32_t heap_pct,
                   const char *wifi_label, bool emit_patches) {
    if (!st) return;
    st->demo_tick++;
    if (heap_pct > 100u) heap_pct = 100u;

    /* Advance 5-channel circular history (real usb_meter feed if active, else smooth synthetic) */
    uint8_t s0, s1, s2, s3, s4;
    if (st->demo_ext_feed) {
        uint32_t q0 = (st->demo_vbus_mv * 255u) / 24000u;
        uint32_t q1 = (st->demo_ibus_ma * 255u) / 5000u;
        uint32_t q2 = (st->demo_cc1_mv  * 255u) / 5000u;
        uint32_t q3 = (st->demo_cc2_mv  * 255u) / 5000u;
        uint32_t q4 = (st->demo_pwr_mw  * 255u) / 100000u;
        s0 = (uint8_t)(q0 > 255u ? 255u : q0);
        s1 = (uint8_t)(q1 > 255u ? 255u : q1);
        s2 = (uint8_t)(q2 > 255u ? 255u : q2);
        s3 = (uint8_t)(q3 > 255u ? 255u : q3);
        s4 = (uint8_t)(q4 > 255u ? 255u : q4);
    } else {
        uint32_t t = st->demo_tick;
        int tri = (int)((t * 7u) % 64u);
        if (tri > 32) tri = 64 - tri;
        int slow = (int)((t * 3u) % 80u);
        if (slow > 40) slow = 80 - slow;
        s0 = (uint8_t)(160 + tri * 2);
        s1 = (uint8_t)(48 + slow * 3 + ((t * 11u) % 24u));
        s2 = (uint8_t)(52 + ((t * 5u) % 28u));
        s3 = (uint8_t)(95 + ((t * 9u) % 30u));
        s4 = (uint8_t)(((uint32_t)s0 * s1) / 260u);
        st->demo_vbus_mv = (uint32_t)s0 * 24000u / 255u;
        st->demo_ibus_ma = (uint32_t)s1 * 5000u / 255u;
        st->demo_cc1_mv  = (uint32_t)s2 * 5000u / 255u;
        st->demo_cc2_mv  = (uint32_t)s3 * 5000u / 255u;
        st->demo_pwr_mw  = (st->demo_vbus_mv * st->demo_ibus_ma) / 1000u;
    }
    demo_hist_push(st, s0, s1, s2, s3, s4);
    refresh_demo_graph_vals(st);

    /* Update /sys and sys/status widget */
    unsigned mins = (unsigned)(uptime_ms / 60000u);
    unsigned secs = (unsigned)((uptime_ms / 1000u) % 60u);
    uint8_t hcol = (heap_pct >= 85u) ? 240u : (heap_pct >= 65u) ? 252u : 207u;
    const char *wlbl = (wifi_label && wifi_label[0]) ? wifi_label : "OK";
    pui_screen_t *sys_sc = find_screen(st, "/sys");
    if (sys_sc) {
        snprintf(sys_sc->vals, sizeof sys_sc->vals,
                 "{\"t\":[[0,\"BTGW %s\",255],[1,\"%um %02us\",255],"
                 "[3,\"%um\",\"Uptime\"],[4,\"%s\",\"%s\"],"
                 "[5,\"SEL:Root  UP/DN:Nav\",234]],"
                 "\"b\":[[2,%u,%u,\"%u%%\"]]}",
                 wlbl, mins, secs, mins,
                 st->ble_peer[0] ? "BLE" : "WS",
                 st->ble_peer[0] ? "Peer" : "Ready",
                 (unsigned)heap_pct, (unsigned)hcol, (unsigned)heap_pct);
    }
    pui_widget_t *sys_w = find_widget(st, "sys", "status");
    if (sys_w) {
        snprintf(sys_w->vals, sizeof sys_w->vals,
                 "{\"b\":[[0,%u,%u,\"%u%% · %s\"]]}",
                 (unsigned)heap_pct, (unsigned)hcol, (unsigned)heap_pct, wlbl);
    }

    if (!emit_patches || !st->emit) return;

    if (strcmp(st->active_path, "/demo/graph") == 0) {
        uint8_t pts[5] = { s0, s1, s2, s3, s4 };
        uint8_t m = st->demo_gmask ? st->demo_gmask : 0x03u;
        char g_part[140];
        size_t o = 0;
        o = append_s(g_part, sizeof g_part, o, "[");
        bool first = true;
        for (uint8_t ch = 0; ch < PUI_DEMO_CHANS; ch++) {
            if (!(m & (1u << ch))) continue;
            char b[8], item[24];
            pui_b64_encode(&pts[ch], 1u, b, sizeof b);
            snprintf(item, sizeof item, "%s[2,%u,\"%s\"]", first ? "" : ",", (unsigned)ch, b);
            o = append_s(g_part, sizeof g_part, o, item);
            first = false;
        }
        o = append_s(g_part, sizeof g_part, o, "]");
        char patch[280];
        snprintf(patch, sizeof patch,
                 "{\"p\":\"/demo/graph\",\"t\":[[1,\"%u.%02uV %u.%02uA\",255]],"
                 "\"gtot\":%u,\"g\":%s}",
                 (unsigned)(st->demo_vbus_mv / 1000u), (unsigned)((st->demo_vbus_mv % 1000u) / 10u),
                 (unsigned)(st->demo_ibus_ma / 1000u), (unsigned)((st->demo_ibus_ma % 1000u) / 10u),
                 (unsigned)st->demo_hist_n, g_part);
        st->patches_sent++;
        st->emit("pui.patch", patch, st->cb_ctx);
    } else if (strcmp(st->active_path, "/sys") == 0) {
        char patch[220];
        snprintf(patch, sizeof patch,
                 "{\"p\":\"/sys\",\"t\":[[1,\"%um %02us\",255],[3,\"%um\",\"Uptime\"]],"
                 "\"b\":[[2,%u,%u,\"%u%%\"]]}",
                 mins, secs, mins,
                 (unsigned)heap_pct, (unsigned)hcol, (unsigned)heap_pct);
        st->patches_sent++;
        st->emit("pui.patch", patch, st->cb_ctx);
    } else if (st->home_active) {
        char b0[8], b1[8];
        pui_b64_encode(&s0, 1u, b0, sizeof b0);
        pui_b64_encode(&s1, 1u, b1, sizeof b1);
        char patch[260];
        snprintf(patch, sizeof patch,
                 "{\"w\":[\"demo\",\"live_graph\"],\"t\":[[0,\"%u.%02uV %u.%02uA\",255]],"
                 "\"g\":[[1,0,\"%s\"],[1,1,\"%s\"]]}",
                 (unsigned)(st->demo_vbus_mv / 1000u), (unsigned)((st->demo_vbus_mv % 1000u) / 10u),
                 (unsigned)(st->demo_ibus_ma / 1000u), (unsigned)((st->demo_ibus_ma % 1000u) / 10u),
                 b0, b1);
        st->patches_sent++;
        st->emit("pui.patch", patch, st->cb_ctx);

        snprintf(patch, sizeof patch,
                 "{\"w\":[\"sys\",\"status\"],\"b\":[[0,%u,%u,\"%u%% · %s\"]]}",
                 (unsigned)heap_pct, (unsigned)hcol, (unsigned)heap_pct, wlbl);
        st->patches_sent++;
        st->emit("pui.patch", patch, st->cb_ctx);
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
        for (size_t i = 0; i < PUI_MAX_WIDGETS; i++) if (st->widgets[i].used) nw++;
        for (size_t i = 0; i < PUI_MAX_ICONS; i++) if (st->icons[i].used) ni++;
        for (size_t i = 0; i < PUI_MAX_SCREENS; i++) if (st->screens[i].used) ns++;
        return snprintf(reply, cap,
            "{\"proto\":1,\"ble_registered\":%s,\"ble_peer\":\"%s\",\"ble_mtu\":%u,"
            "\"ble_sub_mode\":%d,\"ble_rx_msgs\":%lu,\"ble_tx_msgs\":%lu,"
            "\"mounts\":%d,\"screens\":%d,\"widgets\":%d,\"deck_len\":%u,\"icons\":%d,"
            "\"tree_rev\":%lu,\"active_path\":\"%s\",\"home_active\":%s,"
            "\"cache_hits\":%lu,\"cache_misses\":%lu,\"patches_sent\":%lu}",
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
            (unsigned long)st->patches_sent);
    }

    if (strcmp(op, "pui.open") == 0) {
        char path[40] = "/";
        (void)json_get_str(params, "path", path, sizeof path);
        if (!path[0]) snprintf(path, sizeof path, "/");
        uint32_t have = 0u;
        (void)json_get_u32(params, "have", &have);

        st->home_active = false;
        snprintf(st->active_path, sizeof st->active_path, "%s", path);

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

        pui_screen_t *sc = find_screen(st, path);
        if (!sc) return -11;
        bool hit = (have != 0u && have == sc->hash);
        if (hit) {
            st->cache_hits++;
            return snprintf(reply, cap,
                "{\"hit\":true,\"path\":\"%s\",\"hash\":%lu,\"v\":%s}",
                sc->path, (unsigned long)sc->hash, sc->vals);
        }
        st->cache_misses++;
        return snprintf(reply, cap,
            "{\"hit\":false,\"path\":\"%s\",\"hash\":%lu,\"s\":%s,\"v\":%s}",
            sc->path, (unsigned long)sc->hash, sc->schema, sc->vals);
    }

    if (strcmp(op, "pui.home") == 0) {
        st->home_active = true;
        st->active_path[0] = '\0';

        char deck_str[256];
        format_deck_json(st, deck_str, sizeof deck_str);
        size_t o = 0;
        o = append_s(reply, cap, o, "{\"deck\":");
        o = append_s(reply, cap, o, deck_str);
        o = append_s(reply, cap, o, ",\"items\":[");
        bool first = true;
        for (uint8_t i = 0; i < st->deck_len; i++) {
            pui_widget_t *w = find_widget(st, st->deck[i].mod, st->deck[i].wid);
            if (!w) continue;
            uint32_t have = find_have_widget_hash(params, w->mod, w->wid);
            bool hit = (have != 0u && have == w->hash);
            if (hit) st->cache_hits++;
            else st->cache_misses++;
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
            char meta[64];
            if (hit) {
                snprintf(meta, sizeof meta, ",\"icon\":%lu,\"hit\":true,\"hash\":%lu",
                         (unsigned long)w->icon, (unsigned long)w->hash);
            } else {
                snprintf(meta, sizeof meta, ",\"icon\":%lu,\"hash\":%lu",
                         (unsigned long)w->icon, (unsigned long)w->hash);
            }
            o = append_s(reply, cap, o, meta);
            if (!hit) {
                o = append_s(reply, cap, o, ",\"s\":");
                o = append_s(reply, cap, o, w->schema);
            }
            o = append_s(reply, cap, o, ",\"v\":");
            o = append_s(reply, cap, o, w->vals);
            o = append_s(reply, cap, o, "}");
        }
        o = append_s(reply, cap, o, "]}");
        return (int)o;
    }

    if (strcmp(op, "pui.home_set") == 0) {
        char deck_raw[256];
        if (!json_get_raw(params, "deck", deck_raw, sizeof deck_raw)) return -1;
        if (!pui_core_load_deck_json(st, deck_raw)) return -1;
        char norm[256];
        format_deck_json(st, norm, sizeof norm);
        if (st->on_deck_save) st->on_deck_save(norm, st->cb_ctx);
        emit_tree_changed(st);
        return snprintf(reply, cap, "{\"ok\":true,\"deck\":%s}", norm);
    }

    if (strcmp(op, "pui.widgets") == 0) {
        size_t o = 0;
        o = append_s(reply, cap, o, "{\"widgets\":[");
        bool first = true;
        for (size_t i = 0; i < PUI_MAX_WIDGETS; i++) {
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
            /* No filter -> return all registered icons */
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
        return snprintf(reply, cap, "{\"closed\":true}");
    }

    if (strcmp(op, "pui.act") == 0) {
        char path[40] = {0};
        int32_t act_id = 0, val = 0;
        (void)json_get_str(params, "path", path, sizeof path);
        (void)json_get_i32(params, "id", &act_id);
        bool has_val = json_get_i32(params, "val", &val);

        /* Built-in demo interactive actions */
        if (strcmp(path, "/demo") == 0 || strcmp(path, "/demo/graph") == 0 ||
            strcmp(path, "/demo/graph/opts") == 0 ||
            strcmp(path, "/demo/bars") == 0 || strcmp(path, "/demo/plain") == 0) {
            if (act_id >= 20 && act_id <= 24) {
                /* Toggle Y-axis channel (0=VBUS, 1=IBUS, 2=CC1, 3=CC2, 4=PWR) */
                static const char *const k_ch[5] = { "VBUS", "IBUS", "CC1", "CC2", "Power" };
                uint8_t ch = (uint8_t)(act_id - 20);
                uint8_t next_mask = (uint8_t)(st->demo_gmask ^ (1u << ch));
                if (next_mask == 0u) next_mask = (uint8_t)(1u << ch); /* keep >= 1 channel on */
                st->demo_gmask = next_mask;
                refresh_demo_graph_vals(st);
                if (st->emit) {
                    pui_screen_t *opt = find_screen(st, "/demo/graph/opts");
                    if (opt && strcmp(st->active_path, "/demo/graph/opts") == 0) {
                        char opatch[PUI_VALS_MAX + 48];
                        snprintf(opatch, sizeof opatch, "{\"p\":\"/demo/graph/opts\",%s", opt->vals + 1);
                        st->patches_sent++;
                        st->emit("pui.patch", opatch, st->cb_ctx);
                    }
                }
                return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"%s %s\",\"vibe\":\"short\"}",
                                k_ch[ch], (st->demo_gmask & (1u << ch)) ? "ON" : "OFF");
            }
            if (act_id == 25) {
                /* Reset graph viewport to LIVE */
                refresh_demo_graph_vals(st);
                if (st->emit) {
                    char g_arr[420], patch[600];
                    build_demo_graph_series_json(st, 0u, 1u, 64u, g_arr, sizeof g_arr);
                    snprintf(patch, sizeof patch,
                             "{\"p\":\"/demo/graph\",\"gage\":0,\"gstr\":1,\"gpan\":0,\"gview\":32,\"gtot\":%u,\"g\":%s}",
                             (unsigned)st->demo_hist_n, g_arr);
                    st->patches_sent++;
                    st->emit("pui.patch", patch, st->cb_ctx);
                }
                return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Live view\",\"vibe\":\"short\"}");
            }
            if (act_id == 91 && has_val) {
                /* Preemptive Zoom / Pan lookahead window slice! */
                uint16_t req_end = (uint16_t)((uint32_t)val & 0x3FFFu);
                uint8_t  scode   = (uint8_t)(((uint32_t)val >> 14) & 3u);
                uint8_t  dir     = (uint8_t)(((uint32_t)val >> 16) & 3u);
                bool     holding = ((((uint32_t)val >> 18) & 1u) != 0u);
                static const uint8_t k_str[4] = { 1u, 2u, 4u, 8u };
                uint8_t stride = k_str[scode];
                uint8_t win_pts = 80u;
                /* If user is actively holding button, bias buffer window ahead in travel direction */
                if (holding && dir == 1u) {
                    uint16_t bias = (uint16_t)(16u * stride);
                    req_end = (uint16_t)(req_end + bias);
                } else if (holding && dir == 2u) {
                    uint16_t bias = (uint16_t)(16u * stride);
                    req_end = (req_end > bias) ? (uint16_t)(req_end - bias) : 0u;
                }
                uint16_t max_end = (st->demo_hist_n > (uint16_t)(8u * stride))
                                 ? (uint16_t)(st->demo_hist_n - (uint16_t)(8u * stride)) : 0u;
                if (req_end > max_end) req_end = max_end;
                char g_arr[560];
                build_demo_graph_series_json(st, req_end, stride, win_pts, g_arr, sizeof g_arr);
                return snprintf(reply, cap,
                    "{\"ok\":true,\"patch\":{\"p\":\"/demo/graph\","
                    "\"gm\":%u,\"gage\":%u,\"gstr\":%u,\"gtot\":%u,\"g\":%s}}",
                    (unsigned)st->demo_gmask, (unsigned)req_end, (unsigned)stride,
                    (unsigned)st->demo_hist_n, g_arr);
            }
            if (act_id == 1) {
                /* Cycle Y-axis reference line height, dash interval, and color */
                static const uint8_t ys[4]   = { 180u, 128u, 215u, 80u };
                static const uint8_t ons[4]  = { 4u, 1u, 7u, 2u };
                static const uint8_t gaps[4] = { 3u, 4u, 2u, 6u };
                static const uint8_t cols[4] = { 252u, 207u, 240u, 204u };
                static uint8_t step = 0;
                step = (uint8_t)((step + 1u) & 3u);
                st->demo_yline_y = ys[step];
                st->demo_yline_dash_on = ons[step];
                st->demo_yline_dash_gap = gaps[step];
                st->demo_yline_col = cols[step];
                refresh_demo_graph_vals(st);
                if (st->emit) {
                    char patch[180];
                    snprintf(patch, sizeof patch,
                             "{\"p\":\"/demo/graph\",\"y\":[[2,0,%u,3,%u,\"REF\",0,[%u,%u]]]}",
                             (unsigned)st->demo_yline_y, (unsigned)st->demo_yline_col,
                             (unsigned)st->demo_yline_dash_on, (unsigned)st->demo_yline_dash_gap);
                    st->patches_sent++;
                    st->emit("pui.patch", patch, st->cb_ctx);
                }
                return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Y-line updated\"}");
            }
            if (act_id == 2) {
                st->demo_alert_on = !st->demo_alert_on;
                refresh_demo_graph_vals(st);
                if (st->emit) {
                    char patch[128];
                    snprintf(patch, sizeof patch,
                             "{\"p\":\"/demo/graph\",\"a\":[[3,%d,\"HIGH\",240]]}",
                             st->demo_alert_on ? 1 : 0);
                    st->patches_sent++;
                    st->emit("pui.patch", patch, st->cb_ctx);
                }
                return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Alert %s\"}",
                                st->demo_alert_on ? "ON" : "OFF");
            }
            if (act_id == 4) {
                if (st->emit) st->emit("pui.toast", "{\"text\":\"Hello from BTGW!\",\"ms\":2200}", st->cb_ctx);
                return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Hello from BTGW!\"}");
            }
            if (act_id == 5) {
                if (st->emit) st->emit("pui.vibe", "{\"pat\":\"double\"}", st->cb_ctx);
                return snprintf(reply, cap, "{\"ok\":true,\"vibe\":\"double\"}");
            }
            if (act_id == 10) {
                if (has_val) {
                    if (val < 100) val = 100;
                    if (val > 1300) val = 1300;
                    st->demo_limit_w = val;
                    refresh_demo_bars_vals(st);
                    if (st->emit) {
                        pui_screen_t *sc = find_screen(st, "/demo/bars");
                        if (sc) {
                            char patch[PUI_VALS_MAX + 40];
                            snprintf(patch, sizeof patch, "{\"p\":\"/demo/bars\",%s", sc->vals + 1);
                            st->patches_sent++;
                            st->emit("pui.patch", patch, st->cb_ctx);
                        }
                    }
                    return snprintf(reply, cap, "{\"ok\":true,\"val\":%ld,\"vibe\":\"short\"}", (long)val);
                }
                return snprintf(reply, cap,
                    "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"/demo/bars\",\"act\":10,"
                    "\"title\":\"Output Limit\",\"hint\":\"100 - 1300 W (50W)\","
                    "\"mode\":\"linear\",\"min\":100,\"max\":1300,\"step\":50,\"val\":%ld,\"unit\":\"W\"}}",
                    (long)st->demo_limit_w);
            }
            if (act_id == 11) {
                bool has_ok = (json_find_key(params, "ok") != NULL);
                if (st->demo_output_on && !has_val && !has_ok) {
                    return snprintf(reply, cap,
                        "{\"ok\":true,\"modal\":{\"kind\":\"confirm\",\"path\":\"/demo/bars\",\"act\":11,"
                        "\"title\":\"Turn Output OFF?\",\"body\":\"Connected loads will lose power.\",\"bg\":224}}");
                }
                st->demo_output_on = has_val ? (val != 0) : (has_ok ? false : true);
                refresh_demo_bars_vals(st);
                if (st->emit) {
                    pui_screen_t *sc = find_screen(st, "/demo/bars");
                    if (sc) {
                        char patch[PUI_VALS_MAX + 40];
                        snprintf(patch, sizeof patch, "{\"p\":\"/demo/bars\",%s", sc->vals + 1);
                        st->patches_sent++;
                        st->emit("pui.patch", patch, st->cb_ctx);
                    }
                }
                return snprintf(reply, cap, "{\"ok\":true,\"output\":%s,\"vibe\":\"short\"}",
                                st->demo_output_on ? "true" : "false");
            }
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
        bool has_s = json_get_raw(params, "s", schema, sizeof schema);
        bool has_v = json_get_raw(params, "v", vals, sizeof vals);
        if (!has_s) {
            /* Values-only live update: keep cached schema & hash intact, emit patch only if active */
            if (!has_v) return -1;
            pui_screen_t *sc = find_screen(st, path);
            if (!sc) return -11;
            snprintf(sc->vals, sizeof sc->vals, "%s", vals);
            if (st->emit && strcmp(st->active_path, path) == 0 && vals[0] == '{' && vals[1] != '}') {
                static char pv_ev[PUI_VALS_MAX + 64];
                int pn = snprintf(pv_ev, sizeof pv_ev, "{\"p\":\"%s\",%s", sc->path, sc->vals + 1);
                if (pn > 0 && (size_t)pn < sizeof pv_ev) {
                    st->patches_sent++;
                    st->emit("pui.patch", pv_ev, st->cb_ctx);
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
            static char rep_ev[PUI_SCHEMA_MAX + PUI_VALS_MAX + 96];
            snprintf(rep_ev, sizeof rep_ev,
                     "{\"path\":\"%s\",\"hash\":%lu,\"s\":%s,\"v\":%s}",
                     sc->path, (unsigned long)sc->hash, sc->schema, sc->vals);
            st->emit("pui.replace", rep_ev, st->cb_ctx);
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
        bool has_s = json_get_raw(params, "s", schema, sizeof schema);
        bool has_v = json_get_raw(params, "v", vals, sizeof vals);
        if (!has_s) {
            /* Values-only widget update: keep schema & hash intact, push patch only if pinned on active Home Deck */
            if (!has_v) return -1;
            pui_widget_t *w = find_widget(st, mod, wid);
            if (!w) return -11;
            snprintf(w->vals, sizeof w->vals, "%s", vals);
            if (st->emit && st->home_active && vals[0] == '{' && vals[1] != '}') {
                bool pinned = false;
                for (uint8_t i = 0; i < st->deck_len; i++) {
                    if (strcmp(st->deck[i].mod, mod) == 0 && strcmp(st->deck[i].wid, wid) == 0) {
                        pinned = true;
                        break;
                    }
                }
                if (pinned) {
                    static char wv_ev[PUI_W_VALS_MAX + 64];
                    int wn = snprintf(wv_ev, sizeof wv_ev,
                                      "{\"w\":[\"%s\",\"%s\"],%s", mod, wid, w->vals + 1);
                    if (wn > 0 && (size_t)wn < sizeof wv_ev) {
                        st->patches_sent++;
                        st->emit("pui.patch", wv_ev, st->cb_ctx);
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
        return snprintf(out_frame, cap,
                        "{\"id\":%ld,\"ok\":true,\"result\":{\"rev\":%lu}}",
                        (long)id, (unsigned long)st->tree_rev);
    }

    char res[960];
    int rc = pui_core_dispatch(st, op, params, res, sizeof res);
    if (rc < 0) {
        return snprintf(out_frame, cap,
                        "{\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\"}}",
                        (long)id, rc == -11 ? "not_found" : "bad_request");
    }
    return snprintf(out_frame, cap, "{\"id\":%ld,\"ok\":true,\"result\":%s}",
                    (long)id, res);
}

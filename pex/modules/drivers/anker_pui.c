#include "anker_pui.h"

#if defined(PEX_TARGET_h3) || defined(PEX_TARGET_m33) || defined(PEX_TARGET_c5) || \
    defined(PEX_TARGET_c6) || defined(PEX_TARGET_m0p)
#include "pex.h"
#define snprintf pex_snprintf
#else
#include <stdio.h>
#ifndef PEX_PTR_TABLE
#define PEX_PTR_TABLE
#endif
#endif
#include <string.h>

/* Action IDs matching /anker/... menu rows */
enum {
    /* C1000 (A1761) */
    ACT_AC_TOGGLE        = 101,
    ACT_SMART_AC         = 102,
    ACT_AC_TIMER         = 103,
    ACT_DC_TOGGLE        = 104,
    ACT_CAR_SAVE         = 105,
    ACT_DC_TIMER         = 106,

    ACT_AC_LIMIT         = 201,
    ACT_ULTRA_FAST       = 202,

    ACT_SCREEN_TOGGLE    = 301,
    ACT_AMBIENT_CYCLE    = 302,
    ACT_BRIGHT_CYCLE     = 303,
    ACT_TEMP_UNIT        = 304,
    ACT_PORT_MEMORY      = 305,
    ACT_DEV_TIMEOUT      = 306,
    ACT_SCR_TIMEOUT      = 307,

    ACT_GRAPH_IN         = 401,
    ACT_GRAPH_OUT        = 402,
    ACT_GRAPH_SOLAR      = 403,
    ACT_GRAPH_RESET      = 404,
    ACT_GRAPH_SEP_Y      = 405,

    /* Prime 160W (A2687) */
    ACT_P160_C1_TOGGLE   = 501,
    ACT_P160_C2_TOGGLE   = 502,
    ACT_P160_C3_TOGGLE   = 503,
    ACT_P160_MODE        = 504,
    ACT_P160_BRIGHT      = 505,
    ACT_P160_SCREEN_OFF  = 506,
    ACT_P160_GYRO        = 507,
    ACT_P160_SCREENSAVER = 508,

    ACT_P160_G_TOTAL     = 520,
    ACT_P160_G_C1        = 521,
    ACT_P160_G_C2        = 522,
    ACT_P160_G_C3        = 523,
    ACT_P160_G_RESET     = 524,
    ACT_P160_G_REFRESH   = 525,
    ACT_P160_G_SEP_Y     = 526,

    ACT_GRAPH_VIEW       = 91,
};

/* GColor8 palette constants (ARGB8888 -> 2-bit per channel + 0xC0 alpha) */
enum {
    COL_RED    = 240u, /* 0xF0 */
    COL_ORANGE = 244u, /* 0xF4 */
    COL_YELLOW = 252u, /* 0xFC */
    COL_GREEN  = 204u, /* 0xCC */
    COL_CYAN   = 207u, /* 0xCF */
    COL_COBALT = 199u, /* 0xC7 */
    COL_OXFORD = 193u, /* 0xC1 */
    COL_DKGRAY = 213u, /* 0xD5 */
    COL_LTGRAY = 234u, /* 0xEA */
    COL_WHITE  = 255u, /* 0xFF */
    COL_DKRED  = 224u, /* 0xE0 */
};

static const char B64_TAB[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t b64_enc(const uint8_t *in, size_t len, char *out, size_t cap) {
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

static size_t append_s(char *dst, size_t cap, size_t off, const char *s) {
    if (!dst || !s || cap == 0u) return off;
    while (*s && off + 1u < cap) dst[off++] = *s++;
    dst[off] = '\0';
    return off;
}

static uint8_t quant_w(uint16_t w, uint16_t max_w) {
    if (w >= max_w) return 250u;
    return (uint8_t)(((uint32_t)w * 250u) / (uint32_t)max_w);
}

static uint8_t quant_i64_range(int64_t val, int64_t lo, int64_t hi) {
    if (hi <= lo) hi = lo + 1ll;
    if (val <= lo) return 0u;
    if (val >= hi) return 255u;
    uint64_t span = (uint64_t)(hi - lo);
    uint64_t q = ((uint64_t)(val - lo) * 255ull + (span / 2ull)) / span;
    return (uint8_t)(q > 255ull ? 255u : q);
}

static uint8_t c1000_quant_ch(const anker_pui_dev_t *d, uint8_t ch, uint32_t w) {
    int64_t lo = (d->sep_y && ch < 3u) ? (int64_t)d->ch_ymin[ch] : (int64_t)d->y_min;
    int64_t hi = (d->sep_y && ch < 3u) ? (int64_t)d->ch_ymax[ch] : (int64_t)d->y_max;
    return quant_i64_range((int64_t)w, lo, hi);
}

static uint8_t p160_quant_ch_dw(const anker_pui_dev_t *d, uint8_t ch, uint32_t dw) {
    int64_t lo = (int64_t)((d->sep_y && ch < 4u) ? d->ch_ymin[ch] : d->y_min) * 10ll;
    int64_t hi = (int64_t)((d->sep_y && ch < 4u) ? d->ch_ymax[ch] : d->y_max) * 10ll;
    return quant_i64_range((int64_t)dw, lo, hi);
}

static const char *ak_style_name(uint8_t st) {
    static PEX_PTR_TABLE const char *k_st[9] = {
        "Solid 1px", "Solid 1px", "Solid 2px", "Dashed",
        "Dotted", "Dots", "Line+Dots", "Bars", "Step"
    };
    return (st <= 8u) ? k_st[st] : "Solid 1px";
}

static void ak_color_name(uint8_t col, char *out, size_t cap) {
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

typedef struct {
    const char *name;
    uint8_t     icon;
    uint8_t     def_style;
    uint8_t     def_color;
} ak_ch_spec_t;

static PEX_PTR_TABLE ak_ch_spec_t K_C1000_CH[3] = {
    { "Input",  1u, 2u, COL_GREEN  },
    { "Output", 3u, 3u, COL_YELLOW },
    { "Solar",  5u, 7u, COL_CYAN   },
};

static PEX_PTR_TABLE ak_ch_spec_t K_P160_CH[4] = {
    { "Total", 1u, 2u, COL_ORANGE },
    { "C1",    4u, 3u, COL_CYAN   },
    { "C2",    4u, 1u, COL_GREEN  },
    { "C3",    4u, 4u, COL_YELLOW },
};

static void anker_init_scales(anker_pui_dev_t *d, uint8_t kind) {
    if (!d) return;
    d->sep_y = false;
    if (kind == ANKER_PUI_KIND_P160) {
        d->y_min = 0;
        d->y_max = 160;
        for (uint8_t c = 0u; c < 4u; c++) {
            d->ch_ymin[c]  = 0;
            d->ch_ymax[c]  = 160;
            d->ch_style[c] = K_P160_CH[c].def_style;
            d->ch_color[c] = K_P160_CH[c].def_color;
        }
    } else {
        d->y_min = 0;
        d->y_max = 1800;
        for (uint8_t c = 0u; c < 3u; c++) {
            d->ch_ymin[c]  = 0;
            d->ch_ymax[c]  = 1800;
            d->ch_style[c] = K_C1000_CH[c].def_style;
            d->ch_color[c] = K_C1000_CH[c].def_color;
        }
        d->ch_ymin[3]  = 0;
        d->ch_ymax[3]  = 1800;
        d->ch_style[3] = 1u;
        d->ch_color[3] = COL_WHITE;
    }
}

static bool anker_has_custom_style(const anker_pui_dev_t *d, uint8_t kind) {
    uint8_t n = (kind == ANKER_PUI_KIND_P160) ? 4u : 3u;
    const ak_ch_spec_t *sp = (kind == ANKER_PUI_KIND_P160) ? K_P160_CH : K_C1000_CH;
    for (uint8_t c = 0u; c < n; c++) {
        if (d->ch_style[c] != sp[c].def_style || d->ch_color[c] != sp[c].def_color) return true;
    }
    return false;
}

static size_t append_anker_scale_json(const anker_pui_dev_t *d, uint8_t kind,
                                      bool inc_lbls, char *out, size_t cap, size_t o) {
    uint8_t n = (kind == ANKER_PUI_KIND_P160) ? 4u : 3u;
    const ak_ch_spec_t *sp = (kind == ANKER_PUI_KIND_P160) ? K_P160_CH : K_C1000_CH;
    int32_t def_max = (kind == ANKER_PUI_KIND_P160) ? 160 : 1800;
    bool need_gsy = d->sep_y;
    for (uint8_t c = 0u; c < n && !need_gsy; c++) {
        if (d->ch_ymin[c] != 0 || d->ch_ymax[c] != def_max) need_gsy = true;
    }
    char tmp[112];
    if (inc_lbls && (d->y_min != 0 || d->y_max != def_max)) {
        snprintf(tmp, sizeof tmp,
                 ",\"gsep\":%u,\"gy\":[%ld,%ld],\"ymin\":\"%ldW\",\"ymax\":\"%ldW\"",
                 d->sep_y ? 1u : 0u, (long)d->y_min, (long)d->y_max,
                 (long)d->y_min, (long)d->y_max);
    } else {
        snprintf(tmp, sizeof tmp,
                 ",\"gsep\":%u,\"gy\":[%ld,%ld]",
                 d->sep_y ? 1u : 0u, (long)d->y_min, (long)d->y_max);
    }
    o = append_s(out, cap, o, tmp);
    if (need_gsy) {
        o = append_s(out, cap, o, ",\"gsy\":[");
        for (uint8_t c = 0u; c < n; c++) {
            snprintf(tmp, sizeof tmp, "%s[%u,%ld,%ld]", c ? "," : "",
                     (unsigned)c, (long)d->ch_ymin[c], (long)d->ch_ymax[c]);
            o = append_s(out, cap, o, tmp);
        }
        o = append_s(out, cap, o, "]");
    }

    if (anker_has_custom_style(d, kind)) {
        o = append_s(out, cap, o, ",\"gss\":[");
        bool first = true;
        for (uint8_t c = 0u; c < n; c++) {
            if (d->ch_style[c] == sp[c].def_style && d->ch_color[c] == sp[c].def_color) continue;
            snprintf(tmp, sizeof tmp, "%s[%u,%u,%u]", first ? "" : ",",
                     (unsigned)c, (unsigned)d->ch_style[c], (unsigned)d->ch_color[c]);
            o = append_s(out, cap, o, tmp);
            first = false;
        }
        o = append_s(out, cap, o, "]");
    }
    return o;
}

static uint16_t rd_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

/* Tiny JSON key parsers for anker.pui_act params */
static const char *skip_ws(const char *p) {
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static const char *find_key(const char *json, const char *key) {
    if (!json || !key) return NULL;
    size_t klen = strlen(key);
    const char *p = json;
    while (*p) {
        if (*p == '"') {
            const char *ks = ++p;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p += 2;
                else p++;
            }
            size_t len = (size_t)(p - ks);
            if (*p == '"') p++;
            p = skip_ws(p);
            if (*p == ':') {
                const char *val = skip_ws(p + 1);
                if (len == klen && memcmp(ks, key, klen) == 0) return val;
            }
        } else {
            p++;
        }
    }
    return NULL;
}

static bool get_i32(const char *json, const char *key, int32_t *out) {
    const char *v = find_key(json, key);
    if (!v) return false;
    bool neg = false;
    if (*v == '-') { neg = true; v++; }
    if (*v < '0' || *v > '9') return false;
    int32_t n = 0;
    while (*v >= '0' && *v <= '9') n = n * 10 + (*v++ - '0');
    if (out) *out = neg ? -n : n;
    return true;
}

static bool get_bool(const char *json, const char *key, bool *out) {
    const char *v = find_key(json, key);
    if (!v) return false;
    if (strncmp(v, "true", 4) == 0) { if (out) *out = true; return true; }
    if (strncmp(v, "false", 5) == 0) { if (out) *out = false; return true; }
    return false;
}

static bool get_str(const char *json, const char *key, char *out, size_t cap) {
    if (!out || cap == 0u) return false;
    out[0] = '\0';
    const char *v = find_key(json, key);
    if (!v || *v != '"') return false;
    v++;
    size_t o = 0;
    while (*v && *v != '"') {
        char ch = *v++;
        if (ch == '\\' && *v) ch = *v++;
        if (o + 1u < cap) out[o++] = ch;
    }
    out[o] = '\0';
    return true;
}

/* ---- Shared Formatting Helpers ---- */

static uint8_t soc_color(const anker_c1000_state_t *s) {
    if (s->bms_state_major == 1u || s->total_input_w > s->total_output_w) return COL_CYAN;
    if (s->battery_pct <= 15u) return COL_RED;
    if (s->battery_pct <= 35u) return COL_YELLOW;
    return COL_GREEN;
}

static const char *bms_short(uint8_t st) {
    if (st == 1u) return "Chg";
    if (st == 2u) return "Dis";
    return "Idl";
}

static const char *bms_name(uint8_t st) {
    if (st == 1u) return "Charging";
    if (st == 2u) return "Discharging";
    return "Standby";
}

static const char *port_state_str(uint8_t st, uint16_t w) {
    if (w > 0u || st == 2u) return "Output";
    if (st == 1u) return "Input";
    return "Idle";
}

static const char *ambient_name(uint8_t v) {
    static PEX_PTR_TABLE const char *k[] = { "Off", "Low", "Med", "High", "SOS" };
    return (v < 5u) ? k[v] : "Off";
}

static const char *bright_name(uint8_t v) {
    if (v <= 1u) return "Low";
    if (v == 2u) return "Med";
    return "High";
}

static const char *p160_mode_name(uint8_t m) {
    if (m == 0u) return "AI";
    if (m == 1u) return "Std";
    return "Cust";
}

static const char *p160_soff_name(uint8_t v) {
    static PEX_PTR_TABLE const char *k[] = { "30s", "1m", "5m", "30m", "12h" };
    return (v < 5u) ? k[v] : "5m";
}

static uint32_t p160_soff_to_sec(uint8_t v) {
    static const uint32_t k[] = { 30u, 60u, 300u, 1800u, 43200u };
    return (v < 5u) ? k[v] : 300u;
}

static uint8_t p160_sec_to_soff(int32_t val) {
    if (val >= 0 && val <= 4) return (uint8_t)val;
    if (val <= 30) return 0u;
    if (val <= 60) return 1u;
    if (val <= 300) return 2u;
    if (val <= 1800) return 3u;
    return 4u;
}

static void fmt_p160_total_w(uint16_t tenths, char *buf, size_t cap) {
    if (tenths == 0u) {
        snprintf(buf, cap, "0W");
    } else if (tenths < 1000u) {
        snprintf(buf, cap, "%u.%uW", (unsigned)(tenths / 10u), (unsigned)(tenths % 10u));
    } else {
        snprintf(buf, cap, "%uW", (unsigned)((tenths + 5u) / 10u));
    }
}

static uint16_t mw_to_w_round(uint32_t mw) {
    return (uint16_t)((mw + 500u) / 1000u);
}

static void fmt_temp(int16_t temp_c, uint8_t unit, char *buf, size_t cap) {
    if (unit) {
        int32_t f = ((int32_t)temp_c * 9) / 5 + 32;
        snprintf(buf, cap, "%ldF", (long)f);
    } else {
        snprintf(buf, cap, "%ldC", (long)temp_c);
    }
}

static void fmt_rem(uint16_t tenths_h, char *buf, size_t cap) {
    if (tenths_h == 0u || tenths_h > 9990u) {
        snprintf(buf, cap, "--");
    } else if (tenths_h < 10u) {
        snprintf(buf, cap, "%um", (unsigned)(tenths_h * 6u));
    } else {
        snprintf(buf, cap, "%u.%uh", (unsigned)(tenths_h / 10u), (unsigned)(tenths_h % 10u));
    }
}

static void fmt_rem_hm(uint16_t tenths_h, char *buf, size_t cap) {
    if (tenths_h == 0u || tenths_h > 9990u) {
        buf[0] = '\0';
        return;
    }
    uint32_t mins = (uint32_t)tenths_h * 6u;
    uint32_t h = mins / 60u;
    uint32_t m = mins % 60u;
    if (h == 0u) snprintf(buf, cap, "%lum", (unsigned long)m);
    else if (m == 0u || h >= 100u) snprintf(buf, cap, "%luh", (unsigned long)h);
    else snprintf(buf, cap, "%luh%02lum", (unsigned long)h, (unsigned long)m);
}

static void fmt_dur_s(uint32_t sec, char *buf, size_t cap) {
    if (sec == 0u) { snprintf(buf, cap, "Off"); return; }
    if (sec < 60u) { snprintf(buf, cap, "%lus", (unsigned long)sec); return; }
    uint32_t h = sec / 3600u;
    uint32_t m = (sec % 3600u) / 60u;
    if (h == 0u) snprintf(buf, cap, "%lum", (unsigned long)m);
    else if (m == 0u) snprintf(buf, cap, "%luh", (unsigned long)h);
    else snprintf(buf, cap, "%luh%lum", (unsigned long)h, (unsigned long)m);
}

static void fmt_dur_min(uint16_t mins, char *buf, size_t cap) {
    if (mins == 0u) { snprintf(buf, cap, "Never"); return; }
    if (mins < 60u) { snprintf(buf, cap, "%um", (unsigned)mins); return; }
    uint16_t h = mins / 60u;
    uint16_t m = mins % 60u;
    if (m == 0u) snprintf(buf, cap, "%uh", (unsigned)h);
    else snprintf(buf, cap, "%uh%um", (unsigned)h, (unsigned)m);
}

static uint16_t total_usb_w(const anker_c1000_state_t *s) {
    return (uint16_t)(s->pd1_w + s->pd2_w + s->usb1_w + s->usb2_w + s->usb3_w + s->usb4_w);
}

static void refresh_any_mounted(anker_pui_t *p) {
    if (!p) return;
    bool any = p->mounted;
    for (uint8_t i = 0; i < ANKER_PUI_MAX_DEVS; i++) {
        if (p->devs[i].mounted) any = true;
    }
    p->any_mounted = any;
}

static int bus_invoke(anker_pui_t *p, const char *op, const char *params) {
    if (!p || !p->bus_call) return -1;
    char rep[128];
    return p->bus_call(op, params, rep, sizeof rep, p->ctx);
}

static int push_screen(anker_pui_t *p, const char *path, const char *schema, const char *vals) {
    int n;
    if (schema) {
        n = snprintf(p->tx_req, sizeof p->tx_req, "{\"path\":\"%s\",\"s\":%s,\"v\":%s}",
                     path, schema, vals);
    } else {
        n = snprintf(p->tx_req, sizeof p->tx_req, "{\"path\":\"%s\",\"v\":%s}", path, vals);
    }
    if (n <= 0 || (size_t)n >= sizeof p->tx_req) return -1;
    return bus_invoke(p, "pui.screen", p->tx_req);
}

static void remove_screen(anker_pui_t *p, const char *path) {
    int n = snprintf(p->tx_req, sizeof p->tx_req, "{\"path\":\"%s\",\"remove\":true}", path);
    if (n > 0 && (size_t)n < sizeof p->tx_req) {
        (void)bus_invoke(p, "pui.screen", p->tx_req);
    }
}

static int push_widget(anker_pui_t *p, const char *wid, const char *title, const char *size,
                       uint32_t icon, const char *target, const char *schema, const char *vals) {
    int n;
    if (schema) {
        n = snprintf(p->tx_req, sizeof p->tx_req,
                     "{\"mod\":\"anker\",\"wid\":\"%s\",\"title\":\"%s\",\"size\":\"%s\","
                     "\"icon\":%lu,\"target\":\"%s\",\"s\":%s,\"v\":%s}",
                     wid, title, size, (unsigned long)icon, target, schema, vals);
    } else {
        n = snprintf(p->tx_req, sizeof p->tx_req,
                     "{\"mod\":\"anker\",\"wid\":\"%s\",\"v\":%s}", wid, vals);
    }
    if (n <= 0 || (size_t)n >= sizeof p->tx_req) return -1;
    return bus_invoke(p, "pui.widget", p->tx_req);
}

static void remove_widget(anker_pui_t *p, const char *wid) {
    int n = snprintf(p->tx_req, sizeof p->tx_req,
                     "{\"mod\":\"anker\",\"wid\":\"%s\",\"remove\":true}", wid);
    if (n > 0 && (size_t)n < sizeof p->tx_req) {
        (void)bus_invoke(p, "pui.widget", p->tx_req);
    }
}

static void slot_base_path(const anker_pui_t *p, uint8_t slot, uint8_t kind,
                           char *out, size_t cap) {
    if (p->legacy_mode && slot == 0u && kind == ANKER_PUI_KIND_C1000) {
        snprintf(out, cap, "/anker");
    } else if (kind == ANKER_PUI_KIND_P160) {
        snprintf(out, cap, "/anker/p160_%u", (unsigned)slot);
    } else {
        snprintf(out, cap, "/anker/c1000_%u", (unsigned)slot);
    }
}

/* ---- Static Sub-Screen & Widget Schemas ---- */

static const char K_SCHEMA_USB[] =
    "{\"kind\":\"menu\",\"title\":\"USB Ports\",\"rows\":["
    "{\"id\":0,\"t\":\"USB-C1 (PD1)\",\"icon\":4},"
    "{\"id\":1,\"t\":\"USB-C2 (PD2)\",\"icon\":4},"
    "{\"id\":2,\"t\":\"USB-A1\",\"icon\":4},"
    "{\"id\":3,\"t\":\"USB-A2\",\"icon\":4},"
    "{\"id\":4,\"t\":\"USB-A3\",\"icon\":4},"
    "{\"id\":5,\"t\":\"USB-A4\",\"icon\":4},"
    "{\"id\":6,\"t\":\"Total USB\",\"icon\":1}]}";

static const char K_SCHEMA_INVERTER[] =
    "{\"kind\":\"menu\",\"title\":\"Inverter & DC\",\"rows\":["
    "{\"id\":0,\"t\":\"AC Inverter\",\"icon\":3,\"act\":101},"
    "{\"id\":1,\"t\":\"AC Output\",\"icon\":1},"
    "{\"id\":2,\"t\":\"Smart AC Off\",\"icon\":11,\"act\":102},"
    "{\"id\":3,\"t\":\"AC Timer\",\"icon\":14,\"act\":103},"
    "{\"id\":4,\"t\":\"DC / Car Out\",\"icon\":3,\"act\":104},"
    "{\"id\":5,\"t\":\"DC Output\",\"icon\":1},"
    "{\"id\":6,\"t\":\"Car Pwr Save\",\"icon\":11,\"act\":105},"
    "{\"id\":7,\"t\":\"DC Timer\",\"icon\":14,\"act\":106}]}";

static const char K_SCHEMA_CHARGING[] =
    "{\"kind\":\"menu\",\"title\":\"Charging\",\"rows\":["
    "{\"id\":0,\"t\":\"Total Input\",\"icon\":1},"
    "{\"id\":1,\"t\":\"AC Charge\",\"icon\":3},"
    "{\"id\":2,\"t\":\"Solar / DC\",\"icon\":5},"
    "{\"id\":3,\"t\":\"AC Limit\",\"icon\":22,\"act\":201},"
    "{\"id\":4,\"t\":\"Ultra-Fast\",\"icon\":1,\"act\":202},"
    "{\"id\":5,\"t\":\"BMS State\",\"icon\":2},"
    "{\"id\":6,\"t\":\"Expansion\",\"icon\":2}]}";

static const char K_SCHEMA_DISPLAY[] =
    "{\"kind\":\"menu\",\"title\":\"Display & Pwr\",\"rows\":["
    "{\"id\":0,\"t\":\"C1000 Screen\",\"icon\":15,\"act\":301},"
    "{\"id\":1,\"t\":\"Ambient Light\",\"icon\":15,\"act\":302},"
    "{\"id\":2,\"t\":\"Brightness\",\"icon\":5,\"act\":303},"
    "{\"id\":3,\"t\":\"Temp Unit\",\"icon\":6,\"act\":304},"
    "{\"id\":4,\"t\":\"Port Memory\",\"icon\":11,\"act\":305},"
    "{\"id\":5,\"t\":\"Auto-Off\",\"icon\":14,\"act\":306},"
    "{\"id\":6,\"t\":\"Screen Time\",\"icon\":14,\"act\":307}]}";

static const char K_SCHEMA_SYSTEM[] =
    "{\"kind\":\"menu\",\"title\":\"C1000 System\",\"rows\":["
    "{\"id\":0,\"t\":\"Serial\",\"icon\":16},"
    "{\"id\":1,\"t\":\"Firmware\",\"icon\":16},"
    "{\"id\":2,\"t\":\"Grid Type\",\"icon\":3},"
    "{\"id\":3,\"t\":\"Batt Temp\",\"icon\":6},"
    "{\"id\":4,\"t\":\"Faults\",\"icon\":12},"
    "{\"id\":5,\"t\":\"Power Save\",\"icon\":11}]}";

/* Relocatable Home Deck Widget Schemas */
static const char K_WSCHEMA_C1000_HERO[] =
    "{\"el\":[{\"type\":\"bar\",\"hero\":1,\"fg\":204}]}";

static const char K_WSCHEMA_P160_HERO[] =
    "{\"el\":[{\"type\":\"text\",\"hero\":1,\"fg\":252}]}";

static const char K_WSCHEMA_POWER[] =
    "{\"el\":[{\"id\":0,\"type\":\"text\"},"
    "{\"id\":1,\"type\":\"graph\","
    "\"series\":[{\"st\":2,\"c\":204},{\"st\":3,\"d\":[3,2],\"fill\":1,\"c\":252,\"fc\":244}],"
    "\"y_lines\":[{\"id\":0,\"y\":70,\"st\":3,\"d\":[4,3],\"c\":207}]}]}";

static const char K_WSCHEMA_OUTPUTS[] =
    "{\"el\":[{\"id\":0,\"type\":\"text\"}]}";

/* ---- Parameterized Schema Builders (for per-slot paths) ---- */

static void fmt_schema_c1000_dash(const char *base, char *out, size_t cap) {
    snprintf(out, cap,
        "{\"kind\":\"canvas\",\"title\":\"C1000\","
        "\"btn\":{\"up\":\"%s/inverter\",\"sel\":\"%s/menu\",\"dn\":\"%s/usb\"},\"el\":["
        "{\"id\":0,\"type\":\"header\",\"bg\":204,\"fg\":255},"
        "{\"id\":1,\"type\":\"bar\",\"radial\":1,\"warn_lo\":15,\"warn_hi\":35},"
        "{\"id\":2,\"type\":\"card\",\"span\":\"half\",\"label\":\"IN\",\"fg\":204,\"bg\":193},"
        "{\"id\":3,\"type\":\"card\",\"span\":\"half\",\"label\":\"OUT\",\"fg\":252,\"bg\":193},"
        "{\"id\":4,\"type\":\"kv\",\"label\":\"Ports\",\"fg\":207},"
        "{\"id\":5,\"type\":\"kv\",\"label\":\"USB/Lim\",\"fg\":255},"
        "{\"id\":6,\"type\":\"footer\",\"fg\":234}]}",
        base, base, base);
}

static void fmt_schema_c1000_menu(const char *base, char *out, size_t cap) {
    snprintf(out, cap,
        "{\"kind\":\"menu\",\"title\":\"C1000 Menu\",\"rows\":["
        "{\"id\":0,\"t\":\"USB Ports (6)\",\"icon\":4,\"open\":\"%s/usb\"},"
        "{\"id\":1,\"t\":\"Inverter & DC\",\"icon\":3,\"open\":\"%s/inverter\"},"
        "{\"id\":2,\"t\":\"Charging\",\"icon\":1,\"open\":\"%s/charging\"},"
        "{\"id\":3,\"t\":\"Power Graph\",\"icon\":10,\"open\":\"%s/graph\"},"
        "{\"id\":4,\"t\":\"Display & Pwr\",\"icon\":15,\"open\":\"%s/display\"},"
        "{\"id\":5,\"t\":\"System\",\"icon\":16,\"open\":\"%s/system\"}]}",
        base, base, base, base, base, base);
}

static void fmt_schema_c1000_graph(const char *base, char *out, size_t cap) {
    snprintf(out, cap,
        "{\"kind\":\"canvas\",\"title\":\"C1000 Power\",\"el\":["
        "{\"id\":0,\"type\":\"header\",\"bg\":204},"
        "{\"id\":1,\"type\":\"text\",\"font\":2,\"align\":1},"
        "{\"id\":2,\"type\":\"graph\",\"box\":{\"h_pct\":54},"
        "\"nav\":1,\"view\":32,\"mask\":7,\"dt\":1000,\"opt\":\"%s/graph/opts\","
        "\"y_dec\":0,\"y_unit\":\"W\","
        "\"grid\":{\"c\":213,\"d\":[1,4]},"
        "\"series\":["
          "{\"st\":2,\"c\":204,\"u\":\"W\",\"tag\":\"IN\"},"
          "{\"st\":3,\"d\":[4,2],\"fill\":1,\"c\":252,\"fc\":244,\"u\":\"W\",\"tag\":\"OT\"},"
          "{\"st\":7,\"c\":207,\"u\":\"W\",\"tag\":\"SL\"}"
        "]},"
        "{\"id\":3,\"type\":\"alert\",\"c\":240},"
        "{\"id\":4,\"type\":\"footer\",\"fg\":234,\"t\":\"SEL:Mode HOLD:Opts\"}]}",
        base);
}

static void fmt_schema_c1000_graph_opts(const char *base, char *out, size_t cap) {
    snprintf(out, cap,
        "{\"kind\":\"menu\",\"title\":\"Power Graph\",\"rows\":["
        "{\"t\":\"Total Input W\",\"ic\":1,\"act\":401,\"lo\":\"%s/graph/y0\"},"
        "{\"t\":\"Total Output W\",\"ic\":3,\"act\":402,\"lo\":\"%s/graph/y1\"},"
        "{\"t\":\"Solar Input W\",\"ic\":5,\"act\":403,\"lo\":\"%s/graph/y2\"},"
        "{\"t\":\"AC Charge Limit\",\"ic\":22,\"act\":201},"
        "{\"t\":\"Follow Live\",\"ic\":14,\"act\":404},"
        "{\"t\":\"Y-Axis Scale\",\"ic\":22,\"open\":\"%s/graph/y\"},"
        "{\"t\":\"Separate Y-Axes\",\"ic\":22,\"act\":405,\"toggle\":true}]}",
        base, base, base, base);
}

static void fmt_schema_p160_dash(const char *base, char *out, size_t cap) {
    snprintf(out, cap,
        "{\"kind\":\"canvas\",\"title\":\"Prime 160W\","
        "\"btn\":{\"sel\":\"%s/graph\",\"up\":\"%s/menu\",\"dn\":\"%s/menu\"},\"el\":["
        "{\"id\":0,\"type\":\"header\",\"bg\":244,\"fg\":255},"
        "{\"id\":1,\"type\":\"text\",\"font\":\"xl\",\"align\":\"c\",\"fg\":252},"
        "{\"id\":2,\"type\":\"kv\",\"label\":\"C1\",\"fg\":207},"
        "{\"id\":3,\"type\":\"kv\",\"label\":\"C2\",\"fg\":204},"
        "{\"id\":4,\"type\":\"kv\",\"label\":\"C3\",\"fg\":252},"
        "{\"id\":5,\"type\":\"kv\",\"label\":\"Mode\",\"fg\":234},"
        "{\"id\":6,\"type\":\"footer\",\"fg\":234,\"t\":\"SEL:6h Graph UP:Menu\"}]}",
        base, base, base);
}

static void fmt_schema_p160_menu(const char *base, char *out, size_t cap) {
    snprintf(out, cap,
        "{\"kind\":\"menu\",\"title\":\"Prime 160W\",\"rows\":["
        "{\"id\":0,\"t\":\"6h Power Graph\",\"icon\":10,\"open\":\"%s/graph\"},"
        "{\"id\":1,\"t\":\"Port C1\",\"icon\":4,\"act\":501},"
        "{\"id\":2,\"t\":\"Port C2\",\"icon\":4,\"act\":502},"
        "{\"id\":3,\"t\":\"Port C3\",\"icon\":4,\"act\":503},"
        "{\"id\":4,\"t\":\"Power Mode\",\"icon\":1,\"act\":504},"
        "{\"id\":5,\"t\":\"Brightness\",\"icon\":5,\"act\":505},"
        "{\"id\":6,\"t\":\"Screen Off\",\"icon\":14,\"act\":506},"
        "{\"id\":7,\"t\":\"Gyroscope\",\"icon\":11,\"act\":507},"
        "{\"id\":8,\"t\":\"Screensaver\",\"icon\":15,\"act\":508}]}",
        base);
}

static void fmt_schema_p160_graph(const char *base, char *out, size_t cap) {
    snprintf(out, cap,
        "{\"kind\":\"canvas\",\"title\":\"Prime 6h\",\"el\":["
        "{\"id\":0,\"type\":\"header\",\"bg\":244},"
        "{\"id\":1,\"type\":\"text\",\"font\":2,\"align\":1},"
        "{\"id\":2,\"type\":\"graph\",\"box\":{\"h_pct\":56},"
        "\"nav\":1,\"view\":36,\"mask\":3,\"dt\":300000,\"opt\":\"%s/graph/opts\","
        "\"y_unit\":\"W\",\"q\":[0,160],"
        "\"grid\":{\"c\":213,\"d\":[1,4]},"
        "\"series\":["
          "{\"st\":2,\"c\":244,\"u\":\"W\",\"tag\":\"T\"},"
          "{\"st\":3,\"d\":[4,2],\"fill\":1,\"c\":207,\"fc\":199,\"u\":\"W\",\"tag\":\"C1\"},"
          "{\"st\":1,\"c\":204,\"u\":\"W\",\"tag\":\"C2\"},"
          "{\"st\":4,\"c\":252,\"u\":\"W\",\"tag\":\"C3\"}"
        "]},"
        "{\"id\":3,\"type\":\"footer\",\"fg\":234,\"t\":\"SEL:Mode HOLD:Opts\"}]}",
        base);
}

static void fmt_schema_p160_graph_opts(const char *base, char *out, size_t cap) {
    snprintf(out, cap,
        "{\"kind\":\"menu\",\"title\":\"6h Graph Opts\",\"rows\":["
        "{\"t\":\"Total (W)\",\"ic\":1,\"act\":520,\"lo\":\"%s/graph/y0\"},"
        "{\"t\":\"Port C1 (W)\",\"ic\":4,\"act\":521,\"lo\":\"%s/graph/y1\"},"
        "{\"t\":\"Port C2 (W)\",\"ic\":4,\"act\":522,\"lo\":\"%s/graph/y2\"},"
        "{\"t\":\"Port C3 (W)\",\"ic\":4,\"act\":523,\"lo\":\"%s/graph/y3\"},"
        "{\"t\":\"Reset 6h View\",\"ic\":14,\"act\":524},"
        "{\"t\":\"Refresh 6h\",\"ic\":10,\"act\":525},"
        "{\"t\":\"Y-Axis Scale\",\"ic\":22,\"open\":\"%s/graph/y\"},"
        "{\"t\":\"Separate Y-Axes\",\"ic\":22,\"act\":526,\"toggle\":true}]}",
        base, base, base, base, base);
}

static void fmt_schema_anker_y(const char *base, uint8_t kind, int8_t ch, char *out, size_t cap) {
    uint8_t n = (kind == ANKER_PUI_KIND_P160) ? 4u : 3u;
    const ak_ch_spec_t *sp = (kind == ANKER_PUI_KIND_P160) ? K_P160_CH : K_C1000_CH;
    if (ch < 0) {
        size_t o = 0u;
        o = append_s(out, cap, o,
            "{\"kind\":\"menu\",\"title\":\"Y-Axis Scale\",\"rows\":["
            "{\"id\":\"max\",\"t\":\"Y Max\",\"ic\":22,\"act\":\"max\"},"
            "{\"id\":\"min\",\"t\":\"Y Min\",\"ic\":22,\"act\":\"min\"}");
        for (uint8_t c = 0u; c < n; c++) {
            char row[84];
            snprintf(row, sizeof row,
                     ",{\"t\":\"%s Line\",\"ic\":%u,\"open\":\"%s/graph/y%u\"}",
                     sp[c].name, (unsigned)sp[c].icon, base, (unsigned)c);
            o = append_s(out, cap, o, row);
        }
        o = append_s(out, cap, o,
            ",{\"id\":\"reset\",\"t\":\"Reset Default\",\"ic\":14,\"act\":\"reset\"}]}");
    } else {
        uint8_t c = (uint8_t)ch;
        snprintf(out, cap,
            "{\"kind\":\"menu\",\"title\":\"%s Scale\",\"rows\":["
            "{\"id\":\"max\",\"t\":\"Y Max\",\"ic\":22,\"act\":\"max\"},"
            "{\"id\":\"min\",\"t\":\"Y Min\",\"ic\":22,\"act\":\"min\"},"
            "{\"id\":\"color\",\"t\":\"Line Color\",\"ic\":15,\"act\":\"color\"},"
            "{\"id\":\"style\",\"t\":\"Line Style\",\"ic\":10,\"act\":\"style\"},"
            "{\"id\":\"reset\",\"t\":\"Reset Default\",\"ic\":14,\"act\":\"reset\"}]}",
            sp[c].name);
    }
}

static void fmt_vals_anker_y(const anker_pui_dev_t *d, uint8_t kind, int8_t ch, char *out, size_t cap) {
    uint8_t n = (kind == ANKER_PUI_KIND_P160) ? 4u : 3u;
    int32_t def_max = (kind == ANKER_PUI_KIND_P160) ? 160 : 1800;
    if (ch < 0) {
        size_t o = 0u;
        char head[96];
        snprintf(head, sizeof head,
                 "{\"r\":[[0,\"%ldW\",\"EDIT\",207],[1,\"%ldW\",\"EDIT\",207]",
                 (long)d->y_max, (long)d->y_min);
        o = append_s(out, cap, o, head);
        for (uint8_t c = 0u; c < n; c++) {
            char cname[12], row[72];
            ak_color_name(d->ch_color[c], cname, sizeof cname);
            snprintf(row, sizeof row, ",[%u,\"%s \xC2\xB7 %s\",\"LINE\",%u]",
                     (unsigned)(2u + c), cname, ak_style_name(d->ch_style[c]),
                     (unsigned)d->ch_color[c]);
            o = append_s(out, cap, o, row);
        }
        char tail[48];
        snprintf(tail, sizeof tail, ",[%u,\"0-%ldW\",\"RST\",252]]}",
                 (unsigned)(2u + n), (long)def_max);
        o = append_s(out, cap, o, tail);
    } else {
        uint8_t c = (uint8_t)ch;
        char cname[12];
        ak_color_name(d->ch_color[c], cname, sizeof cname);
        snprintf(out, cap,
            "{\"r\":[[0,\"%ldW\",\"EDIT\",207],[1,\"%ldW\",\"EDIT\",207],"
            "[2,\"%s\",\"EDIT\",%u],[3,\"%s\",\"EDIT\",207],"
            "[4,\"0-%ldW\",\"RST\",252]]}",
            (long)d->ch_ymax[c], (long)d->ch_ymin[c],
            cname, (unsigned)d->ch_color[c],
            ak_style_name(d->ch_style[c]), (long)def_max);
    }
}

/* ---- C1000 History & Value Builders ---- */

static uint16_t c1000_hist_at_age(const anker_pui_dev_t *d, uint8_t ch, uint16_t age) {
    if (d->hist_n == 0u) return 0u;
    if (age >= d->hist_n) age = (uint16_t)(d->hist_n - 1u);
    uint16_t idx = (uint16_t)((d->hist_head + ANKER_PUI_HIST_MAX - 1u - age) % ANKER_PUI_HIST_MAX);
    if (ch == 0u) return d->hist_in[idx];
    if (ch == 1u) return d->hist_out[idx];
    return d->hist_solar[idx];
}

static uint8_t c1000_hist_slice(const anker_pui_dev_t *d, uint8_t ch, uint16_t end_age,
                                uint16_t stride, uint8_t max_pts, uint8_t *out) {
    if (d->hist_n == 0u || max_pts == 0u || end_age >= d->hist_n) return 0u;
    if (stride == 0u) stride = 1u;
    uint16_t avail = (uint16_t)(d->hist_n - end_age);
    uint16_t n = (uint16_t)(avail / stride);
    if (n == 0u && avail > 0u) n = 1u;
    if (n > max_pts) n = max_pts;
    for (uint8_t i = 0; i < (uint8_t)n; i++) {
        uint16_t base = (uint16_t)(end_age + (uint16_t)(n - 1u - i) * stride);
        uint32_t sum = 0u;
        uint16_t cnt = 0u;
        for (uint16_t k = 0; k < stride; k++) {
            uint16_t a = (uint16_t)(base + k);
            if (a < d->hist_n) { sum += c1000_hist_at_age(d, ch, a); cnt++; }
        }
        uint32_t avg_w = cnt ? (sum / cnt) : 0u;
        out[i] = c1000_quant_ch(d, ch, avg_w);
    }
    return (uint8_t)n;
}

static uint8_t c1000_hist_slice_fixed(const anker_pui_dev_t *d, uint8_t ch, uint16_t end_age,
                                      uint16_t stride, uint8_t max_pts, uint8_t *out) {
    if (d->hist_n == 0u || max_pts == 0u || end_age >= d->hist_n) return 0u;
    if (stride == 0u) stride = 1u;
    uint16_t avail = (uint16_t)(d->hist_n - end_age);
    uint16_t n = (uint16_t)(avail / stride);
    if (n == 0u && avail > 0u) n = 1u;
    if (n > max_pts) n = max_pts;
    for (uint8_t i = 0; i < (uint8_t)n; i++) {
        uint16_t base = (uint16_t)(end_age + (uint16_t)(n - 1u - i) * stride);
        uint32_t sum = 0u;
        uint16_t cnt = 0u;
        for (uint16_t k = 0; k < stride; k++) {
            uint16_t a = (uint16_t)(base + k);
            if (a < d->hist_n) { sum += c1000_hist_at_age(d, ch, a); cnt++; }
        }
        uint16_t avg_w = cnt ? (uint16_t)(sum / cnt) : 0u;
        out[i] = quant_w(avg_w, 1800u);
    }
    return (uint8_t)n;
}

static size_t build_c1000_graph_series_json(const anker_pui_dev_t *d, uint16_t end_age,
                                            uint16_t stride, uint8_t max_pts,
                                            char *out, size_t cap) {
    uint8_t gm = d->graph_mask ? (uint8_t)(d->graph_mask & 0x07u) : 0x07u;
    size_t o = 0;
    o = append_s(out, cap, o, "[");
    bool first = true;
    for (uint8_t ch = 0; ch < 3u; ch++) {
        if (!(gm & (1u << ch))) continue;
        uint8_t pts[48];
        uint8_t lim = (max_pts > 48u) ? 48u : max_pts;
        uint8_t np = c1000_hist_slice(d, ch, end_age, stride, lim, pts);
        char b64[72];
        b64_enc(pts, np, b64, sizeof b64);
        char item[96];
        snprintf(item, sizeof item, "%s[2,%u,\"%s\",1]", first ? "" : ",", (unsigned)ch, b64);
        o = append_s(out, cap, o, item);
        first = false;
    }
    o = append_s(out, cap, o, "]");
    return o;
}

static void fmt_vals_dash(const anker_c1000_state_t *s, char *out, size_t cap) {
    char rem[12], tmp[12];
    fmt_rem(s->remaining_tenths_h, rem, sizeof rem);
    fmt_temp(s->bms_temp_major_c, s->temp_unit, tmp, sizeof tmp);
    uint16_t usbw = total_usb_w(s);
    uint8_t hcol = (s->fault_major || s->fault_minor || s->device_error_code) ? COL_RED
                 : s->streaming ? COL_GREEN
                 : s->connected ? COL_COBALT : COL_ORANGE;
    const char *stlbl = s->state_label[0] ? s->state_label : (s->streaming ? "LIVE" : "IDLE");
    uint8_t bcol = soc_color(s);
    snprintf(out, cap,
        "{\"t\":[[0,\"C1000 %s\",%u,\"%s\"],"
        "[1,\"%s %s %s\"],"
        "[2,\"%uW\",204,\"AC%u S%u\"],"
        "[3,\"%uW\",252,\"AC%u U%u\"],"
        "[4,\"AC:%s DC:%s\",%u],"
        "[5,\"%uW / %uW\",255],"
        "[6,\"UP:Inv SEL:Menu DN:USB\",234]],"
        "\"b\":[[1,%u,%u,\"%u%%\"]]}",
        stlbl, (unsigned)hcol, bms_short(s->bms_state_major),
        bms_short(s->bms_state_major), rem, tmp,
        (unsigned)s->total_input_w, (unsigned)s->ac_input_w, (unsigned)s->solar_input_w,
        (unsigned)s->total_output_w, (unsigned)s->ac_output_w, (unsigned)usbw,
        s->ac_output_enabled ? "ON" : "OFF", s->car_output_enabled ? "ON" : "OFF",
        (unsigned)(s->ac_output_enabled ? COL_GREEN : COL_LTGRAY),
        (unsigned)usbw, (unsigned)s->ac_charge_power_w,
        (unsigned)s->battery_pct, (unsigned)bcol, (unsigned)s->battery_pct);
}

static void fmt_vals_menu(const anker_c1000_state_t *s, char *out, size_t cap) {
    uint16_t usbw = total_usb_w(s);
    bool fault = (s->fault_major || s->fault_minor || s->device_error_code);
    snprintf(out, cap,
        "{\"r\":["
        "[0,\"6 USB ports\",\"%uW\",%u],"
        "[1,\"AC %uW · DC %uW\",\"%s\",%u],"
        "[2,\"In %uW · AC+Sol\",\"%uW\",207],"
        "[3,\"In %uW / Out %uW\",\"LIVE\",204],"
        "[4,\"Light:%s Br:%s\",\"%s\",252],"
        "[5,\"%s\",\"%s\",%u]]}",
        (unsigned)usbw, (unsigned)(usbw > 0u ? COL_CYAN : COL_DKGRAY),
        (unsigned)s->ac_output_w, (unsigned)s->car1_w,
        s->ac_output_enabled ? "AC ON" : "AC OFF",
        (unsigned)(s->ac_output_enabled ? COL_GREEN : COL_DKGRAY),
        (unsigned)s->total_input_w, (unsigned)s->ac_charge_power_w,
        (unsigned)s->total_input_w, (unsigned)s->total_output_w,
        ambient_name(s->ambient_light), bright_name(s->lcd_brightness),
        s->screen_enabled ? "ON" : "OFF",
        s->serial[0] ? s->serial : "SOLIX C1000",
        fault ? "ERR" : "OK",
        (unsigned)(fault ? COL_RED : COL_GREEN));
}

static void fmt_vals_usb(const anker_c1000_state_t *s, char *out, size_t cap) {
    uint16_t usbw = total_usb_w(s);
    snprintf(out, cap,
        "{\"r\":["
        "[0,\"%s\",\"%uW\",%u],"
        "[1,\"%s\",\"%uW\",%u],"
        "[2,\"%s\",\"%uW\",%u],"
        "[3,\"%s\",\"%uW\",%u],"
        "[4,\"%s\",\"%uW\",%u],"
        "[5,\"%s\",\"%uW\",%u],"
        "[6,\"All 6 ports\",\"%uW\",%u]]}",
        port_state_str(s->pd1_state, s->pd1_w), (unsigned)s->pd1_w, (unsigned)(s->pd1_w ? COL_CYAN : COL_DKGRAY),
        port_state_str(s->pd2_state, s->pd2_w), (unsigned)s->pd2_w, (unsigned)(s->pd2_w ? COL_CYAN : COL_DKGRAY),
        port_state_str(s->usb1_state, s->usb1_w), (unsigned)s->usb1_w, (unsigned)(s->usb1_w ? COL_GREEN : COL_DKGRAY),
        port_state_str(s->usb2_state, s->usb2_w), (unsigned)s->usb2_w, (unsigned)(s->usb2_w ? COL_GREEN : COL_DKGRAY),
        port_state_str(s->usb3_state, s->usb3_w), (unsigned)s->usb3_w, (unsigned)(s->usb3_w ? COL_GREEN : COL_DKGRAY),
        port_state_str(s->usb4_state, s->usb4_w), (unsigned)s->usb4_w, (unsigned)(s->usb4_w ? COL_GREEN : COL_DKGRAY),
        (unsigned)usbw, (unsigned)(usbw ? COL_YELLOW : COL_DKGRAY));
}

static void fmt_vals_inverter(const anker_c1000_state_t *s, char *out, size_t cap) {
    char act[12], dct[12];
    fmt_dur_s(s->ac_countdown_s, act, sizeof act);
    fmt_dur_s(s->car_countdown_s, dct, sizeof dct);
    snprintf(out, cap,
        "{\"r\":["
        "[0,\"Tap to toggle\",\"%s\",%u],"
        "[1,\"%u Hz\",\"%uW\",%u],"
        "[2,\"Auto-off idle\",\"%s\",%u],"
        "[3,\"Shutoff timer\",\"%s\",%u],"
        "[4,\"12V car socket\",\"%s\",%u],"
        "[5,\"%s\",\"%uW\",%u],"
        "[6,\"Car eco mode\",\"%s\",%u],"
        "[7,\"DC timer\",\"%s\",%u]]}",
        s->ac_output_enabled ? "ON" : "OFF", (unsigned)(s->ac_output_enabled ? COL_GREEN : COL_RED),
        (unsigned)(s->ac_frequency_hz ? s->ac_frequency_hz : 60u), (unsigned)s->ac_output_w,
        (unsigned)(s->ac_output_w ? COL_YELLOW : COL_DKGRAY),
        s->smart_ac_output ? "ON" : "OFF", (unsigned)(s->smart_ac_output ? COL_GREEN : COL_DKGRAY),
        act, (unsigned)(s->ac_countdown_s ? COL_CYAN : COL_DKGRAY),
        s->car_output_enabled ? "ON" : "OFF", (unsigned)(s->car_output_enabled ? COL_GREEN : COL_DKGRAY),
        port_state_str(s->car1_state, s->car1_w), (unsigned)s->car1_w,
        (unsigned)(s->car1_w ? COL_YELLOW : COL_DKGRAY),
        s->car_power_saving ? "ON" : "OFF", (unsigned)(s->car_power_saving ? COL_GREEN : COL_DKGRAY),
        dct, (unsigned)(s->car_countdown_s ? COL_CYAN : COL_DKGRAY));
}

static void fmt_vals_charging(const anker_c1000_state_t *s, char *out, size_t cap) {
    char rem[12], exp_sub[28], exp_b[10];
    fmt_rem(s->remaining_tenths_h, rem, sizeof rem);
    if (s->sub_battery_present) {
        char et[10];
        fmt_temp(s->bms_temp_minor_c, s->temp_unit, et, sizeof et);
        snprintf(exp_sub, sizeof exp_sub, "Temp %s", et);
        snprintf(exp_b, sizeof exp_b, "%u%%", (unsigned)s->battery_pct_minor);
    } else {
        snprintf(exp_sub, sizeof exp_sub, "Not connected");
        snprintf(exp_b, sizeof exp_b, "NONE");
    }
    snprintf(out, cap,
        "{\"r\":["
        "[0,\"AC + Solar\",\"%uW\",%u],"
        "[1,\"%s\",\"%uW\",%u],"
        "[2,\"DC / MPPT\",\"%uW\",%u],"
        "[3,\"Tap 100-1300W\",\"%uW\",207],"
        "[4,\"1300W boost\",\"%s\",%u],"
        "[5,\"%s · %s\",\"%u%%\",%u],"
        "[6,\"%s\",\"%s\",%u]]}",
        (unsigned)s->total_input_w, (unsigned)(s->total_input_w ? COL_GREEN : COL_DKGRAY),
        s->ac_cable_plugged ? "Cable plugged" : "Unplugged", (unsigned)s->ac_input_w,
        (unsigned)(s->ac_input_w ? COL_GREEN : COL_DKGRAY),
        (unsigned)s->solar_input_w, (unsigned)(s->solar_input_w ? COL_CYAN : COL_DKGRAY),
        (unsigned)s->ac_charge_power_w,
        s->ultra_fast_charging ? "ON" : "OFF", (unsigned)(s->ultra_fast_charging ? COL_ORANGE : COL_DKGRAY),
        bms_name(s->bms_state_major), rem, (unsigned)s->battery_pct, (unsigned)soc_color(s),
        exp_sub, exp_b, (unsigned)(s->sub_battery_present ? COL_GREEN : COL_DKGRAY));
}

static void fmt_vals_display(const anker_c1000_state_t *s, char *out, size_t cap) {
    char dt[12], st[12];
    fmt_dur_min(s->device_timeout_min, dt, sizeof dt);
    fmt_dur_s(s->screen_timeout_s, st, sizeof st);
    snprintf(out, cap,
        "{\"r\":["
        "[0,\"Unit LCD\",\"%s\",%u],"
        "[1,\"Tap to cycle\",\"%s\",%u],"
        "[2,\"Tap to cycle\",\"%s\",207],"
        "[3,\"Tap C / F\",\"%s\",207],"
        "[4,\"Remember ports\",\"%s\",%u],"
        "[5,\"Idle shutoff\",\"%s\",207],"
        "[6,\"LCD timeout\",\"%s\",207]]}",
        s->screen_enabled ? "ON" : "OFF", (unsigned)(s->screen_enabled ? COL_GREEN : COL_DKGRAY),
        ambient_name(s->ambient_light), (unsigned)(s->ambient_light ? COL_YELLOW : COL_DKGRAY),
        bright_name(s->lcd_brightness),
        s->temp_unit ? "F" : "C",
        s->output_port_memory ? "ON" : "OFF", (unsigned)(s->output_port_memory ? COL_GREEN : COL_DKGRAY),
        dt, st);
}

static void fmt_vals_system(const anker_c1000_state_t *s, char *out, size_t cap) {
    char t1[10], t2[10];
    fmt_temp(s->bms_temp_major_c, s->temp_unit, t1, sizeof t1);
    if (s->sub_battery_present) fmt_temp(s->bms_temp_minor_c, s->temp_unit, t2, sizeof t2);
    else snprintf(t2, sizeof t2, "--");
    bool fault = (s->fault_major || s->fault_minor || s->device_error_code);
    snprintf(out, cap,
        "{\"r\":["
        "[0,\"%s\",\"SN\",199],"
        "[1,\"FW %lu · Sub %lu\",\"v%lu\",199],"
        "[2,\"Inverter grid\",\"%s\",207],"
        "[3,\"Main %s · Exp %s\",\"%s\",%u],"
        "[4,\"M:%lX m:%lX E:%lu\",\"%s\",%u],"
        "[5,\"Eco mode\",\"%s\",%u]]}",
        s->serial[0] ? s->serial : "A1761",
        (unsigned long)s->firmware_ver, (unsigned long)s->sub_pkg_ver, (unsigned long)s->firmware_ver,
        s->voltage_type ? "230V" : "120V",
        t1, t2, t1, (unsigned)(s->bms_temp_major_c >= 45 ? COL_RED : COL_GREEN),
        (unsigned long)s->fault_major, (unsigned long)s->fault_minor,
        (unsigned long)s->device_error_code,
        fault ? "ERR" : "OK", (unsigned)(fault ? COL_RED : COL_GREEN),
        s->power_saving_mode ? "ON" : "OFF",
        (unsigned)(s->power_saving_mode ? COL_GREEN : COL_DKGRAY));
}

static uint8_t c1000_count_bits(uint8_t m) {
    uint8_t c = 0u;
    for (uint8_t i = 0; i < 3u; i++) if (m & (1u << i)) c++;
    return c ? c : 1u;
}

static void fmt_vals_c1000_graph(const anker_pui_dev_t *d, char *out, size_t cap) {
    const anker_c1000_state_t *s = &d->c1000;
    uint8_t gm = d->graph_mask ? (uint8_t)(d->graph_mask & 0x07u) : 0x07u;
    uint8_t n_ch = c1000_count_bits(gm);
    bool custom = anker_has_custom_style(d, ANKER_PUI_KIND_C1000);
    uint8_t cold_pts = (n_ch <= 1u) ? 36u : (n_ch == 2u ? 18u : (custom ? 3u : 9u));
    char g_arr[240];
    build_c1000_graph_series_json(d, 0u, 1u, cold_pts, g_arr, sizeof g_arr);
    uint8_t lim_y = quant_i64_range((int64_t)s->ac_charge_power_w,
                                    (int64_t)d->y_min, (int64_t)d->y_max);
    if (lim_y > 254u) lim_y = 254u;
    bool alert = (s->fault_major || s->fault_minor || s->device_error_code || s->battery_pct <= 15u);
    const char *atxt = !alert ? ""
                     : ((s->fault_major || s->fault_minor || s->device_error_code) ? "FAULT" : "LOW BATT");
    snprintf(out, cap,
        "{\"t\":[[0,\"C1000 POWER\",%u,\"%u%%\"],"
        "[1,\"IN %uW OUT %uW\"]],"
        "\"gm\":%u,\"gage\":0,\"gstr\":1,\"gtot\":%u",
        (unsigned)(s->streaming ? COL_GREEN : COL_ORANGE), (unsigned)s->battery_pct,
        (unsigned)s->total_input_w, (unsigned)s->total_output_w,
        (unsigned)gm, (unsigned)d->hist_n);
    size_t o = strlen(out);
    o = append_anker_scale_json(d, ANKER_PUI_KIND_C1000, !(custom && n_ch >= 3u), out, cap, o);
    o = append_s(out, cap, o, ",\"g\":");
    o = append_s(out, cap, o, g_arr);
    char tail[140];
    snprintf(tail, sizeof tail,
             ",\"y\":[[2,0,%u,3,207,\"LIM %uW\",0,[4,3]]],\"a\":[[3,%d,\"%s\",240]]}",
             (unsigned)lim_y, (unsigned)s->ac_charge_power_w, alert ? 1 : 0, atxt);
    (void)append_s(out, cap, o, tail);
}

static void fmt_vals_c1000_graph_opts(const anker_pui_dev_t *d, char *out, size_t cap) {
    const anker_c1000_state_t *s = &d->c1000;
    uint8_t m = d->graph_mask ? (uint8_t)(d->graph_mask & 0x07u) : 0x07u;
    char y_sub[32];
    if (d->sep_y) snprintf(y_sub, sizeof y_sub, "Per-Ch ON");
    else snprintf(y_sub, sizeof y_sub, "%ld-%ldW", (long)d->y_min, (long)d->y_max);
    snprintf(out, cap,
        "{\"r\":["
        "[0,\"%uW\",\"%s\",%u],"
        "[1,\"%uW\",\"%s\",%u],"
        "[2,\"%uW\",\"%s\",%u],"
        "[3,\"Adjust limit\",\"%uW\",207],"
        "[4,\"Jump to live\",\"LIVE\",204],"
        "[5,\"%s\",\"Y\",207],"
        "[6,\"%s\",\"%s\",%u]]}",
        (unsigned)s->total_input_w, (m & 1u) ? "ON" : "OFF", (unsigned)((m & 1u) ? d->ch_color[0] : COL_DKGRAY),
        (unsigned)s->total_output_w, (m & 2u) ? "ON" : "OFF", (unsigned)((m & 2u) ? d->ch_color[1] : COL_DKGRAY),
        (unsigned)s->solar_input_w, (m & 4u) ? "ON" : "OFF", (unsigned)((m & 4u) ? d->ch_color[2] : COL_DKGRAY),
        (unsigned)s->ac_charge_power_w,
        y_sub,
        d->sep_y ? "Per-ch min/max" : "Shared Y-axis",
        d->sep_y ? "ON" : "OFF", (unsigned)(d->sep_y ? COL_GREEN : COL_DKGRAY));
}

static void fmt_wvals_c1000_hero(const anker_c1000_state_t *s, char *out, size_t cap) {
    uint8_t col = soc_color(s);
    int32_t net = (int32_t)s->total_input_w - (int32_t)s->total_output_w;
    char rem[12], sub[32];
    fmt_rem_hm(s->remaining_tenths_h, rem, sizeof rem);
    if (net > 0) {
        if (rem[0]) snprintf(sub, sizeof sub, "+%ldW · %s", (long)net, rem);
        else snprintf(sub, sizeof sub, "+%ldW", (long)net);
    } else if (net < 0) {
        if (rem[0]) snprintf(sub, sizeof sub, "-%ldW · %s", (long)(-net), rem);
        else snprintf(sub, sizeof sub, "-%ldW", (long)(-net));
    } else if (s->total_input_w > 0u) {
        snprintf(sub, sizeof sub, "%uW/%uW", (unsigned)s->total_input_w, (unsigned)s->total_output_w);
    } else {
        snprintf(sub, sizeof sub, "Standby");
    }
    snprintf(out, cap,
        "{\"t\":[[0,\"%u%%\",%u]],\"b\":[[0,%u,%u,\"%s\"]]}",
        (unsigned)s->battery_pct, (unsigned)col,
        (unsigned)s->battery_pct, (unsigned)col, sub);
}

static void fmt_wvals_power(const anker_pui_dev_t *d, char *out, size_t cap) {
    const anker_c1000_state_t *s = &d->c1000;
    uint8_t s0[12], s1[12];
    uint8_t wn0 = c1000_hist_slice_fixed(d, 0u, 0u, 1u, 12u, s0);
    uint8_t wn1 = c1000_hist_slice_fixed(d, 1u, 0u, 1u, 12u, s1);
    char wb0[24], wb1[24];
    b64_enc(s0, wn0, wb0, sizeof wb0);
    b64_enc(s1, wn1, wb1, sizeof wb1);
    uint8_t lim_y = quant_w(s->ac_charge_power_w, 1800u);
    snprintf(out, cap,
        "{\"t\":[[0,\"IN %uW OUT %uW\"]],"
        "\"g\":[[1,0,\"%s\",1],[1,1,\"%s\",1]],"
        "\"y\":[[1,0,%u,3,207,\"\",0,[4,3]]]}",
        (unsigned)s->total_input_w, (unsigned)s->total_output_w,
        wb0, wb1, (unsigned)lim_y);
}

static void fmt_wvals_outputs(const anker_c1000_state_t *s, char *out, size_t cap) {
    uint16_t usbw = total_usb_w(s);
    snprintf(out, cap,
        "{\"t\":[[0,\"AC:%s DC:%s U%uW\"]]}",
        s->ac_output_enabled ? "ON" : "OFF",
        s->car_output_enabled ? "ON" : "OFF",
        (unsigned)usbw);
}

/* ---- Prime 160W (A2687) History & Value Builders ---- */

static uint16_t p160_hist_at_age(const anker_pui_dev_t *d, uint8_t ch, uint16_t age) {
    if (d->p160_hist_n == 0u || ch >= 4u) return 0u;
    if (age >= d->p160_hist_n) age = (uint16_t)(d->p160_hist_n - 1u);
    uint16_t idx = (uint16_t)(d->p160_hist_n - 1u - age);
    return d->p160_hist[ch][idx];
}

static uint8_t p160_hist_slice(const anker_pui_dev_t *d, uint8_t ch, uint16_t end_age,
                               uint16_t stride, uint8_t max_pts, uint8_t *out) {
    if (d->p160_hist_n == 0u || max_pts == 0u || end_age >= d->p160_hist_n) return 0u;
    if (stride == 0u) stride = 1u;
    uint16_t avail = (uint16_t)(d->p160_hist_n - end_age);
    uint16_t n = (uint16_t)(avail / stride);
    if (n == 0u && avail > 0u) n = 1u;
    if (n > max_pts) n = max_pts;
    for (uint8_t i = 0; i < (uint8_t)n; i++) {
        uint16_t base = (uint16_t)(end_age + (uint16_t)(n - 1u - i) * stride);
        uint32_t sum = 0u;
        uint16_t cnt = 0u;
        for (uint16_t k = 0; k < stride; k++) {
            uint16_t a = (uint16_t)(base + k);
            if (a < d->p160_hist_n) { sum += p160_hist_at_age(d, ch, a); cnt++; }
        }
        uint32_t avg_dw = cnt ? (sum / cnt) : 0u;
        out[i] = p160_quant_ch_dw(d, ch, avg_dw);
    }
    return (uint8_t)n;
}

static uint8_t p160_count_bits(uint8_t m) {
    uint8_t c = 0u;
    for (uint8_t i = 0; i < 4u; i++) if (m & (1u << i)) c++;
    return c ? c : 1u;
}

/* Strictly sends ONLY mask-enabled channels; caps points per channel so frame fits < 920 B. */
static size_t build_p160_graph_series_json(const anker_pui_dev_t *d, uint16_t end_age,
                                           uint16_t stride, uint8_t max_pts,
                                           bool is_cold_open, char *out, size_t cap) {
    uint8_t gm = d->p160_gmask ? (uint8_t)(d->p160_gmask & 0x0Fu) : 0x03u;
    uint8_t n_ch = p160_count_bits(gm);
    bool custom = anker_has_custom_style(d, ANKER_PUI_KIND_P160);
    uint8_t per_ch = max_pts;
    if (is_cold_open) {
        bool extra = d->sep_y || custom;
        if (n_ch <= 1u && per_ch > 72u) per_ch = 72u;
        else if (n_ch == 2u && per_ch > (extra ? 36u : 60u)) per_ch = extra ? 36u : 60u;
        else if (n_ch == 3u && per_ch > (extra ? 12u : 24u)) per_ch = extra ? 12u : 24u;
        else if (n_ch >= 4u && per_ch > (extra ? 6u : 18u)) per_ch = extra ? 6u : 18u;
    } else {
        if (per_ch > ANKER_P160_HIST_MAX) per_ch = ANKER_P160_HIST_MAX;
    }

    size_t o = 0;
    o = append_s(out, cap, o, "[");
    bool first = true;
    if (d->p160_hist_n > 0u) {
        for (uint8_t ch = 0; ch < 4u; ch++) {
            if (!(gm & (1u << ch))) continue;
            uint8_t pts[ANKER_P160_HIST_MAX];
            uint8_t np = p160_hist_slice(d, ch, end_age, stride, per_ch, pts);
            if (np == 0u) continue;
            char b64[116];
            b64_enc(pts, np, b64, sizeof b64);
            char item[140];
            snprintf(item, sizeof item, "%s[2,%u,\"%s\",1]", first ? "" : ",", (unsigned)ch, b64);
            o = append_s(out, cap, o, item);
            first = false;
        }
    }
    o = append_s(out, cap, o, "]");
    return o;
}

static void fmt_p160_port_kv(bool on, uint16_t mv, uint16_t ma, uint32_t mw,
                             char *buf, size_t cap, uint8_t *col_out, uint8_t active_col) {
    if (!on) {
        snprintf(buf, cap, "OFF");
        if (col_out) *col_out = COL_RED;
    } else if (mw >= 500u || ma >= 50u) {
        uint16_t w = mw_to_w_round(mw);
        snprintf(buf, cap, "%u.%uV %u.%uA %uW",
                 (unsigned)(mv / 1000u), (unsigned)((mv % 1000u) / 100u),
                 (unsigned)(ma / 1000u), (unsigned)((ma % 1000u) / 100u),
                 (unsigned)w);
        if (col_out) *col_out = active_col;
    } else {
        snprintf(buf, cap, "Idle");
        if (col_out) *col_out = COL_DKGRAY;
    }
}

static void fmt_vals_p160_dash(const anker_p160_state_t *s, char *out, size_t cap) {
    char tot[16], c1s[24], c2s[24], c3s[24], ms[28];
    uint8_t c1c = COL_CYAN, c2c = COL_GREEN, c3c = COL_YELLOW;
    fmt_p160_total_w(s->total_w_tenths, tot, sizeof tot);
    fmt_p160_port_kv(s->c1_on, s->c1_mv, s->c1_ma, s->c1_mw, c1s, sizeof c1s, &c1c, COL_CYAN);
    fmt_p160_port_kv(s->c2_on, s->c2_mv, s->c2_ma, s->c2_mw, c2s, sizeof c2s, &c2c, COL_GREEN);
    fmt_p160_port_kv(s->c3_on, s->c3_mv, s->c3_ma, s->c3_mw, c3s, sizeof c3s, &c3c, COL_YELLOW);
    if (s->temp_c != 0) {
        snprintf(ms, sizeof ms, "%s · %dC", p160_mode_name(s->mode), (int)s->temp_c);
    } else {
        snprintf(ms, sizeof ms, "%s · Br %u%%", p160_mode_name(s->mode), (unsigned)s->backlight_pct);
    }
    uint8_t hcol = s->error_code ? COL_RED
                 : (s->total_w_tenths > 0u ? COL_ORANGE : (s->streaming ? COL_GREEN : COL_COBALT));
    const char *stlbl = s->state_label[0] ? s->state_label : (s->streaming ? "LIVE" : "IDLE");
    snprintf(out, cap,
        "{\"t\":[[0,\"PRIME 160W\",%u,\"%s\"],"
        "[1,\"%s\",252],"
        "[2,\"%s\",%u],"
        "[3,\"%s\",%u],"
        "[4,\"%s\",%u],"
        "[5,\"%s\",234]]}",
        (unsigned)hcol, stlbl,
        tot,
        c1s, (unsigned)c1c,
        c2s, (unsigned)c2c,
        c3s, (unsigned)c3c,
        ms);
}

static void fmt_vals_p160_menu(const anker_pui_dev_t *d, char *out, size_t cap) {
    const anker_p160_state_t *s = &d->p160;
    char gbadge[12];
    if (s->hist_loading) snprintf(gbadge, sizeof gbadge, "LOAD");
    else if (d->p160_hist_n > 0u) snprintf(gbadge, sizeof gbadge, "%up", (unsigned)d->p160_hist_n);
    else snprintf(gbadge, sizeof gbadge, "6H");

    uint16_t w1 = mw_to_w_round(s->c1_mw);
    uint16_t w2 = mw_to_w_round(s->c2_mw);
    uint16_t w3 = mw_to_w_round(s->c3_mw);
    snprintf(out, cap,
        "{\"r\":["
        "[0,\"6h log (5m)\",\"%s\",207],"
        "[1,\"%uW %u.%uV\",\"%s\",%u],"
        "[2,\"%uW %u.%uV\",\"%s\",%u],"
        "[3,\"%uW %u.%uV\",\"%s\",%u],"
        "[4,\"Tap AI / Std\",\"%s\",207],"
        "[5,\"25-100%%\",\"%u%%\",252],"
        "[6,\"Auto timeout\",\"%s\",207],"
        "[7,\"Auto-rotate\",\"%s\",%u],"
        "[8,\"Idle screen\",\"%s\",%u]]}",
        gbadge,
        (unsigned)w1, (unsigned)(s->c1_mv / 1000u), (unsigned)((s->c1_mv % 1000u) / 100u),
        s->c1_on ? "ON" : "OFF", (unsigned)(s->c1_on ? COL_GREEN : COL_RED),
        (unsigned)w2, (unsigned)(s->c2_mv / 1000u), (unsigned)((s->c2_mv % 1000u) / 100u),
        s->c2_on ? "ON" : "OFF", (unsigned)(s->c2_on ? COL_GREEN : COL_RED),
        (unsigned)w3, (unsigned)(s->c3_mv / 1000u), (unsigned)((s->c3_mv % 1000u) / 100u),
        s->c3_on ? "ON" : "OFF", (unsigned)(s->c3_on ? COL_GREEN : COL_RED),
        p160_mode_name(s->mode),
        (unsigned)s->backlight_pct,
        p160_soff_name(s->screen_off),
        s->gyroscope ? "ON" : "OFF", (unsigned)(s->gyroscope ? COL_GREEN : COL_DKGRAY),
        s->screensaver_enabled ? "ON" : "OFF", (unsigned)(s->screensaver_enabled ? COL_GREEN : COL_DKGRAY));
}

static void fmt_vals_p160_graph(const anker_pui_dev_t *d, char *out, size_t cap) {
    const anker_p160_state_t *s = &d->p160;
    uint8_t gm = d->p160_gmask ? (uint8_t)(d->p160_gmask & 0x0Fu) : 0x03u;
    char g_arr[420];
    build_p160_graph_series_json(d, 0u, 1u, 72u, true, g_arr, sizeof g_arr);
    char tot[16], sub[36], badge[12];
    fmt_p160_total_w(s->total_w_tenths, tot, sizeof tot);
    if (s->hist_loading && d->p160_hist_n == 0u) {
        snprintf(sub, sizeof sub, "Loading 6h history...");
    } else if (d->p160_hist_n == 0u) {
        snprintf(sub, sizeof sub, "%s  No 6h data", tot);
    } else {
        snprintf(sub, sizeof sub, "%s  C1:%u C2:%u", tot,
                 (unsigned)mw_to_w_round(s->c1_mw),
                 (unsigned)mw_to_w_round(s->c2_mw));
    }
    if (s->hist_loading) snprintf(badge, sizeof badge, "LOAD");
    else snprintf(badge, sizeof badge, "%up", (unsigned)d->p160_hist_n);

    snprintf(out, cap,
        "{\"t\":[[0,\"PRIME 160W 6H\",%u,\"%s\"],"
        "[1,\"%s\",255]],"
        "\"gm\":%u,\"gage\":0,\"gstr\":1,\"gtot\":%u",
        (unsigned)(s->streaming ? COL_ORANGE : COL_COBALT), badge,
        sub,
        (unsigned)gm, (unsigned)d->p160_hist_n);
    size_t o = strlen(out);
    o = append_anker_scale_json(d, ANKER_PUI_KIND_P160, true, out, cap, o);
    o = append_s(out, cap, o, ",\"g\":");
    o = append_s(out, cap, o, g_arr);
    (void)append_s(out, cap, o, "}");
}

static void fmt_vals_p160_graph_opts(const anker_pui_dev_t *d, char *out, size_t cap) {
    const anker_p160_state_t *s = &d->p160;
    uint8_t gm = d->p160_gmask ? (uint8_t)(d->p160_gmask & 0x0Fu) : 0x03u;
    char tot[16], rsub[24], y_sub[32];
    fmt_p160_total_w(s->total_w_tenths, tot, sizeof tot);
    if (s->hist_loading) snprintf(rsub, sizeof rsub, "Reading...");
    else snprintf(rsub, sizeof rsub, "%u pts (5m)", (unsigned)d->p160_hist_n);
    if (d->sep_y) snprintf(y_sub, sizeof y_sub, "Per-Ch ON");
    else snprintf(y_sub, sizeof y_sub, "%ld-%ldW", (long)d->y_min, (long)d->y_max);

    snprintf(out, cap,
        "{\"r\":["
        "[0,\"%s\",\"%s\",%u],"
        "[1,\"%uW\",\"%s\",%u],"
        "[2,\"%uW\",\"%s\",%u],"
        "[3,\"%uW\",\"%s\",%u],"
        "[4,\"Full 6h span\",\"6H\",204],"
        "[5,\"%s\",\"%s\",%u],"
        "[6,\"%s\",\"Y\",207],"
        "[7,\"%s\",\"%s\",%u]]}",
        tot, (gm & 1u) ? "ON" : "OFF", (unsigned)((gm & 1u) ? d->ch_color[0] : COL_DKGRAY),
        (unsigned)mw_to_w_round(s->c1_mw), (gm & 2u) ? "ON" : "OFF", (unsigned)((gm & 2u) ? d->ch_color[1] : COL_DKGRAY),
        (unsigned)mw_to_w_round(s->c2_mw), (gm & 4u) ? "ON" : "OFF", (unsigned)((gm & 4u) ? d->ch_color[2] : COL_DKGRAY),
        (unsigned)mw_to_w_round(s->c3_mw), (gm & 8u) ? "ON" : "OFF", (unsigned)((gm & 8u) ? d->ch_color[3] : COL_DKGRAY),
        rsub, s->hist_loading ? "WAIT" : "PULL", (unsigned)(s->hist_loading ? COL_YELLOW : COL_CYAN),
        y_sub,
        d->sep_y ? "Per-ch min/max" : "Shared Y-axis",
        d->sep_y ? "ON" : "OFF", (unsigned)(d->sep_y ? COL_GREEN : COL_DKGRAY));
}

static void fmt_wvals_p160_hero(const anker_p160_state_t *s, char *out, size_t cap) {
    char tot[16];
    fmt_p160_total_w(s->total_w_tenths, tot, sizeof tot);
    snprintf(out, cap,
        "{\"t\":[[0,\"%s\",252],[1,\"C1:%uW C2:%uW C3:%uW\",234]]}",
        tot,
        (unsigned)mw_to_w_round(s->c1_mw),
        (unsigned)mw_to_w_round(s->c2_mw),
        (unsigned)mw_to_w_round(s->c3_mw));
}

/* ---- Default Slot Initializers ---- */

static void init_c1000_defaults(anker_c1000_state_t *s) {
    memset(s, 0, sizeof *s);
    snprintf(s->state_label, sizeof s->state_label, "IDLE");
    s->ac_charge_power_w = 500u;
    s->ac_frequency_hz = 60u;
    s->lcd_brightness = 2u;
    s->screen_enabled = true;
    s->screen_timeout_s = 60u;
}

static void init_p160_defaults(anker_p160_state_t *s) {
    memset(s, 0, sizeof *s);
    snprintf(s->state_label, sizeof s->state_label, "IDLE");
    s->c1_on = true;
    s->c2_on = true;
    s->c3_on = true;
    s->backlight_pct = 80u;
    s->screen_off = 2u; /* 5m */
}

/* ---- Public API: Init & Configuration ---- */

void anker_pui_init(anker_pui_t *p, anker_pui_bus_fn bus_call,
                    anker_pui_set_fn set_field, void *ctx) {
    if (!p) return;
    memset(p, 0, sizeof *p);
    p->bus_call = bus_call;
    p->set_field = set_field;
    p->ctx = ctx;
    init_c1000_defaults(&p->st);
    for (uint8_t i = 0; i < ANKER_PUI_MAX_DEVS; i++) {
        init_c1000_defaults(&p->devs[i].c1000);
        init_p160_defaults(&p->devs[i].p160);
        p->devs[i].graph_mask = 0x07u;
        p->devs[i].p160_gmask = 0x03u;
        anker_init_scales(&p->devs[i], ANKER_PUI_KIND_C1000);
    }
}

void anker_pui_set_dev_callbacks(anker_pui_t *p, anker_pui_set_dev_fn set_dev_fn,
                                 anker_pui_hist_req_fn hist_req_fn, void *dev_ctx) {
    if (!p) return;
    p->set_dev_field = set_dev_fn;
    p->req_p160_hist = hist_req_fn;
    p->dev_ctx = dev_ctx;
}

void anker_pui_slot_configure(anker_pui_t *p, uint8_t slot, uint8_t kind,
                              const char *addr, const char *label) {
    if (!p || slot >= ANKER_PUI_MAX_DEVS) return;
    anker_pui_dev_t *d = &p->devs[slot];
    bool kind_changed = (d->kind != kind);
    bool addr_changed = (addr && addr[0] && strcmp(d->addr, addr) != 0);
    if (kind_changed || addr_changed) {
        if (d->mounted) anker_pui_slot_unmount(p, slot);
        if (kind == ANKER_PUI_KIND_C1000) {
            init_c1000_defaults(&d->c1000);
            d->hist_head = 0u;
            d->hist_n = 0u;
            d->graph_mask = 0x07u;
            anker_init_scales(d, ANKER_PUI_KIND_C1000);
        } else if (kind == ANKER_PUI_KIND_P160) {
            init_p160_defaults(&d->p160);
            d->p160_hist_n = 0u;
            d->p160_gmask = 0x03u;
            anker_init_scales(d, ANKER_PUI_KIND_P160);
        }
    }
    d->active = (kind != ANKER_PUI_KIND_NONE);
    d->kind = kind;
    if (addr) {
        snprintf(d->addr, sizeof d->addr, "%s", addr);
        if (kind == ANKER_PUI_KIND_P160) snprintf(d->p160.addr, sizeof d->p160.addr, "%s", addr);
    }
    if (label && label[0]) {
        snprintf(d->label, sizeof d->label, "%s", label);
    } else if (kind == ANKER_PUI_KIND_P160) {
        snprintf(d->label, sizeof d->label, "Prime 160W");
    } else if (kind == ANKER_PUI_KIND_C1000) {
        snprintf(d->label, sizeof d->label, "SOLIX C1000");
    }
}

/* ---- Demo Seeders (Simulator / Host Tests ONLY) ---- */

void anker_pui_seed_demo(anker_pui_t *p) {
    if (!p) return;
    anker_c1000_state_t *s = &p->st;
    s->connected = true;
    s->streaming = true;
    snprintf(s->state_label, sizeof s->state_label, "LIVE");
    snprintf(s->serial, sizeof s->serial, "A1761-SIM-001");
    s->firmware_ver = 157u;
    s->sub_pkg_ver = 12u;
    s->voltage_type = 0u;
    s->battery_pct = 82u;
    s->bms_state_major = 1u; /* Charging */
    s->bms_temp_major_c = 28;
    s->remaining_tenths_h = 24u; /* 2.4h */
    s->ac_input_w = 300u;
    s->solar_input_w = 120u;
    s->total_input_w = 420u;
    s->ac_output_w = 120u;
    s->pd1_w = 45u; s->pd1_state = 2u;
    s->pd2_w = 20u; s->pd2_state = 2u;
    s->usb1_w = 0u; s->usb2_w = 0u; s->usb3_w = 0u; s->usb4_w = 0u;
    s->car1_w = 0u;
    s->total_output_w = 185u;
    s->ac_cable_plugged = true;
    s->ac_charge_power_w = 500u;
    s->ultra_fast_charging = false;
    s->ac_output_enabled = true;
    s->ac_frequency_hz = 60u;
    s->smart_ac_output = true;
    s->ac_countdown_s = 0u;
    s->car_output_enabled = false;
    s->car_power_saving = true;
    s->car_countdown_s = 0u;
    s->screen_enabled = true;
    s->ambient_light = 1u; /* Low */
    s->lcd_brightness = 2u; /* Med */
    s->temp_unit = 0u; /* C */
    s->output_port_memory = true;
    s->device_timeout_min = 120u;
    s->screen_timeout_s = 60u;

    anker_pui_dev_t *d = &p->devs[0];
    d->active = true;
    d->kind = ANKER_PUI_KIND_C1000;
    snprintf(d->label, sizeof d->label, "SOLIX C1000");
    d->c1000 = *s;
    d->graph_mask = 0x07u;
    if (d->y_max <= d->y_min) anker_init_scales(d, ANKER_PUI_KIND_C1000);
    d->hist_head = 0u;
    d->hist_n = 0u;
    for (uint8_t i = 0; i < 96u; i++) {
        uint16_t in_w  = (uint16_t)(300u + (i % 9u) * 28u);
        uint16_t out_w = (uint16_t)(120u + ((i * 3u) % 11u) * 20u);
        uint16_t sol_w = (uint16_t)(80u + (i % 7u) * 18u);
        d->hist_in[d->hist_head]    = in_w;
        d->hist_out[d->hist_head]   = out_w;
        d->hist_solar[d->hist_head] = sol_w;
        d->hist_head = (uint16_t)((d->hist_head + 1u) % ANKER_PUI_HIST_MAX);
        d->hist_n++;
    }
}

void anker_pui_seed_p160_demo(anker_pui_t *p, uint8_t slot) {
    if (!p || slot >= ANKER_PUI_MAX_DEVS) return;
    anker_pui_slot_configure(p, slot, ANKER_PUI_KIND_P160, "AA:BB:CC:DD:EE:60", "Prime 160W");
    anker_pui_dev_t *d = &p->devs[slot];
    anker_p160_state_t *s = &d->p160;
    s->connected = true;
    s->streaming = true;
    snprintf(s->state_label, sizeof s->state_label, "LIVE");
    snprintf(s->serial, sizeof s->serial, "A2687-SIM-001");
    s->c1_mv = 20000u; s->c1_ma = 3250u; s->c1_mw = 65000u; s->c1_on = true;
    s->c2_mv = 9000u;  s->c2_ma = 2490u; s->c2_mw = 22400u; s->c2_on = true;
    s->c3_mv = 0u;     s->c3_ma = 0u;    s->c3_mw = 0u;     s->c3_on = true;
    s->total_mw = s->c1_mw + s->c2_mw + s->c3_mw;
    s->total_w_tenths = (uint16_t)((s->total_mw + 50u) / 100u); /* 87.4W */
    s->temp_c = 36;
    s->mode = 0u; /* AI */
    s->backlight_pct = 80u;
    s->screen_off = 2u; /* 5m */
    s->gyroscope = true;
    s->screensaver_enabled = false;
    s->error_code = 0u;

    /* Synthesize 73 realistic 5-min 12-byte records (6 hours) and feed through real decoder */
    uint8_t recs[73u * 12u];
    for (uint16_t i = 0; i < 73u; i++) {
        uint8_t *r = recs + (size_t)i * 12u;
        uint16_t c1_mv = 20000u;
        uint16_t c1_ma = (uint16_t)(2000u + (i % 12u) * 200u); /* 40..84W */
        uint16_t c2_mv = (i >= 18u) ? 9000u : 0xFFFFu;
        uint16_t c2_ma = (i >= 18u) ? (uint16_t)(1800u + (i % 7u) * 200u) : 0xFFFFu;
        uint16_t c3_mv = (i >= 40u && i < 64u) ? 5000u : 0xFFFFu;
        uint16_t c3_ma = (i >= 40u && i < 64u) ? 2000u : 0xFFFFu;
        r[0]  = (uint8_t)(c1_mv & 0xFFu); r[1]  = (uint8_t)(c1_mv >> 8);
        r[2]  = (uint8_t)(c1_ma & 0xFFu); r[3]  = (uint8_t)(c1_ma >> 8);
        r[4]  = (uint8_t)(c2_mv & 0xFFu); r[5]  = (uint8_t)(c2_mv >> 8);
        r[6]  = (uint8_t)(c2_ma & 0xFFu); r[7]  = (uint8_t)(c2_ma >> 8);
        r[8]  = (uint8_t)(c3_mv & 0xFFu); r[9]  = (uint8_t)(c3_mv >> 8);
        r[10] = (uint8_t)(c3_ma & 0xFFu); r[11] = (uint8_t)(c3_ma >> 8);
    }
    anker_pui_feed_p160_hist(p, slot, recs, 73u, true, true);
}

/* ---- History Ingestion ---- */

void anker_pui_slot_record_sample(anker_pui_t *p, uint8_t slot) {
    if (!p || slot >= ANKER_PUI_MAX_DEVS) return;
    anker_pui_dev_t *d = &p->devs[slot];
    if (d->kind != ANKER_PUI_KIND_C1000) return;
    d->hist_in[d->hist_head]    = d->c1000.total_input_w;
    d->hist_out[d->hist_head]   = d->c1000.total_output_w;
    d->hist_solar[d->hist_head] = d->c1000.solar_input_w;
    d->hist_head = (uint16_t)((d->hist_head + 1u) % ANKER_PUI_HIST_MAX);
    if (d->hist_n < ANKER_PUI_HIST_MAX) d->hist_n++;
}

void anker_pui_record_sample(anker_pui_t *p) {
    if (!p) return;
    p->devs[0].c1000 = p->st;
    p->devs[0].kind = ANKER_PUI_KIND_C1000;
    anker_pui_slot_record_sample(p, 0u);
}

void anker_pui_feed_p160_hist(anker_pui_t *p, uint8_t slot,
                              const uint8_t *raw12_recs, uint16_t n_recs,
                              bool is_first_chunk, bool is_done) {
    if (!p || slot >= ANKER_PUI_MAX_DEVS) return;
    anker_pui_dev_t *d = &p->devs[slot];
    if (is_first_chunk) {
        d->p160_hist_n = 0u;
        d->p160.hist_loading = !is_done;
    }
    if (raw12_recs && n_recs > 0u) {
        for (uint16_t i = 0; i < n_recs; i++) {
            const uint8_t *r = raw12_recs + (size_t)i * 12u;
            uint32_t port_mw[3];
            uint32_t tot_mw = 0u;
            for (uint8_t port = 0; port < 3u; port++) {
                uint16_t mv = rd_u16_le(r + port * 4u);
                uint16_t ma = rd_u16_le(r + port * 4u + 2u);
                if (mv == 0xFFFFu || ma == 0xFFFFu) {
                    port_mw[port] = 0u;
                } else {
                    port_mw[port] = ((uint32_t)mv * (uint32_t)ma) / 1000u;
                }
                tot_mw += port_mw[port];
            }
            if (d->p160_hist_n >= ANKER_P160_HIST_MAX) {
                for (uint8_t ch = 0; ch < 4u; ch++) {
                    memmove(&d->p160_hist[ch][0], &d->p160_hist[ch][1],
                            (ANKER_P160_HIST_MAX - 1u) * sizeof(d->p160_hist[ch][0]));
                }
                d->p160_hist_n = ANKER_P160_HIST_MAX - 1u;
            }
            uint16_t k = d->p160_hist_n++;
            uint32_t dw0 = (tot_mw + 50u) / 100u;
            uint32_t dw1 = (port_mw[0] + 50u) / 100u;
            uint32_t dw2 = (port_mw[1] + 50u) / 100u;
            uint32_t dw3 = (port_mw[2] + 50u) / 100u;
            d->p160_hist[0][k] = (dw0 > 65535u) ? 65535u : (uint16_t)dw0;
            d->p160_hist[1][k] = (dw1 > 65535u) ? 65535u : (uint16_t)dw1;
            d->p160_hist[2][k] = (dw2 > 65535u) ? 65535u : (uint16_t)dw2;
            d->p160_hist[3][k] = (dw3 > 65535u) ? 65535u : (uint16_t)dw3;
        }
    }
    d->p160.hist_count = d->p160_hist_n;
    if (is_done) {
        d->p160.hist_loading = false;
        if (d->mounted && d->kind == ANKER_PUI_KIND_P160) {
            char base[28], path[40];
            slot_base_path(p, slot, ANKER_PUI_KIND_P160, base, sizeof base);
            fmt_vals_p160_graph(d, p->tx_vals, sizeof p->tx_vals);
            snprintf(path, sizeof path, "%s/graph", base);
            (void)push_screen(p, path, NULL, p->tx_vals);

            fmt_vals_p160_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
            snprintf(path, sizeof path, "%s/graph/opts", base);
            (void)push_screen(p, path, NULL, p->tx_vals);

            fmt_vals_p160_menu(d, p->tx_vals, sizeof p->tx_vals);
            snprintf(path, sizeof path, "%s/menu", base);
            (void)push_screen(p, path, NULL, p->tx_vals);
        }
    }
}

/* ---- Per-Slot Mount / Unmount / Push ---- */

static int mount_c1000_slot(anker_pui_t *p, uint8_t slot, bool legacy) {
    anker_pui_dev_t *d = &p->devs[slot];
    const anker_c1000_state_t *s = &d->c1000;
    char base[28], path[40], mid[24], wid[24], badge[16], req[256];

    if (legacy) {
        snprintf(base, sizeof base, "/anker");
        snprintf(mid, sizeof mid, "anker");
    } else {
        snprintf(base, sizeof base, "/anker/c1000_%u", (unsigned)slot);
        snprintf(mid, sizeof mid, "anker_c1000_%u", (unsigned)slot);
    }
    const char *title = d->label[0] ? d->label : "SOLIX C1000";
    snprintf(badge, sizeof badge, "%u%%", (unsigned)s->battery_pct);
    snprintf(req, sizeof req,
             "{\"id\":\"%s\",\"title\":\"%s\",\"sub\":\"SOLIX Power Station\","
             "\"icon\":2,\"path\":\"%s\",\"badge\":\"%s\",\"bc\":%u}",
             mid, title, base,
             s->streaming ? badge : s->state_label,
             (unsigned)(s->streaming ? soc_color(s) : COL_ORANGE));
    if (bus_invoke(p, "pui.mount", req) < 0) return -1;

    fmt_schema_c1000_dash(base, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_dash(s, p->tx_vals, sizeof p->tx_vals);
    if (push_screen(p, base, p->tx_schema, p->tx_vals) < 0) return -1;

    fmt_schema_c1000_menu(base, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_menu(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/menu", base);
    (void)push_screen(p, path, p->tx_schema, p->tx_vals);

    fmt_vals_usb(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/usb", base);
    (void)push_screen(p, path, K_SCHEMA_USB, p->tx_vals);

    fmt_vals_inverter(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/inverter", base);
    (void)push_screen(p, path, K_SCHEMA_INVERTER, p->tx_vals);

    fmt_vals_charging(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/charging", base);
    (void)push_screen(p, path, K_SCHEMA_CHARGING, p->tx_vals);

    fmt_vals_display(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/display", base);
    (void)push_screen(p, path, K_SCHEMA_DISPLAY, p->tx_vals);

    fmt_vals_system(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/system", base);
    (void)push_screen(p, path, K_SCHEMA_SYSTEM, p->tx_vals);

    fmt_schema_c1000_graph(base, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_c1000_graph(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph", base);
    (void)push_screen(p, path, p->tx_schema, p->tx_vals);

    fmt_schema_c1000_graph_opts(base, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_c1000_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph/opts", base);
    (void)push_screen(p, path, p->tx_schema, p->tx_vals);

    fmt_schema_anker_y(base, ANKER_PUI_KIND_C1000, -1, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_anker_y(d, ANKER_PUI_KIND_C1000, -1, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph/y", base);
    (void)push_screen(p, path, p->tx_schema, p->tx_vals);
    for (int8_t ch = 0; ch < 3; ch++) {
        fmt_schema_anker_y(base, ANKER_PUI_KIND_C1000, ch, p->tx_schema, sizeof p->tx_schema);
        fmt_vals_anker_y(d, ANKER_PUI_KIND_C1000, ch, p->tx_vals, sizeof p->tx_vals);
        snprintf(path, sizeof path, "%s/graph/y%d", base, (int)ch);
        (void)push_screen(p, path, p->tx_schema, p->tx_vals);
    }

    if (legacy) {
        fmt_wvals_c1000_hero(s, p->tx_vals, sizeof p->tx_vals);
        (void)push_widget(p, "soc", "C1000 SoC", "bar", 2u, "/anker", K_WSCHEMA_C1000_HERO, p->tx_vals);

        fmt_wvals_power(d, p->tx_vals, sizeof p->tx_vals);
        (void)push_widget(p, "power", "C1000 Power", "graph", 10u, "/anker/graph", K_WSCHEMA_POWER, p->tx_vals);

        fmt_wvals_outputs(s, p->tx_vals, sizeof p->tx_vals);
        (void)push_widget(p, "outputs", "C1000 Outputs", "compact", 3u, "/anker/inverter", K_WSCHEMA_OUTPUTS, p->tx_vals);
    } else {
        snprintf(wid, sizeof wid, "c1000_%u", (unsigned)slot);
        fmt_wvals_c1000_hero(s, p->tx_vals, sizeof p->tx_vals);
        (void)push_widget(p, wid, title, "bar", 2u, base, K_WSCHEMA_C1000_HERO, p->tx_vals);
    }
    return 0;
}

static int mount_p160_slot(anker_pui_t *p, uint8_t slot) {
    anker_pui_dev_t *d = &p->devs[slot];
    const anker_p160_state_t *s = &d->p160;
    char base[28], path[40], mid[24], wid[24], badge[16], req[256];

    snprintf(base, sizeof base, "/anker/p160_%u", (unsigned)slot);
    snprintf(mid, sizeof mid, "anker_p160_%u", (unsigned)slot);
    snprintf(wid, sizeof wid, "p160_%u", (unsigned)slot);
    const char *title = d->label[0] ? d->label : "Prime 160W";
    fmt_p160_total_w(s->total_w_tenths, badge, sizeof badge);

    snprintf(req, sizeof req,
             "{\"id\":\"%s\",\"title\":\"%s\",\"sub\":\"160W GaN Charger\","
             "\"icon\":1,\"path\":\"%s\",\"badge\":\"%s\",\"bc\":%u}",
             mid, title, base, badge,
             (unsigned)(s->total_w_tenths > 0u ? COL_YELLOW : COL_DKGRAY));
    if (bus_invoke(p, "pui.mount", req) < 0) return -1;

    fmt_schema_p160_dash(base, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_p160_dash(s, p->tx_vals, sizeof p->tx_vals);
    if (push_screen(p, base, p->tx_schema, p->tx_vals) < 0) return -1;

    fmt_schema_p160_menu(base, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_p160_menu(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/menu", base);
    (void)push_screen(p, path, p->tx_schema, p->tx_vals);

    fmt_schema_p160_graph(base, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_p160_graph(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph", base);
    (void)push_screen(p, path, p->tx_schema, p->tx_vals);

    fmt_schema_p160_graph_opts(base, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_p160_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph/opts", base);
    (void)push_screen(p, path, p->tx_schema, p->tx_vals);

    fmt_schema_anker_y(base, ANKER_PUI_KIND_P160, -1, p->tx_schema, sizeof p->tx_schema);
    fmt_vals_anker_y(d, ANKER_PUI_KIND_P160, -1, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph/y", base);
    (void)push_screen(p, path, p->tx_schema, p->tx_vals);
    for (int8_t ch = 0; ch < 4; ch++) {
        fmt_schema_anker_y(base, ANKER_PUI_KIND_P160, ch, p->tx_schema, sizeof p->tx_schema);
        fmt_vals_anker_y(d, ANKER_PUI_KIND_P160, ch, p->tx_vals, sizeof p->tx_vals);
        snprintf(path, sizeof path, "%s/graph/y%d", base, (int)ch);
        (void)push_screen(p, path, p->tx_schema, p->tx_vals);
    }

    fmt_wvals_p160_hero(s, p->tx_vals, sizeof p->tx_vals);
    (void)push_widget(p, wid, title, "compact", 1u, base, K_WSCHEMA_P160_HERO, p->tx_vals);
    return 0;
}

int anker_pui_slot_mount(anker_pui_t *p, uint8_t slot) {
    if (!p || !p->bus_call || slot >= ANKER_PUI_MAX_DEVS) return -1;
    anker_pui_dev_t *d = &p->devs[slot];
    if (!d->active || d->kind == ANKER_PUI_KIND_NONE) return -1;
    int rc;
    if (d->kind == ANKER_PUI_KIND_P160) {
        rc = mount_p160_slot(p, slot);
    } else {
        rc = mount_c1000_slot(p, slot, false);
    }
    if (rc == 0) {
        d->mounted = true;
        refresh_any_mounted(p);
    }
    return rc;
}

static void unmount_c1000_screens(anker_pui_t *p, const char *base) {
    static PEX_PTR_TABLE const char *k_sub[] = {
        "", "/menu", "/usb", "/inverter", "/charging",
        "/display", "/system", "/graph", "/graph/opts",
        "/graph/y", "/graph/y0", "/graph/y1", "/graph/y2"
    };
    char path[40];
    for (size_t i = 0; i < sizeof(k_sub) / sizeof(k_sub[0]); i++) {
        snprintf(path, sizeof path, "%s%s", base, k_sub[i]);
        remove_screen(p, path);
    }
}

static void unmount_p160_screens(anker_pui_t *p, const char *base) {
    static PEX_PTR_TABLE const char *k_sub[] = {
        "", "/menu", "/graph", "/graph/opts",
        "/graph/y", "/graph/y0", "/graph/y1", "/graph/y2", "/graph/y3"
    };
    char path[40];
    for (size_t i = 0; i < sizeof(k_sub) / sizeof(k_sub[0]); i++) {
        snprintf(path, sizeof path, "%s%s", base, k_sub[i]);
        remove_screen(p, path);
    }
}

void anker_pui_slot_unmount(anker_pui_t *p, uint8_t slot) {
    if (!p || slot >= ANKER_PUI_MAX_DEVS) return;
    anker_pui_dev_t *d = &p->devs[slot];
    if (!d->mounted) return;

    char req[64], base[28], wid[24];
    if (d->kind == ANKER_PUI_KIND_P160) {
        snprintf(base, sizeof base, "/anker/p160_%u", (unsigned)slot);
        snprintf(wid, sizeof wid, "p160_%u", (unsigned)slot);
        snprintf(req, sizeof req, "{\"id\":\"anker_p160_%u\"}", (unsigned)slot);
        (void)bus_invoke(p, "pui.unmount", req);
        remove_widget(p, wid);
        unmount_p160_screens(p, base);
    } else if (d->kind == ANKER_PUI_KIND_C1000) {
        snprintf(base, sizeof base, "/anker/c1000_%u", (unsigned)slot);
        snprintf(wid, sizeof wid, "c1000_%u", (unsigned)slot);
        snprintf(req, sizeof req, "{\"id\":\"anker_c1000_%u\"}", (unsigned)slot);
        (void)bus_invoke(p, "pui.unmount", req);
        remove_widget(p, wid);
        unmount_c1000_screens(p, base);
    }
    d->mounted = false;
    d->active = false;
    refresh_any_mounted(p);
}

static int push_c1000_slot_values(anker_pui_t *p, uint8_t slot, bool legacy) {
    anker_pui_dev_t *d = &p->devs[slot];
    const anker_c1000_state_t *s = &d->c1000;
    char base[28], path[40], wid[24];

    if (legacy) snprintf(base, sizeof base, "/anker");
    else snprintf(base, sizeof base, "/anker/c1000_%u", (unsigned)slot);

    fmt_vals_dash(s, p->tx_vals, sizeof p->tx_vals);
    if (push_screen(p, base, NULL, p->tx_vals) < 0) {
        if (legacy) p->mounted = false;
        d->mounted = false;
        refresh_any_mounted(p);
        return -1;
    }

    fmt_vals_menu(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/menu", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_vals_usb(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/usb", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_vals_inverter(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/inverter", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_vals_charging(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/charging", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_vals_display(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/display", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_vals_system(s, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/system", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_vals_c1000_graph(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_vals_c1000_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph/opts", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    if (legacy) {
        fmt_wvals_c1000_hero(s, p->tx_vals, sizeof p->tx_vals);
        (void)push_widget(p, "soc", NULL, NULL, 0u, NULL, NULL, p->tx_vals);

        fmt_wvals_power(d, p->tx_vals, sizeof p->tx_vals);
        (void)push_widget(p, "power", NULL, NULL, 0u, NULL, NULL, p->tx_vals);

        fmt_wvals_outputs(s, p->tx_vals, sizeof p->tx_vals);
        (void)push_widget(p, "outputs", NULL, NULL, 0u, NULL, NULL, p->tx_vals);
    } else {
        snprintf(wid, sizeof wid, "c1000_%u", (unsigned)slot);
        fmt_wvals_c1000_hero(s, p->tx_vals, sizeof p->tx_vals);
        (void)push_widget(p, wid, NULL, NULL, 0u, NULL, NULL, p->tx_vals);
    }
    return 0;
}

static int push_p160_slot_values(anker_pui_t *p, uint8_t slot) {
    anker_pui_dev_t *d = &p->devs[slot];
    const anker_p160_state_t *s = &d->p160;
    char base[28], path[40], wid[24];

    snprintf(base, sizeof base, "/anker/p160_%u", (unsigned)slot);
    snprintf(wid, sizeof wid, "p160_%u", (unsigned)slot);

    fmt_vals_p160_dash(s, p->tx_vals, sizeof p->tx_vals);
    if (push_screen(p, base, NULL, p->tx_vals) < 0) {
        d->mounted = false;
        refresh_any_mounted(p);
        return -1;
    }

    fmt_vals_p160_menu(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/menu", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_vals_p160_graph(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_vals_p160_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
    snprintf(path, sizeof path, "%s/graph/opts", base);
    (void)push_screen(p, path, NULL, p->tx_vals);

    fmt_wvals_p160_hero(s, p->tx_vals, sizeof p->tx_vals);
    (void)push_widget(p, wid, NULL, NULL, 0u, NULL, NULL, p->tx_vals);
    return 0;
}

int anker_pui_slot_push_values(anker_pui_t *p, uint8_t slot) {
    if (!p || slot >= ANKER_PUI_MAX_DEVS) return -1;
    anker_pui_dev_t *d = &p->devs[slot];
    if (!d->mounted) return -1;
    if (d->kind == ANKER_PUI_KIND_P160) {
        return push_p160_slot_values(p, slot);
    }
    if (d->kind == ANKER_PUI_KIND_C1000) {
        return push_c1000_slot_values(p, slot, p->legacy_mode && slot == 0u);
    }
    return -1;
}

/* ---- Legacy Single-C1000 Mount / Unmount / Push Wrappers ---- */

int anker_pui_mount_all(anker_pui_t *p) {
    if (!p || !p->bus_call) return -1;
    anker_pui_dev_t *d = &p->devs[0];
    d->active = true;
    d->kind = ANKER_PUI_KIND_C1000;
    if (!d->label[0]) snprintf(d->label, sizeof d->label, "Anker C1000");
    d->c1000 = p->st;
    if (d->y_max <= d->y_min) anker_init_scales(d, ANKER_PUI_KIND_C1000);
    p->legacy_mode = true;
    if (mount_c1000_slot(p, 0u, true) < 0) return -1;
    p->mounted = true;
    d->mounted = true;
    refresh_any_mounted(p);
    return 0;
}

void anker_pui_unmount(anker_pui_t *p) {
    if (!p) return;
    if (p->legacy_mode && p->mounted) {
        (void)bus_invoke(p, "pui.unmount", "{\"id\":\"anker\"}");
        remove_widget(p, "soc");
        remove_widget(p, "power");
        remove_widget(p, "outputs");
        unmount_c1000_screens(p, "/anker");
        p->mounted = false;
        p->legacy_mode = false;
        p->devs[0].mounted = false;
        p->devs[0].active = false;
    }
    for (uint8_t i = 0; i < ANKER_PUI_MAX_DEVS; i++) {
        if (p->devs[i].mounted) anker_pui_slot_unmount(p, i);
    }
    refresh_any_mounted(p);
}

int anker_pui_push_values(anker_pui_t *p) {
    if (!p) return -1;
    if (p->legacy_mode) {
        if (!p->mounted) return -1;
        p->devs[0].c1000 = p->st;
        return push_c1000_slot_values(p, 0u, true);
    }
    int rc = -1;
    for (uint8_t i = 0; i < ANKER_PUI_MAX_DEVS; i++) {
        if (p->devs[i].mounted) {
            if (anker_pui_slot_push_values(p, i) == 0) rc = 0;
        }
    }
    return rc;
}

/* ---- Action Dispatch ---- */

static int apply_setter(anker_pui_t *p, uint8_t slot, const char *field, int32_t value,
                        const char *toast_ok, char *reply, size_t cap) {
    char err[64] = {0};
    int rc = 0;
    if (p->set_dev_field) {
        rc = p->set_dev_field(slot, field, value, err, sizeof err, p->dev_ctx);
    } else if (p->set_field && slot == 0u) {
        rc = p->set_field(field, value, err, sizeof err, p->ctx);
    }
    if (rc < 0) {
        return snprintf(reply, cap, "{\"ok\":false,\"toast\":\"%s\"}",
                        err[0] ? err : "Device offline");
    }
    if (p->legacy_mode && slot == 0u) {
        p->st = p->devs[0].c1000;
        (void)anker_pui_push_values(p);
    } else {
        (void)anker_pui_slot_push_values(p, slot);
    }
    return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"%s\",\"vibe\":\"short\"}", toast_ok);
}

static void decode_act91(int32_t val, uint32_t *end_out, uint16_t *stride_out,
                         uint8_t *dir_out, bool *hold_out) {
    uint32_t uval = (uint32_t)val;
    if (uval & (1u << 23)) {
        /* v2 multi-hour encoding */
        static const uint16_t k_str2[7] = { 1u, 2u, 4u, 10u, 30u, 60u, 300u };
        *end_out = uval & 0x1FFFFu;
        uint8_t scode = (uint8_t)((uval >> 17) & 7u);
        if (scode >= 7u) scode = 6u;
        *stride_out = k_str2[scode];
        *dir_out = (uint8_t)((uval >> 20) & 3u);
        *hold_out = (((uval >> 22) & 1u) != 0u);
    } else {
        /* Legacy v1 encoding */
        static const uint16_t k_str1[4] = { 1u, 2u, 4u, 8u };
        *end_out = uval & 0x3FFFu;
        *stride_out = k_str1[(uval >> 14) & 3u];
        *dir_out = (uint8_t)((uval >> 16) & 3u);
        *hold_out = (((uval >> 18) & 1u) != 0u);
    }
}

static int handle_p160_act(anker_pui_t *p, uint8_t slot, const char *base,
                           int32_t act_id, bool has_val, int32_t val,
                           char *reply, size_t cap) {
    anker_pui_dev_t *d = &p->devs[slot];
    anker_p160_state_t *s = &d->p160;

    switch (act_id) {
    case ACT_P160_C1_TOGGLE: {
        bool next = has_val ? (val != 0) : !s->c1_on;
        s->c1_on = next;
        return apply_setter(p, slot, "c1_on", next ? 1 : 0,
                            next ? "Port C1 ON" : "Port C1 OFF", reply, cap);
    }
    case ACT_P160_C2_TOGGLE: {
        bool next = has_val ? (val != 0) : !s->c2_on;
        s->c2_on = next;
        return apply_setter(p, slot, "c2_on", next ? 1 : 0,
                            next ? "Port C2 ON" : "Port C2 OFF", reply, cap);
    }
    case ACT_P160_C3_TOGGLE: {
        bool next = has_val ? (val != 0) : !s->c3_on;
        s->c3_on = next;
        return apply_setter(p, slot, "c3_on", next ? 1 : 0,
                            next ? "Port C3 ON" : "Port C3 OFF", reply, cap);
    }
    case ACT_P160_MODE: {
        uint8_t next = has_val ? (uint8_t)(val ? 1u : 0u) : (uint8_t)(s->mode == 0u ? 1u : 0u);
        s->mode = next;
        return apply_setter(p, slot, "charging_protocol", (int32_t)next,
                            next == 0u ? "Mode: AI" : "Mode: Std", reply, cap);
    }
    case ACT_P160_BRIGHT:
        if (has_val) {
            if (val < 25) val = 25;
            if (val > 100) val = 100;
            s->backlight_pct = (uint8_t)val;
            char msg[32];
            snprintf(msg, sizeof msg, "Bright: %ld%%", (long)val);
            return apply_setter(p, slot, "backlight_pct", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"%s/menu\","
            "\"act\":%d,\"title\":\"Brightness\",\"hint\":\"25 - 100%% (5%%)\","
            "\"mode\":\"linear\",\"min\":25,\"max\":100,\"step\":5,\"val\":%u,\"unit\":\"%%\"}}",
            base, ACT_P160_BRIGHT, (unsigned)(s->backlight_pct ? s->backlight_pct : 80u));

    case ACT_P160_SCREEN_OFF:
        if (has_val) {
            uint8_t ev = p160_sec_to_soff(val);
            s->screen_off = ev;
            char msg[32];
            snprintf(msg, sizeof msg, "Screen Off: %s", p160_soff_name(ev));
            return apply_setter(p, slot, "screen_off", (int32_t)ev, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"%s/menu\","
            "\"act\":%d,\"title\":\"Screen Off\",\"hint\":\"Display timeout\","
            "\"mode\":\"presets\",\"fmt\":\"dur_s\",\"presets\":[30,60,300,1800,43200],\"val\":%lu}}",
            base, ACT_P160_SCREEN_OFF, (unsigned long)p160_soff_to_sec(s->screen_off));

    case ACT_P160_GYRO: {
        bool next = has_val ? (val != 0) : !s->gyroscope;
        s->gyroscope = next;
        return apply_setter(p, slot, "gyroscope", next ? 1 : 0,
                            next ? "Gyro ON" : "Gyro OFF", reply, cap);
    }
    case ACT_P160_SCREENSAVER: {
        bool next = has_val ? (val != 0) : !s->screensaver_enabled;
        s->screensaver_enabled = next;
        return apply_setter(p, slot, "screensaver_enabled", next ? 1 : 0,
                            next ? "Saver ON" : "Saver OFF", reply, cap);
    }
    case ACT_P160_G_TOTAL:
    case ACT_P160_G_C1:
    case ACT_P160_G_C2:
    case ACT_P160_G_C3: {
        static PEX_PTR_TABLE const char *k_n[4] = { "Total W", "C1 W", "C2 W", "C3 W" };
        uint8_t bit = (uint8_t)(act_id - ACT_P160_G_TOTAL);
        uint8_t cur = d->p160_gmask ? (uint8_t)(d->p160_gmask & 0x0Fu) : 0x03u;
        uint8_t nm = (uint8_t)(cur ^ (1u << bit));
        if (nm == 0u) nm = (uint8_t)(1u << bit);
        d->p160_gmask = nm;

        /* Update cached /graph values so returning immediately serves full 6h history for enabled channels */
        char gpath[40];
        fmt_vals_p160_graph(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(gpath, sizeof gpath, "%s/graph", base);
        (void)push_screen(p, gpath, NULL, p->tx_vals);

        /* Also update cached /graph/opts values & return inline patch in reply (1 BLE frame!) */
        fmt_vals_p160_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(gpath, sizeof gpath, "%s/graph/opts", base);
        (void)push_screen(p, gpath, NULL, p->tx_vals);

        if (p->tx_vals[0] == '{') {
            return snprintf(reply, cap,
                "{\"ok\":true,\"toast\":\"%s %s\",\"vibe\":\"short\","
                "\"patch\":{\"p\":\"%s/graph/opts\",%s}",
                k_n[bit], (d->p160_gmask & (1u << bit)) ? "ON" : "OFF",
                base, p->tx_vals + 1);
        }
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"%s %s\",\"vibe\":\"short\"}",
                        k_n[bit], (d->p160_gmask & (1u << bit)) ? "ON" : "OFF");
    }
    case ACT_P160_G_RESET: {
        char g_arr[560];
        uint8_t gm = d->p160_gmask ? (uint8_t)(d->p160_gmask & 0x0Fu) : 0x03u;
        build_p160_graph_series_json(d, 0u, 1u, ANKER_P160_HIST_MAX, false, g_arr, sizeof g_arr);
        (void)anker_pui_slot_push_values(p, slot);
        snprintf(p->tx_req, sizeof p->tx_req,
            "{\"p\":\"%s/graph\",\"gm\":%u,\"gage\":0,\"gstr\":1,\"gpan\":0,\"gview\":36,\"gtot\":%u",
            base, (unsigned)gm, (unsigned)d->p160_hist_n);
        size_t po = strlen(p->tx_req);
        po = append_anker_scale_json(d, ANKER_PUI_KIND_P160, true, p->tx_req, sizeof p->tx_req, po);
        po = append_s(p->tx_req, sizeof p->tx_req, po, ",\"g\":");
        po = append_s(p->tx_req, sizeof p->tx_req, po, g_arr);
        po = append_s(p->tx_req, sizeof p->tx_req, po, "}");
        if (po > 0u && po < sizeof p->tx_req) {
            (void)bus_invoke(p, "pui.patch", p->tx_req);
        }
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"6h Reset\",\"vibe\":\"short\"}");
    }
    case ACT_P160_G_SEP_Y: {
        d->sep_y = !d->sep_y;
        char gpath[40];
        fmt_vals_p160_graph(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(gpath, sizeof gpath, "%s/graph", base);
        (void)push_screen(p, gpath, NULL, p->tx_vals);

        fmt_vals_p160_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(gpath, sizeof gpath, "%s/graph/opts", base);
        (void)push_screen(p, gpath, NULL, p->tx_vals);

        if (p->tx_vals[0] == '{') {
            return snprintf(reply, cap,
                "{\"ok\":true,\"toast\":\"Separate Y %s\",\"vibe\":\"short\","
                "\"patch\":{\"p\":\"%s/graph/opts\",%s}",
                d->sep_y ? "ON" : "OFF", base, p->tx_vals + 1);
        }
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Separate Y %s\",\"vibe\":\"short\"}",
                        d->sep_y ? "ON" : "OFF");
    }
    case ACT_P160_G_REFRESH:
        if (p->req_p160_hist) {
            int rc = p->req_p160_hist(slot, p->dev_ctx);
            if (rc < 0) {
                return snprintf(reply, cap, "{\"ok\":false,\"toast\":\"%s\"}",
                                rc == -2 ? "Read in progress" : "Charger offline");
            }
            s->hist_loading = true;
            (void)anker_pui_slot_push_values(p, slot);
            return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Pulling 6h...\",\"vibe\":\"short\"}");
        }
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"6h Ready\",\"vibe\":\"short\"}");

    case ACT_GRAPH_VIEW:
        if (has_val) {
            uint32_t req_end = 0u;
            uint16_t stride = 1u;
            uint8_t  dir = 0u;
            bool     holding = false;
            decode_act91(val, &req_end, &stride, &dir, &holding);
            if (holding && dir == 1u) {
                req_end += 12u * (uint32_t)stride;
            } else if (holding && dir == 2u) {
                uint32_t bias = 12u * (uint32_t)stride;
                req_end = (req_end > bias) ? (req_end - bias) : 0u;
            }
            uint32_t tot = (uint32_t)d->p160_hist_n;
            uint32_t max_end = (tot > 8u * (uint32_t)stride)
                             ? (tot - 8u * (uint32_t)stride) : 0u;
            if (req_end > max_end) req_end = max_end;
            uint8_t gm = d->p160_gmask ? (uint8_t)(d->p160_gmask & 0x0Fu) : 0x03u;
            char g_arr[600];
            build_p160_graph_series_json(d, (uint16_t)req_end, stride, ANKER_P160_HIST_MAX,
                                         false, g_arr, sizeof g_arr);
            snprintf(reply, cap,
                "{\"ok\":true,\"patch\":{\"p\":\"%s/graph\",\"gm\":%u,\"gage\":%lu,"
                "\"gstr\":%u,\"gtot\":%u",
                base, (unsigned)gm, (unsigned long)req_end, (unsigned)stride,
                (unsigned)d->p160_hist_n);
            size_t ro = strlen(reply);
            ro = append_anker_scale_json(d, ANKER_PUI_KIND_P160, true, reply, cap, ro);
            ro = append_s(reply, cap, ro, ",\"g\":");
            ro = append_s(reply, cap, ro, g_arr);
            ro = append_s(reply, cap, ro, "}}");
            return (int)ro;
        }
        return snprintf(reply, cap, "{\"ok\":true}");

    default:
        return snprintf(reply, cap, "{\"ok\":true}");
    }
}

static int handle_c1000_act(anker_pui_t *p, uint8_t slot, const char *base,
                            int32_t act_id, bool has_val, int32_t val,
                            bool has_ok, char *reply, size_t cap) {
    anker_pui_dev_t *d = &p->devs[slot];
    if (p->legacy_mode && slot == 0u) d->c1000 = p->st;
    anker_c1000_state_t *s = &d->c1000;

    switch (act_id) {
    case ACT_AC_TOGGLE:
        if (s->ac_output_enabled && !has_ok && !has_val) {
            return snprintf(reply, cap,
                "{\"ok\":true,\"modal\":{\"kind\":\"confirm\",\"path\":\"%s/inverter\","
                "\"act\":%d,\"title\":\"Turn AC OFF?\","
                "\"body\":\"Connected AC loads will lose power.\",\"bg\":%u}}",
                base, ACT_AC_TOGGLE, (unsigned)COL_DKRED);
        }
        {
            bool next = has_val ? (val != 0) : (has_ok ? false : !s->ac_output_enabled);
            s->ac_output_enabled = next;
            return apply_setter(p, slot, "ac_output_enabled", next ? 1 : 0,
                                next ? "AC Inverter ON" : "AC Inverter OFF", reply, cap);
        }

    case ACT_SMART_AC:
        s->smart_ac_output = !s->smart_ac_output;
        return apply_setter(p, slot, "smart_ac_output", s->smart_ac_output ? 1 : 0,
                            s->smart_ac_output ? "Smart AC ON" : "Smart AC OFF", reply, cap);

    case ACT_AC_TIMER:
        if (has_val) {
            if (val < 0) val = 0;
            if (val > 86400) val = 86400;
            s->ac_countdown_s = (uint32_t)val;
            char tb[16], msg[32];
            fmt_dur_s(s->ac_countdown_s, tb, sizeof tb);
            snprintf(msg, sizeof msg, "AC Timer: %s", tb);
            return apply_setter(p, slot, "ac_countdown_s", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"%s/inverter\","
            "\"act\":%d,\"title\":\"AC Shutoff Timer\",\"hint\":\"Off to 24 hr\","
            "\"mode\":\"timer\",\"fmt\":\"dur_s\",\"min\":0,\"max\":86400,\"val\":%lu}}",
            base, ACT_AC_TIMER, (unsigned long)s->ac_countdown_s);

    case ACT_DC_TOGGLE:
        s->car_output_enabled = !s->car_output_enabled;
        return apply_setter(p, slot, "car_output_enabled", s->car_output_enabled ? 1 : 0,
                            s->car_output_enabled ? "DC Output ON" : "DC Output OFF", reply, cap);

    case ACT_CAR_SAVE:
        s->car_power_saving = !s->car_power_saving;
        return apply_setter(p, slot, "car_power_saving", s->car_power_saving ? 1 : 0,
                            s->car_power_saving ? "Car Save ON" : "Car Save OFF", reply, cap);

    case ACT_DC_TIMER:
        if (has_val) {
            if (val < 0) val = 0;
            if (val > 86400) val = 86400;
            s->car_countdown_s = (uint32_t)val;
            char tb[16], msg[32];
            fmt_dur_s(s->car_countdown_s, tb, sizeof tb);
            snprintf(msg, sizeof msg, "DC Timer: %s", tb);
            return apply_setter(p, slot, "car_countdown_s", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"%s/inverter\","
            "\"act\":%d,\"title\":\"DC Shutoff Timer\",\"hint\":\"Off to 24 hr\","
            "\"mode\":\"timer\",\"fmt\":\"dur_s\",\"min\":0,\"max\":86400,\"val\":%lu}}",
            base, ACT_DC_TIMER, (unsigned long)s->car_countdown_s);

    case ACT_AC_LIMIT:
        if (has_val) {
            if (val < 100) val = 100;
            if (val > 1300) val = 1300;
            s->ac_charge_power_w = (uint16_t)val;
            char msg[32];
            snprintf(msg, sizeof msg, "AC Limit: %ldW", (long)val);
            return apply_setter(p, slot, "ac_charge_power_w", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"%s/charging\","
            "\"act\":%d,\"title\":\"AC Charge Limit\",\"hint\":\"100 - 1300 W (50W)\","
            "\"mode\":\"linear\",\"min\":100,\"max\":1300,\"step\":50,\"val\":%u,\"unit\":\"W\"}}",
            base, ACT_AC_LIMIT, (unsigned)s->ac_charge_power_w);

    case ACT_ULTRA_FAST:
        s->ultra_fast_charging = !s->ultra_fast_charging;
        return apply_setter(p, slot, "ultra_fast_charging", s->ultra_fast_charging ? 1 : 0,
                            s->ultra_fast_charging ? "Ultra-Fast ON" : "Ultra-Fast OFF", reply, cap);

    case ACT_SCREEN_TOGGLE:
        s->screen_enabled = !s->screen_enabled;
        return apply_setter(p, slot, "screen_enabled", s->screen_enabled ? 1 : 0,
                            s->screen_enabled ? "Screen ON" : "Screen OFF", reply, cap);

    case ACT_AMBIENT_CYCLE:
        s->ambient_light = (uint8_t)((s->ambient_light + 1u) % 5u);
        {
            char msg[32];
            snprintf(msg, sizeof msg, "Light: %s", ambient_name(s->ambient_light));
            return apply_setter(p, slot, "ambient_light", (int32_t)s->ambient_light, msg, reply, cap);
        }

    case ACT_BRIGHT_CYCLE:
        s->lcd_brightness = (uint8_t)((s->lcd_brightness % 3u) + 1u);
        {
            char msg[32];
            snprintf(msg, sizeof msg, "Bright: %s", bright_name(s->lcd_brightness));
            return apply_setter(p, slot, "lcd_brightness", (int32_t)s->lcd_brightness, msg, reply, cap);
        }

    case ACT_TEMP_UNIT:
        s->temp_unit = s->temp_unit ? 0u : 1u;
        return apply_setter(p, slot, "temp_unit", (int32_t)s->temp_unit,
                            s->temp_unit ? "Temp: F" : "Temp: C", reply, cap);

    case ACT_PORT_MEMORY:
        s->output_port_memory = !s->output_port_memory;
        return apply_setter(p, slot, "output_port_memory", s->output_port_memory ? 1 : 0,
                            s->output_port_memory ? "Port Mem ON" : "Port Mem OFF", reply, cap);

    case ACT_DEV_TIMEOUT:
        if (has_val) {
            s->device_timeout_min = (uint16_t)(val < 0 ? 0 : val);
            char tb[16], msg[32];
            fmt_dur_min(s->device_timeout_min, tb, sizeof tb);
            snprintf(msg, sizeof msg, "Auto-Off: %s", tb);
            return apply_setter(p, slot, "device_timeout_min", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"%s/display\","
            "\"act\":%d,\"title\":\"Device Auto-Off\",\"hint\":\"Idle power off\","
            "\"mode\":\"presets\",\"fmt\":\"dur_min\",\"presets\":[0,30,60,120,240,360,720,1440],\"val\":%u}}",
            base, ACT_DEV_TIMEOUT, (unsigned)s->device_timeout_min);

    case ACT_SCR_TIMEOUT:
        if (has_val) {
            s->screen_timeout_s = (uint16_t)(val < 20 ? 20 : val);
            char tb[16], msg[32];
            fmt_dur_s(s->screen_timeout_s, tb, sizeof tb);
            snprintf(msg, sizeof msg, "Screen: %s", tb);
            return apply_setter(p, slot, "screen_timeout_s", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"%s/display\","
            "\"act\":%d,\"title\":\"Screen Timeout\",\"hint\":\"LCD auto-off\","
            "\"mode\":\"presets\",\"fmt\":\"dur_s\",\"presets\":[20,30,60,300,1800],\"val\":%u}}",
            base, ACT_SCR_TIMEOUT, (unsigned)s->screen_timeout_s);

    case ACT_GRAPH_IN:
    case ACT_GRAPH_OUT:
    case ACT_GRAPH_SOLAR: {
        static PEX_PTR_TABLE const char *k_n[3] = { "Input W", "Output W", "Solar W" };
        uint8_t bit = (uint8_t)(act_id - ACT_GRAPH_IN);
        uint8_t cur = d->graph_mask ? (uint8_t)(d->graph_mask & 0x07u) : 0x07u;
        uint8_t nm = (uint8_t)(cur ^ (1u << bit));
        if (nm == 0u) nm = (uint8_t)(1u << bit);
        d->graph_mask = nm;
        char gpath[40];
        fmt_vals_c1000_graph(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(gpath, sizeof gpath, "%s/graph", base);
        (void)push_screen(p, gpath, NULL, p->tx_vals);

        fmt_vals_c1000_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(gpath, sizeof gpath, "%s/graph/opts", base);
        (void)push_screen(p, gpath, NULL, p->tx_vals);

        if (p->tx_vals[0] == '{') {
            return snprintf(reply, cap,
                "{\"ok\":true,\"toast\":\"%s %s\",\"vibe\":\"short\","
                "\"patch\":{\"p\":\"%s/graph/opts\",%s}",
                k_n[bit], (d->graph_mask & (1u << bit)) ? "ON" : "OFF",
                base, p->tx_vals + 1);
        }
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"%s %s\",\"vibe\":\"short\"}",
                        k_n[bit], (d->graph_mask & (1u << bit)) ? "ON" : "OFF");
    }

    case ACT_GRAPH_RESET:
        if (p->legacy_mode && slot == 0u) (void)anker_pui_push_values(p);
        else (void)anker_pui_slot_push_values(p, slot);
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Live view\",\"vibe\":\"short\"}");

    case ACT_GRAPH_SEP_Y: {
        d->sep_y = !d->sep_y;
        char gpath[40];
        fmt_vals_c1000_graph(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(gpath, sizeof gpath, "%s/graph", base);
        (void)push_screen(p, gpath, NULL, p->tx_vals);

        fmt_vals_c1000_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(gpath, sizeof gpath, "%s/graph/opts", base);
        (void)push_screen(p, gpath, NULL, p->tx_vals);

        if (p->tx_vals[0] == '{') {
            return snprintf(reply, cap,
                "{\"ok\":true,\"toast\":\"Separate Y %s\",\"vibe\":\"short\","
                "\"patch\":{\"p\":\"%s/graph/opts\",%s}",
                d->sep_y ? "ON" : "OFF", base, p->tx_vals + 1);
        }
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Separate Y %s\",\"vibe\":\"short\"}",
                        d->sep_y ? "ON" : "OFF");
    }

    case ACT_GRAPH_VIEW:
        if (has_val) {
            uint32_t req_end = 0u;
            uint16_t stride = 1u;
            uint8_t  dir = 0u;
            bool     holding = false;
            decode_act91(val, &req_end, &stride, &dir, &holding);
            if (holding && dir == 1u) {
                req_end += 12u * (uint32_t)stride;
            } else if (holding && dir == 2u) {
                uint32_t bias = 12u * (uint32_t)stride;
                req_end = (req_end > bias) ? (req_end - bias) : 0u;
            }
            uint32_t tot = (uint32_t)d->hist_n;
            uint32_t max_end = (tot > 8u * (uint32_t)stride)
                             ? (tot - 8u * (uint32_t)stride) : 0u;
            if (req_end > max_end) req_end = max_end;
            uint8_t gm = d->graph_mask ? (uint8_t)(d->graph_mask & 0x07u) : 0x07u;
            char g_arr[360];
            build_c1000_graph_series_json(d, (uint16_t)req_end, stride, 48u, g_arr, sizeof g_arr);
            snprintf(reply, cap,
                "{\"ok\":true,\"patch\":{\"p\":\"%s/graph\",\"gm\":%u,\"gage\":%lu,"
                "\"gstr\":%u,\"gtot\":%u",
                base, (unsigned)gm, (unsigned long)req_end, (unsigned)stride,
                (unsigned)d->hist_n);
            size_t ro = strlen(reply);
            ro = append_anker_scale_json(d, ANKER_PUI_KIND_C1000, true, reply, cap, ro);
            ro = append_s(reply, cap, ro, ",\"g\":");
            ro = append_s(reply, cap, ro, g_arr);
            ro = append_s(reply, cap, ro, "}}");
            return (int)ro;
        }
        return snprintf(reply, cap, "{\"ok\":true}");

    default:
        return snprintf(reply, cap, "{\"ok\":true}");
    }
}

static void push_anker_graph_and_scale_screens(anker_pui_t *p, uint8_t slot, uint8_t kind,
                                               const char *base) {
    anker_pui_dev_t *d = &p->devs[slot];
    char spath[48];
    if (kind == ANKER_PUI_KIND_P160) {
        fmt_vals_p160_graph(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(spath, sizeof spath, "%s/graph", base);
        (void)push_screen(p, spath, NULL, p->tx_vals);

        fmt_vals_p160_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(spath, sizeof spath, "%s/graph/opts", base);
        (void)push_screen(p, spath, NULL, p->tx_vals);
    } else {
        fmt_vals_c1000_graph(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(spath, sizeof spath, "%s/graph", base);
        (void)push_screen(p, spath, NULL, p->tx_vals);

        fmt_vals_c1000_graph_opts(d, p->tx_vals, sizeof p->tx_vals);
        snprintf(spath, sizeof spath, "%s/graph/opts", base);
        (void)push_screen(p, spath, NULL, p->tx_vals);
    }
    uint8_t n_ch = (kind == ANKER_PUI_KIND_P160) ? 4u : 3u;
    fmt_vals_anker_y(d, kind, -1, p->tx_vals, sizeof p->tx_vals);
    snprintf(spath, sizeof spath, "%s/graph/y", base);
    (void)push_screen(p, spath, NULL, p->tx_vals);
    for (int8_t c = 0; c < (int8_t)n_ch; c++) {
        fmt_vals_anker_y(d, kind, c, p->tx_vals, sizeof p->tx_vals);
        snprintf(spath, sizeof spath, "%s/graph/y%d", base, (int)c);
        (void)push_screen(p, spath, NULL, p->tx_vals);
    }
}

static int handle_anker_y_act(anker_pui_t *p, uint8_t slot, uint8_t kind, const char *base,
                              const char *path, int8_t ych, const char *params,
                              bool has_val, int32_t val, char *reply, size_t cap) {
    anker_pui_dev_t *d = &p->devs[slot];
    if (p->legacy_mode && slot == 0u && kind == ANKER_PUI_KIND_C1000) d->c1000 = p->st;

    char id_s[16] = {0}, act_s[16] = {0};
    (void)get_str(params, "id", id_s, sizeof id_s);
    (void)get_str(params, "act", act_s, sizeof act_s);
    if (!id_s[0] && act_s[0] && strcmp(act_s, "set") != 0 && strcmp(act_s, "tap") != 0) {
        snprintf(id_s, sizeof id_s, "%s", act_s);
    }
    bool is_set = (strcmp(act_s, "set") == 0) || has_val;

    const ak_ch_spec_t *sp = (kind == ANKER_PUI_KIND_P160) ? K_P160_CH : K_C1000_CH;
    int32_t lim_lo  = 0;
    int32_t lim_hi  = (kind == ANKER_PUI_KIND_P160) ? 160 : 2400;
    int32_t def_hi  = (kind == ANKER_PUI_KIND_P160) ? 160 : 1800;
    int32_t step    = (kind == ANKER_PUI_KIND_P160) ? 5   : 50;
    const char *lbl = (ych < 0) ? "Y" : sp[ych].name;
    char gpath[40];
    snprintf(gpath, sizeof gpath, "%s/graph", base);

    if (strcmp(id_s, "max") == 0 || strcmp(id_s, "min") == 0) {
        bool is_max = (strcmp(id_s, "max") == 0);
        int32_t *cur_p = (ych < 0) ? (is_max ? &d->y_max : &d->y_min)
                                   : (is_max ? &d->ch_ymax[ych] : &d->ch_ymin[ych]);
        int32_t other  = (ych < 0) ? (is_max ? d->y_min : d->y_max)
                                   : (is_max ? d->ch_ymin[ych] : d->ch_ymax[ych]);
        if (!is_set) {
            return snprintf(reply, cap,
                "{\"ok\":true,\"modal\":{\"kind\":\"graph_adjust\","
                "\"path\":\"%s\",\"gpath\":\"%s\",\"id\":\"%s\","
                "\"t\":\"%s %s\",\"ch\":%d,\"bound\":\"%s\",\"sep\":%u,"
                "\"min\":%ld,\"max\":%ld,\"step\":%ld,\"v\":%ld,"
                "\"other\":%ld,\"dec\":0,\"unit\":\"W\"}}",
                path, gpath, id_s,
                lbl, is_max ? "Max" : "Min", (int)ych, id_s,
                (ych >= 0) ? 1u : 0u,
                (long)lim_lo, (long)lim_hi, (long)step, (long)*cur_p,
                (long)other);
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
        if (ych >= 0) d->sep_y = true;
        push_anker_graph_and_scale_screens(p, slot, kind, base);
        fmt_vals_anker_y(d, kind, ych, p->tx_vals, sizeof p->tx_vals);
        return snprintf(reply, cap,
            "{\"ok\":true,\"toast\":\"%s %s %ldW\",\"vibe\":\"short\","
            "\"patch\":{\"p\":\"%s\",%s}",
            lbl, is_max ? "Max" : "Min", (long)nv, path, p->tx_vals + 1);
    }

    if (ych >= 0 && strcmp(id_s, "color") == 0) {
        if (!is_set) {
            return snprintf(reply, cap,
                "{\"ok\":true,\"modal\":{\"kind\":\"graph_adjust\","
                "\"path\":\"%s\",\"gpath\":\"%s\",\"id\":\"color\","
                "\"t\":\"%s Color\",\"ch\":%d,\"bound\":\"color\",\"sep\":%u,"
                "\"min\":0,\"max\":255,\"step\":1,\"v\":%u,\"dec\":0,\"unit\":\"\"}}",
                path, gpath, lbl, (int)ych, d->sep_y ? 1u : 0u,
                (unsigned)d->ch_color[ych]);
        }
        if (val >= 192 && val <= 255) {
            d->ch_color[ych] = (uint8_t)val;
        }
        push_anker_graph_and_scale_screens(p, slot, kind, base);
        fmt_vals_anker_y(d, kind, ych, p->tx_vals, sizeof p->tx_vals);
        char cname[12];
        ak_color_name(d->ch_color[ych], cname, sizeof cname);
        return snprintf(reply, cap,
            "{\"ok\":true,\"toast\":\"%s Color %s\",\"vibe\":\"short\","
            "\"patch\":{\"p\":\"%s\",%s}",
            lbl, cname, path, p->tx_vals + 1);
    }

    if (ych >= 0 && strcmp(id_s, "style") == 0) {
        if (!is_set) {
            return snprintf(reply, cap,
                "{\"ok\":true,\"modal\":{\"kind\":\"graph_adjust\","
                "\"path\":\"%s\",\"gpath\":\"%s\",\"id\":\"style\","
                "\"t\":\"%s Style\",\"ch\":%d,\"bound\":\"style\",\"sep\":%u,"
                "\"min\":1,\"max\":8,\"step\":1,\"v\":%u,\"dec\":0,\"unit\":\"\"}}",
                path, gpath, lbl, (int)ych, d->sep_y ? 1u : 0u,
                (unsigned)d->ch_style[ych]);
        }
        int32_t ns = val;
        if (ns < 1) ns = 1;
        if (ns > 8) ns = 8;
        d->ch_style[ych] = (uint8_t)ns;
        push_anker_graph_and_scale_screens(p, slot, kind, base);
        fmt_vals_anker_y(d, kind, ych, p->tx_vals, sizeof p->tx_vals);
        return snprintf(reply, cap,
            "{\"ok\":true,\"toast\":\"%s Style %s\",\"vibe\":\"short\","
            "\"patch\":{\"p\":\"%s\",%s}",
            lbl, ak_style_name(d->ch_style[ych]), path, p->tx_vals + 1);
    }

    if (strcmp(id_s, "reset") == 0) {
        if (ych < 0) {
            d->y_min = lim_lo;
            d->y_max = def_hi;
        } else {
            d->ch_ymin[ych]  = lim_lo;
            d->ch_ymax[ych]  = def_hi;
            d->ch_style[ych] = sp[ych].def_style;
            d->ch_color[ych] = sp[ych].def_color;
        }
        push_anker_graph_and_scale_screens(p, slot, kind, base);
        fmt_vals_anker_y(d, kind, ych, p->tx_vals, sizeof p->tx_vals);
        return snprintf(reply, cap,
            "{\"ok\":true,\"toast\":\"%s Reset\",\"vibe\":\"short\","
            "\"patch\":{\"p\":\"%s\",%s}",
            lbl, path, p->tx_vals + 1);
    }

    return snprintf(reply, cap, "{\"ok\":true}");
}

static bool parse_anker_y_sub(const char *path, const char *base, uint8_t kind, int8_t *ch_out) {
    size_t blen = strlen(base);
    if (strncmp(path, base, blen) != 0) return false;
    const char *sub = path + blen;
    if (strcmp(sub, "/graph/y") == 0) {
        if (ch_out) *ch_out = -1;
        return true;
    }
    uint8_t max_ch = (kind == ANKER_PUI_KIND_P160) ? 4u : 3u;
    if (strncmp(sub, "/graph/y", 8) == 0 &&
        sub[8] >= '0' && sub[8] < (char)('0' + max_ch) && sub[9] == '\0') {
        if (ch_out) *ch_out = (int8_t)(sub[8] - '0');
        return true;
    }
    return false;
}

int anker_pui_handle_act(anker_pui_t *p, const char *params, char *reply, size_t cap) {
    if (!p || !params || !reply || cap < 64u) return -1;
    int32_t act_id = 0, val = 0;
    bool has_val = get_i32(params, "val", &val);
    bool ok_flag = false;
    bool has_ok = get_bool(params, "ok", &ok_flag);
    bool has_int_id = get_i32(params, "id", &act_id);

    /* Route by path: /anker/p160_<slot>/..., /anker/c1000_<slot>/..., or legacy /anker/... */
    char path[48] = {0};
    uint8_t slot = 0u;
    uint8_t kind = ANKER_PUI_KIND_C1000;
    char base[28];
    snprintf(base, sizeof base, "/anker");

    if (get_str(params, "path", path, sizeof path)) {
        if (strncmp(path, "/anker/p160_", 12) == 0 &&
            path[12] >= '0' && path[12] < (char)('0' + ANKER_PUI_MAX_DEVS)) {
            slot = (uint8_t)(path[12] - '0');
            kind = ANKER_PUI_KIND_P160;
            snprintf(base, sizeof base, "/anker/p160_%u", (unsigned)slot);
        } else if (strncmp(path, "/anker/c1000_", 13) == 0 &&
                   path[13] >= '0' && path[13] < (char)('0' + ANKER_PUI_MAX_DEVS)) {
            slot = (uint8_t)(path[13] - '0');
            kind = ANKER_PUI_KIND_C1000;
            snprintf(base, sizeof base, "/anker/c1000_%u", (unsigned)slot);
        } else {
            /* Legacy /anker/... path -> slot 0 C1000 */
            slot = 0u;
            kind = ANKER_PUI_KIND_C1000;
            snprintf(base, sizeof base, "/anker");
        }
    } else if (has_int_id && act_id >= 500 && act_id < 600) {
        /* Fallback if caller omitted path for P160 action: pick first active P160 slot */
        kind = ANKER_PUI_KIND_P160;
        for (uint8_t i = 0; i < ANKER_PUI_MAX_DEVS; i++) {
            if (p->devs[i].active && p->devs[i].kind == ANKER_PUI_KIND_P160) {
                slot = i;
                break;
            }
        }
        snprintf(base, sizeof base, "/anker/p160_%u", (unsigned)slot);
    }

    int8_t ych = -1;
    if (path[0] && parse_anker_y_sub(path, base, kind, &ych)) {
        return handle_anker_y_act(p, slot, kind, base, path, ych, params, has_val, val, reply, cap);
    }

    if (!has_int_id) {
        return snprintf(reply, cap, "{\"ok\":true}");
    }

    if (kind == ANKER_PUI_KIND_P160) {
        return handle_p160_act(p, slot, base, act_id, has_val, val, reply, cap);
    }
    return handle_c1000_act(p, slot, base, act_id, has_val, val, has_ok, reply, cap);
}

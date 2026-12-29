#include "anker_pui.h"

#if defined(PEX_TARGET_h3) || defined(PEX_TARGET_m33) || defined(PEX_TARGET_c5) || \
    defined(PEX_TARGET_c6) || defined(PEX_TARGET_m0p)
#include "pex.h"
#define snprintf pex_snprintf
#else
#include <stdio.h>
#endif
#include <string.h>

/* Action IDs matching /anker/... menu rows */
enum {
    ACT_AC_TOGGLE      = 101,
    ACT_SMART_AC       = 102,
    ACT_AC_TIMER       = 103,
    ACT_DC_TOGGLE      = 104,
    ACT_CAR_SAVE       = 105,
    ACT_DC_TIMER       = 106,

    ACT_AC_LIMIT       = 201,
    ACT_ULTRA_FAST     = 202,

    ACT_SCREEN_TOGGLE  = 301,
    ACT_AMBIENT_CYCLE  = 302,
    ACT_BRIGHT_CYCLE   = 303,
    ACT_TEMP_UNIT      = 304,
    ACT_PORT_MEMORY    = 305,
    ACT_DEV_TIMEOUT    = 306,
    ACT_SCR_TIMEOUT    = 307,

    ACT_GRAPH_IN       = 401,
    ACT_GRAPH_OUT      = 402,
    ACT_GRAPH_SOLAR    = 403,
    ACT_GRAPH_RESET    = 404,
    ACT_GRAPH_VIEW     = 91,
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

static uint8_t quant_w(uint16_t w, uint16_t max_w) {
    if (w >= max_w) return 250u;
    return (uint8_t)(((uint32_t)w * 250u) / (uint32_t)max_w);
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

/* Formatting helpers matching pebble_ble_anker */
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
    static const char *const k[] = { "Off", "Low", "Med", "High", "SOS" };
    return (v < 5u) ? k[v] : "Off";
}

static const char *bright_name(uint8_t v) {
    if (v <= 1u) return "Low";
    if (v == 2u) return "Med";
    return "High";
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

static int bus_invoke(anker_pui_t *p, const char *op, const char *params) {
    if (!p || !p->bus_call) return -1;
    char rep[128];
    return p->bus_call(op, params, rep, sizeof rep, p->ctx);
}

/* ---- Static Screen Schemas (kept ultra-compact so EVERY frame < 950 B!) ---- */

static const char K_SCHEMA_DASH[] =
    "{\"kind\":\"canvas\",\"title\":\"C1000\","
    "\"btn\":{\"up\":\"/anker/inverter\",\"sel\":\"/anker/menu\",\"dn\":\"/anker/usb\"},\"el\":["
    "{\"id\":0,\"type\":\"header\",\"bg\":204,\"fg\":255},"
    "{\"id\":1,\"type\":\"bar\",\"radial\":1,\"warn_lo\":15,\"warn_hi\":35},"
    "{\"id\":2,\"type\":\"card\",\"span\":\"half\",\"label\":\"IN\",\"fg\":204,\"bg\":193},"
    "{\"id\":3,\"type\":\"card\",\"span\":\"half\",\"label\":\"OUT\",\"fg\":252,\"bg\":193},"
    "{\"id\":4,\"type\":\"kv\",\"label\":\"Ports\",\"fg\":207},"
    "{\"id\":5,\"type\":\"kv\",\"label\":\"USB/Lim\",\"fg\":255},"
    "{\"id\":6,\"type\":\"footer\",\"fg\":234}]}";

static const char K_SCHEMA_MENU[] =
    "{\"kind\":\"menu\",\"title\":\"C1000 Menu\",\"rows\":["
    "{\"id\":0,\"t\":\"USB Ports (6)\",\"icon\":4,\"open\":\"/anker/usb\"},"
    "{\"id\":1,\"t\":\"Inverter & DC\",\"icon\":3,\"open\":\"/anker/inverter\"},"
    "{\"id\":2,\"t\":\"Charging\",\"icon\":1,\"open\":\"/anker/charging\"},"
    "{\"id\":3,\"t\":\"Power Graph\",\"icon\":10,\"open\":\"/anker/graph\"},"
    "{\"id\":4,\"t\":\"Display & Pwr\",\"icon\":15,\"open\":\"/anker/display\"},"
    "{\"id\":5,\"t\":\"System\",\"icon\":16,\"open\":\"/anker/system\"}]}";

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

static const char K_SCHEMA_GRAPH[] =
    "{\"kind\":\"canvas\",\"title\":\"C1000 Power\",\"el\":["
    "{\"id\":0,\"type\":\"header\",\"bg\":204},"
    "{\"id\":1,\"type\":\"text\",\"font\":\"md\",\"align\":\"c\"},"
    "{\"id\":2,\"type\":\"graph\",\"box\":{\"h_pct\":54},"
    "\"nav\":1,\"view\":32,\"mask\":7,\"dt\":1000,\"opt\":\"/anker/graph/opts\","
    "\"y_min\":\"0W\",\"y_max\":\"1800W\","
    "\"grid\":{\"c\":213,\"d\":[1,4]},"
    "\"series\":["
      "{\"st\":2,\"c\":204},"
      "{\"st\":3,\"d\":[4,2],\"fill\":1,\"c\":252,\"fc\":244},"
      "{\"st\":7,\"c\":207}"
    "],"
    "\"y_lines\":[{\"id\":0,\"y\":70,\"st\":3,\"d\":[4,3],\"c\":207,\"lbl\":\"LIM\"}]},"
    "{\"id\":3,\"type\":\"alert\",\"c\":240},"
    "{\"id\":4,\"type\":\"footer\",\"fg\":234,\"t\":\"SEL:Mode HOLD:Opts\"}]}";

static const char K_SCHEMA_GRAPH_OPTS[] =
    "{\"kind\":\"menu\",\"title\":\"Power Graph\",\"rows\":["
    "{\"id\":0,\"t\":\"Total Input W\",\"icon\":1,\"act\":401},"
    "{\"id\":1,\"t\":\"Total Output W\",\"icon\":3,\"act\":402},"
    "{\"id\":2,\"t\":\"Solar Input W\",\"icon\":5,\"act\":403},"
    "{\"id\":3,\"t\":\"AC Charge Limit\",\"icon\":22,\"act\":201},"
    "{\"id\":4,\"t\":\"Reset Live\",\"icon\":14,\"act\":404}]}";

/* Relocatable Home Deck Widget Schemas */
static const char K_WSCHEMA_SOC[] =
    "{\"el\":[{\"id\":0,\"type\":\"bar\",\"fg\":204}]}";

static const char K_WSCHEMA_POWER[] =
    "{\"el\":[{\"id\":0,\"type\":\"text\"},"
    "{\"id\":1,\"type\":\"graph\","
    "\"series\":[{\"st\":2,\"c\":204},{\"st\":3,\"d\":[3,2],\"fill\":1,\"c\":252,\"fc\":244}],"
    "\"y_lines\":[{\"id\":0,\"y\":70,\"st\":3,\"d\":[4,3],\"c\":207}]}]}";

static const char K_WSCHEMA_OUTPUTS[] =
    "{\"el\":[{\"id\":0,\"type\":\"text\"}]}";

/* ---- Dynamic Value Builders ---- */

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

static uint8_t hist_at_age(const anker_pui_t *p, uint8_t ch, uint16_t age) {
    if (p->hist_n == 0u) return 0u;
    if (age >= p->hist_n) age = (uint16_t)(p->hist_n - 1u);
    uint16_t idx = (uint16_t)((p->hist_head + ANKER_PUI_HIST_MAX - 1u - age) % ANKER_PUI_HIST_MAX);
    if (ch == 0u) return p->hist_in[idx];
    if (ch == 1u) return p->hist_out[idx];
    return p->hist_solar[idx];
}

static uint8_t hist_slice(const anker_pui_t *p, uint8_t ch, uint16_t end_age,
                          uint8_t stride, uint8_t max_pts, uint8_t *out) {
    if (p->hist_n == 0u || max_pts == 0u) return 0u;
    if (stride == 0u) stride = 1u;
    uint16_t avail = (p->hist_n > end_age) ? (uint16_t)(p->hist_n - end_age) : 0u;
    uint16_t n = avail / stride;
    if (n == 0u && avail > 0u) n = 1u;
    if (n > max_pts) n = max_pts;
    for (uint8_t i = 0; i < n; i++) {
        uint16_t base = (uint16_t)(end_age + (uint16_t)(n - 1u - i) * stride);
        uint32_t sum = 0u;
        uint8_t cnt = 0u;
        for (uint8_t k = 0; k < stride; k++) {
            uint16_t a = (uint16_t)(base + k);
            if (a < p->hist_n) { sum += hist_at_age(p, ch, a); cnt++; }
        }
        out[i] = cnt ? (uint8_t)(sum / cnt) : 0u;
    }
    return (uint8_t)n;
}

static void fmt_vals_graph(const anker_pui_t *p, char *out, size_t cap) {
    const anker_c1000_state_t *s = &p->st;
    uint8_t s0[24], s1[24], s2[24];
    uint8_t n0 = hist_slice(p, 0u, 0u, 1u, 24u, s0);
    uint8_t n1 = hist_slice(p, 1u, 0u, 1u, 24u, s1);
    uint8_t n2 = hist_slice(p, 2u, 0u, 1u, 24u, s2);
    char b0[36], b1[36], b2[36];
    b64_enc(s0, n0, b0, sizeof b0);
    b64_enc(s1, n1, b1, sizeof b1);
    b64_enc(s2, n2, b2, sizeof b2);
    uint8_t lim_y = quant_w(s->ac_charge_power_w, 1800u);
    bool alert = (s->fault_major || s->fault_minor || s->device_error_code || s->battery_pct <= 15u);
    const char *atxt = (s->fault_major || s->fault_minor || s->device_error_code) ? "FAULT" : "LOW BATT";
    uint8_t gm = p->graph_mask ? p->graph_mask : 0x07u;
    snprintf(out, cap,
        "{\"t\":[[0,\"C1000 POWER\",%u,\"%u%%\"],"
        "[1,\"IN %uW  OUT %uW\"]],"
        "\"gm\":%u,\"gage\":0,\"gstr\":1,\"gtot\":%u,"
        "\"g\":[[2,0,\"%s\",1],[2,1,\"%s\",1],[2,2,\"%s\",1]],"
        "\"y\":[[2,0,%u,3,207,\"LIM %uW\",0,[4,3]]],"
        "\"a\":[[3,%d,\"%s\",240]]}",
        (unsigned)(s->streaming ? COL_GREEN : COL_ORANGE), (unsigned)s->battery_pct,
        (unsigned)s->total_input_w, (unsigned)s->total_output_w,
        (unsigned)gm, (unsigned)p->hist_n,
        b0, b1, b2,
        (unsigned)lim_y, (unsigned)s->ac_charge_power_w,
        alert ? 1 : 0, atxt);
}

static void fmt_vals_graph_opts(const anker_pui_t *p, char *out, size_t cap) {
    const anker_c1000_state_t *s = &p->st;
    uint8_t m = p->graph_mask ? p->graph_mask : 0x07u;
    snprintf(out, cap,
        "{\"r\":["
        "[0,\"%uW\",\"%s\",%u],"
        "[1,\"%uW\",\"%s\",%u],"
        "[2,\"%uW\",\"%s\",%u],"
        "[3,\"Adjust limit\",\"%uW\",207],"
        "[4,\"Jump to live\",\"LIVE\",204]]}",
        (unsigned)s->total_input_w, (m & 1u) ? "ON" : "OFF", (unsigned)((m & 1u) ? COL_GREEN : COL_DKGRAY),
        (unsigned)s->total_output_w, (m & 2u) ? "ON" : "OFF", (unsigned)((m & 2u) ? COL_YELLOW : COL_DKGRAY),
        (unsigned)s->solar_input_w, (m & 4u) ? "ON" : "OFF", (unsigned)((m & 4u) ? COL_CYAN : COL_DKGRAY),
        (unsigned)s->ac_charge_power_w);
}

static void fmt_wvals_soc(const anker_c1000_state_t *s, char *out, size_t cap) {
    char rem[12];
    fmt_rem(s->remaining_tenths_h, rem, sizeof rem);
    snprintf(out, cap,
        "{\"b\":[[0,%u,%u,\"%u%% · %s %s\"]]}",
        (unsigned)s->battery_pct, (unsigned)soc_color(s),
        (unsigned)s->battery_pct, bms_short(s->bms_state_major), rem);
}

static void fmt_wvals_power(const anker_pui_t *p, char *out, size_t cap) {
    const anker_c1000_state_t *s = &p->st;
    uint8_t s0[12], s1[12];
    uint8_t wn0 = hist_slice(p, 0u, 0u, 1u, 12u, s0);
    uint8_t wn1 = hist_slice(p, 1u, 0u, 1u, 12u, s1);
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

/* ---- Public API ---- */

void anker_pui_init(anker_pui_t *p, anker_pui_bus_fn bus_call,
                    anker_pui_set_fn set_field, void *ctx) {
    if (!p) return;
    memset(p, 0, sizeof *p);
    p->bus_call = bus_call;
    p->set_field = set_field;
    p->ctx = ctx;
    snprintf(p->st.state_label, sizeof p->st.state_label, "IDLE");
    p->st.ac_charge_power_w = 500u;
    p->st.ac_frequency_hz = 60u;
    p->st.lcd_brightness = 2u;
    p->st.screen_enabled = true;
    p->st.screen_timeout_s = 60u;
    p->graph_mask = 0x07u;
}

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

    /* Seed 96 realistic rolling points for immediate zoom & pan visibility */
    p->hist_head = 0u;
    p->hist_n = 0u;
    for (uint8_t i = 0; i < 96u; i++) {
        uint16_t in_w  = (uint16_t)(300u + (i % 9u) * 28u);
        uint16_t out_w = (uint16_t)(120u + ((i * 3u) % 11u) * 20u);
        uint16_t sol_w = (uint16_t)(80u + (i % 7u) * 18u);
        p->hist_in[p->hist_head]    = quant_w(in_w, 1800u);
        p->hist_out[p->hist_head]   = quant_w(out_w, 1800u);
        p->hist_solar[p->hist_head] = quant_w(sol_w, 1800u);
        p->hist_head = (uint16_t)((p->hist_head + 1u) % ANKER_PUI_HIST_MAX);
        p->hist_n++;
    }
}

void anker_pui_record_sample(anker_pui_t *p) {
    if (!p) return;
    p->hist_in[p->hist_head]    = quant_w(p->st.total_input_w, 1800u);
    p->hist_out[p->hist_head]   = quant_w(p->st.total_output_w, 1800u);
    p->hist_solar[p->hist_head] = quant_w(p->st.solar_input_w, 1800u);
    p->hist_head = (uint16_t)((p->hist_head + 1u) % ANKER_PUI_HIST_MAX);
    if (p->hist_n < ANKER_PUI_HIST_MAX) p->hist_n++;
}

static int push_screen(anker_pui_t *p, const char *path, const char *schema, const char *vals) {
    static char req[1400];
    int n;
    if (schema) {
        n = snprintf(req, sizeof req, "{\"path\":\"%s\",\"s\":%s,\"v\":%s}", path, schema, vals);
    } else {
        n = snprintf(req, sizeof req, "{\"path\":\"%s\",\"v\":%s}", path, vals);
    }
    if (n <= 0 || (size_t)n >= sizeof req) return -1;
    return bus_invoke(p, "pui.screen", req);
}

static int push_widget(anker_pui_t *p, const char *wid, const char *title, const char *size,
                       uint32_t icon, const char *target, const char *schema, const char *vals) {
    static char req[900];
    int n;
    if (schema) {
        n = snprintf(req, sizeof req,
                     "{\"mod\":\"anker\",\"wid\":\"%s\",\"title\":\"%s\",\"size\":\"%s\","
                     "\"icon\":%lu,\"target\":\"%s\",\"s\":%s,\"v\":%s}",
                     wid, title, size, (unsigned long)icon, target, schema, vals);
    } else {
        n = snprintf(req, sizeof req,
                     "{\"mod\":\"anker\",\"wid\":\"%s\",\"v\":%s}", wid, vals);
    }
    if (n <= 0 || (size_t)n >= sizeof req) return -1;
    return bus_invoke(p, "pui.widget", req);
}

int anker_pui_mount_all(anker_pui_t *p) {
    if (!p || !p->bus_call) return -1;
    const anker_c1000_state_t *s = &p->st;

    char req[256];
    char badge[16];
    snprintf(badge, sizeof badge, "%u%%", (unsigned)s->battery_pct);
    snprintf(req, sizeof req,
             "{\"id\":\"anker\",\"title\":\"Anker C1000\",\"sub\":\"SOLIX Power Station\","
             "\"icon\":2,\"path\":\"/anker\",\"badge\":\"%s\",\"bc\":%u}",
             s->streaming ? badge : s->state_label,
             (unsigned)(s->streaming ? soc_color(s) : COL_ORANGE));
    if (bus_invoke(p, "pui.mount", req) < 0) return -1;

    static char vals[520];
    fmt_vals_dash(s, vals, sizeof vals);
    if (push_screen(p, "/anker", K_SCHEMA_DASH, vals) < 0) return -1;

    fmt_vals_menu(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/menu", K_SCHEMA_MENU, vals);

    fmt_vals_usb(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/usb", K_SCHEMA_USB, vals);

    fmt_vals_inverter(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/inverter", K_SCHEMA_INVERTER, vals);

    fmt_vals_charging(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/charging", K_SCHEMA_CHARGING, vals);

    fmt_vals_display(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/display", K_SCHEMA_DISPLAY, vals);

    fmt_vals_system(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/system", K_SCHEMA_SYSTEM, vals);

    fmt_vals_graph(p, vals, sizeof vals);
    (void)push_screen(p, "/anker/graph", K_SCHEMA_GRAPH, vals);

    fmt_vals_graph_opts(p, vals, sizeof vals);
    (void)push_screen(p, "/anker/graph/opts", K_SCHEMA_GRAPH_OPTS, vals);

    /* Relocatable Home Deck Widgets */
    fmt_wvals_soc(s, vals, sizeof vals);
    (void)push_widget(p, "soc", "C1000 Battery", "bar", 2u, "/anker", K_WSCHEMA_SOC, vals);

    fmt_wvals_power(p, vals, sizeof vals);
    (void)push_widget(p, "power", "C1000 Power", "graph", 10u, "/anker/graph", K_WSCHEMA_POWER, vals);

    fmt_wvals_outputs(s, vals, sizeof vals);
    (void)push_widget(p, "outputs", "C1000 Outputs", "compact", 3u, "/anker/inverter", K_WSCHEMA_OUTPUTS, vals);

    p->mounted = true;
    return 0;
}

void anker_pui_unmount(anker_pui_t *p) {
    if (!p || !p->mounted) return;
    (void)bus_invoke(p, "pui.unmount", "{\"id\":\"anker\"}");
    p->mounted = false;
}

int anker_pui_push_values(anker_pui_t *p) {
    if (!p || !p->mounted) return -1;
    const anker_c1000_state_t *s = &p->st;
    static char vals[520];

    fmt_vals_dash(s, vals, sizeof vals);
    if (push_screen(p, "/anker", NULL, vals) < 0) {
        p->mounted = false;
        return -1;
    }
    fmt_vals_menu(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/menu", NULL, vals);

    fmt_vals_usb(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/usb", NULL, vals);

    fmt_vals_inverter(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/inverter", NULL, vals);

    fmt_vals_charging(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/charging", NULL, vals);

    fmt_vals_display(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/display", NULL, vals);

    fmt_vals_system(s, vals, sizeof vals);
    (void)push_screen(p, "/anker/system", NULL, vals);

    fmt_vals_graph(p, vals, sizeof vals);
    (void)push_screen(p, "/anker/graph", NULL, vals);

    fmt_vals_graph_opts(p, vals, sizeof vals);
    (void)push_screen(p, "/anker/graph/opts", NULL, vals);

    fmt_wvals_soc(s, vals, sizeof vals);
    (void)push_widget(p, "soc", NULL, NULL, 0u, NULL, NULL, vals);

    fmt_wvals_power(p, vals, sizeof vals);
    (void)push_widget(p, "power", NULL, NULL, 0u, NULL, NULL, vals);

    fmt_wvals_outputs(s, vals, sizeof vals);
    (void)push_widget(p, "outputs", NULL, NULL, 0u, NULL, NULL, vals);

    return 0;
}

static int apply_setter(anker_pui_t *p, const char *field, int32_t value,
                        const char *toast_ok, char *reply, size_t cap) {
    char err[64] = {0};
    if (p->set_field) {
        int rc = p->set_field(field, value, err, sizeof err, p->ctx);
        if (rc < 0) {
            return snprintf(reply, cap, "{\"ok\":false,\"toast\":\"%s\"}",
                            err[0] ? err : "C1000 offline");
        }
    }
    (void)anker_pui_push_values(p);
    return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"%s\",\"vibe\":\"short\"}", toast_ok);
}

int anker_pui_handle_act(anker_pui_t *p, const char *params, char *reply, size_t cap) {
    if (!p || !params || !reply || cap < 64u) return -1;
    int32_t act_id = 0, val = 0;
    bool has_val = get_i32(params, "val", &val);
    bool ok_flag = false;
    bool has_ok = get_bool(params, "ok", &ok_flag);
    if (!get_i32(params, "id", &act_id)) {
        return snprintf(reply, cap, "{\"ok\":true}");
    }

    anker_c1000_state_t *s = &p->st;

    switch (act_id) {
    case ACT_AC_TOGGLE:
        if (s->ac_output_enabled && !has_ok && !has_val) {
            return snprintf(reply, cap,
                "{\"ok\":true,\"modal\":{\"kind\":\"confirm\",\"path\":\"/anker/inverter\","
                "\"act\":%d,\"title\":\"Turn AC OFF?\","
                "\"body\":\"Connected AC loads will lose power.\",\"bg\":%u}}",
                ACT_AC_TOGGLE, (unsigned)COL_DKRED);
        }
        {
            bool next = has_val ? (val != 0) : (has_ok ? false : !s->ac_output_enabled);
            s->ac_output_enabled = next;
            return apply_setter(p, "ac_output_enabled", next ? 1 : 0,
                                next ? "AC Inverter ON" : "AC Inverter OFF", reply, cap);
        }

    case ACT_SMART_AC:
        s->smart_ac_output = !s->smart_ac_output;
        return apply_setter(p, "smart_ac_output", s->smart_ac_output ? 1 : 0,
                            s->smart_ac_output ? "Smart AC ON" : "Smart AC OFF", reply, cap);

    case ACT_AC_TIMER:
        if (has_val) {
            if (val < 0) val = 0;
            if (val > 86400) val = 86400;
            s->ac_countdown_s = (uint32_t)val;
            char tb[16], msg[32];
            fmt_dur_s(s->ac_countdown_s, tb, sizeof tb);
            snprintf(msg, sizeof msg, "AC Timer: %s", tb);
            return apply_setter(p, "ac_countdown_s", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"/anker/inverter\","
            "\"act\":%d,\"title\":\"AC Shutoff Timer\",\"hint\":\"Off to 24 hr\","
            "\"mode\":\"timer\",\"fmt\":\"dur_s\",\"min\":0,\"max\":86400,\"val\":%lu}}",
            ACT_AC_TIMER, (unsigned long)s->ac_countdown_s);

    case ACT_DC_TOGGLE:
        s->car_output_enabled = !s->car_output_enabled;
        return apply_setter(p, "car_output_enabled", s->car_output_enabled ? 1 : 0,
                            s->car_output_enabled ? "DC Output ON" : "DC Output OFF", reply, cap);

    case ACT_CAR_SAVE:
        s->car_power_saving = !s->car_power_saving;
        return apply_setter(p, "car_power_saving", s->car_power_saving ? 1 : 0,
                            s->car_power_saving ? "Car Save ON" : "Car Save OFF", reply, cap);

    case ACT_DC_TIMER:
        if (has_val) {
            if (val < 0) val = 0;
            if (val > 86400) val = 86400;
            s->car_countdown_s = (uint32_t)val;
            char tb[16], msg[32];
            fmt_dur_s(s->car_countdown_s, tb, sizeof tb);
            snprintf(msg, sizeof msg, "DC Timer: %s", tb);
            return apply_setter(p, "car_countdown_s", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"/anker/inverter\","
            "\"act\":%d,\"title\":\"DC Shutoff Timer\",\"hint\":\"Off to 24 hr\","
            "\"mode\":\"timer\",\"fmt\":\"dur_s\",\"min\":0,\"max\":86400,\"val\":%lu}}",
            ACT_DC_TIMER, (unsigned long)s->car_countdown_s);

    case ACT_AC_LIMIT:
        if (has_val) {
            if (val < 100) val = 100;
            if (val > 1300) val = 1300;
            s->ac_charge_power_w = (uint16_t)val;
            char msg[32];
            snprintf(msg, sizeof msg, "AC Limit: %ldW", (long)val);
            return apply_setter(p, "ac_charge_power_w", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"/anker/charging\","
            "\"act\":%d,\"title\":\"AC Charge Limit\",\"hint\":\"100 - 1300 W (50W)\","
            "\"mode\":\"linear\",\"min\":100,\"max\":1300,\"step\":50,\"val\":%u,\"unit\":\"W\"}}",
            ACT_AC_LIMIT, (unsigned)s->ac_charge_power_w);

    case ACT_ULTRA_FAST:
        s->ultra_fast_charging = !s->ultra_fast_charging;
        return apply_setter(p, "ultra_fast_charging", s->ultra_fast_charging ? 1 : 0,
                            s->ultra_fast_charging ? "Ultra-Fast ON" : "Ultra-Fast OFF", reply, cap);

    case ACT_SCREEN_TOGGLE:
        s->screen_enabled = !s->screen_enabled;
        return apply_setter(p, "screen_enabled", s->screen_enabled ? 1 : 0,
                            s->screen_enabled ? "Screen ON" : "Screen OFF", reply, cap);

    case ACT_AMBIENT_CYCLE:
        s->ambient_light = (uint8_t)((s->ambient_light + 1u) % 5u);
        {
            char msg[32];
            snprintf(msg, sizeof msg, "Light: %s", ambient_name(s->ambient_light));
            return apply_setter(p, "ambient_light", (int32_t)s->ambient_light, msg, reply, cap);
        }

    case ACT_BRIGHT_CYCLE:
        s->lcd_brightness = (uint8_t)((s->lcd_brightness % 3u) + 1u);
        {
            char msg[32];
            snprintf(msg, sizeof msg, "Bright: %s", bright_name(s->lcd_brightness));
            return apply_setter(p, "lcd_brightness", (int32_t)s->lcd_brightness, msg, reply, cap);
        }

    case ACT_TEMP_UNIT:
        s->temp_unit = s->temp_unit ? 0u : 1u;
        return apply_setter(p, "temp_unit", (int32_t)s->temp_unit,
                            s->temp_unit ? "Temp: F" : "Temp: C", reply, cap);

    case ACT_PORT_MEMORY:
        s->output_port_memory = !s->output_port_memory;
        return apply_setter(p, "output_port_memory", s->output_port_memory ? 1 : 0,
                            s->output_port_memory ? "Port Mem ON" : "Port Mem OFF", reply, cap);

    case ACT_DEV_TIMEOUT:
        if (has_val) {
            s->device_timeout_min = (uint16_t)(val < 0 ? 0 : val);
            char tb[16], msg[32];
            fmt_dur_min(s->device_timeout_min, tb, sizeof tb);
            snprintf(msg, sizeof msg, "Auto-Off: %s", tb);
            return apply_setter(p, "device_timeout_min", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"/anker/display\","
            "\"act\":%d,\"title\":\"Device Auto-Off\",\"hint\":\"Idle power off\","
            "\"mode\":\"presets\",\"fmt\":\"dur_min\",\"presets\":[0,30,60,120,240,360,720,1440],\"val\":%u}}",
            ACT_DEV_TIMEOUT, (unsigned)s->device_timeout_min);

    case ACT_SCR_TIMEOUT:
        if (has_val) {
            s->screen_timeout_s = (uint16_t)(val < 20 ? 20 : val);
            char tb[16], msg[32];
            fmt_dur_s(s->screen_timeout_s, tb, sizeof tb);
            snprintf(msg, sizeof msg, "Screen: %s", tb);
            return apply_setter(p, "screen_timeout_s", val, msg, reply, cap);
        }
        return snprintf(reply, cap,
            "{\"ok\":true,\"modal\":{\"kind\":\"adjust\",\"path\":\"/anker/display\","
            "\"act\":%d,\"title\":\"Screen Timeout\",\"hint\":\"LCD auto-off\","
            "\"mode\":\"presets\",\"fmt\":\"dur_s\",\"presets\":[20,30,60,300,1800],\"val\":%u}}",
            ACT_SCR_TIMEOUT, (unsigned)s->screen_timeout_s);

    case ACT_GRAPH_IN:
    case ACT_GRAPH_OUT:
    case ACT_GRAPH_SOLAR: {
        static const char *const k_n[3] = { "Input W", "Output W", "Solar W" };
        uint8_t bit = (uint8_t)(act_id - ACT_GRAPH_IN);
        uint8_t nm = (uint8_t)(p->graph_mask ^ (1u << bit));
        if (nm == 0u) nm = (uint8_t)(1u << bit);
        p->graph_mask = nm;
        (void)anker_pui_push_values(p);
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"%s %s\",\"vibe\":\"short\"}",
                        k_n[bit], (p->graph_mask & (1u << bit)) ? "ON" : "OFF");
    }

    case ACT_GRAPH_RESET:
        (void)anker_pui_push_values(p);
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Live view\",\"vibe\":\"short\"}");

    case ACT_GRAPH_VIEW:
        if (has_val) {
            uint16_t req_end = (uint16_t)((uint32_t)val & 0x3FFFu);
            uint8_t  scode   = (uint8_t)(((uint32_t)val >> 14) & 3u);
            uint8_t  dir     = (uint8_t)(((uint32_t)val >> 16) & 3u);
            bool     holding = ((((uint32_t)val >> 18) & 1u) != 0u);
            static const uint8_t k_str[4] = { 1u, 2u, 4u, 8u };
            uint8_t stride = k_str[scode];
            if (holding && dir == 1u) req_end = (uint16_t)(req_end + 12u * stride);
            else if (holding && dir == 2u) {
                uint16_t bias = (uint16_t)(12u * stride);
                req_end = (req_end > bias) ? (uint16_t)(req_end - bias) : 0u;
            }
            uint16_t max_end = (p->hist_n > (uint16_t)(8u * stride))
                             ? (uint16_t)(p->hist_n - (uint16_t)(8u * stride)) : 0u;
            if (req_end > max_end) req_end = max_end;
            uint8_t s0[48], s1[48], s2[48];
            uint8_t n0 = hist_slice(p, 0u, req_end, stride, 48u, s0);
            uint8_t n1 = hist_slice(p, 1u, req_end, stride, 48u, s1);
            uint8_t n2 = hist_slice(p, 2u, req_end, stride, 48u, s2);
            char b0[72], b1[72], b2[72];
            b64_enc(s0, n0, b0, sizeof b0);
            b64_enc(s1, n1, b1, sizeof b1);
            b64_enc(s2, n2, b2, sizeof b2);
            return snprintf(reply, cap,
                "{\"ok\":true,\"patch\":{\"p\":\"/anker/graph\",\"gm\":%u,\"gage\":%u,"
                "\"gstr\":%u,\"gtot\":%u,\"g\":[[2,0,\"%s\",1],[2,1,\"%s\",1],[2,2,\"%s\",1]]}}",
                (unsigned)p->graph_mask, (unsigned)req_end, (unsigned)stride,
                (unsigned)p->hist_n, b0, b1, b2);
        }
        return snprintf(reply, cap, "{\"ok\":true}");

    default:
        return snprintf(reply, cap, "{\"ok\":true}");
    }
}

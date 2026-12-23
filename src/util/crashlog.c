/* See crashlog.h. */
#include "util/crashlog.h"

#if CONFIG_SD_CRASHLOG || defined(CRASHLOG_HOST_TEST)

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef CRASHLOG_HOST_TEST
#include <malloc.h>
#include <unistd.h>
#include "api/api.h"
#include "config/config.h"
#include "hardware/exception.h"
#include "launch.h"
#include "lwip/memp.h"
#include "lwip/stats.h"
#include "net/cyw43_diag.h"
#include "net/cyw43_wait.h"
#include "net/eth_w5500.h"
#include "net/sntp_time.h"
#include "net/wg.h"
#include "pico/time.h"
#include "sd/sd_worker.h"
#include "util/crumb.h"
#include "util/stackmark.h"
#if CONFIG_NET_WIFI
#include "net/wifi.h"
#endif
#if CONFIG_BT_LE
#include "bt/le/central.h"
#endif
#if CONFIG_USBH
#include "usb/usbh_core.h"
#include "usb/usbh_backend.h"
#endif
#endif

#define CRASHLOG_CFG_PATH "cfg/crashlog.json"

static const char *const s_cat_names[CRASHLOG_CAT_COUNT] = {
    "fault", "wifi", "radio", "wg", "eth", "bt", "usb"
};

/* Static state (~1.5 KB total: 6 x 232 B queue + ~140 B control/stats). */
static crashlog_cfg_t   s_cfg = {
    .enabled     = true,
    .cat         = { true, true, true, true, true, false, true },
    .max_per_cat = CRASHLOG_DEF_MAX_PER_CAT,
    .cooldown_s  = CRASHLOG_DEF_COOLDOWN_S,
};
static crashlog_rec_t   s_queue[CRASHLOG_QUEUE_LEN];
static uint8_t          s_q_head;
static uint8_t          s_q_tail;
static uint8_t          s_q_count;
static crashlog_stats_t s_stats;
static uint32_t         s_last_ms[CRASHLOG_CAT_COUNT];
static bool             s_has_last[CRASHLOG_CAT_COUNT];
static uint16_t         s_suppressed[CRASHLOG_CAT_COUNT];
static bool             s_cfg_dirty;
static uint8_t          s_clear_mask;
static bool             s_clearing;
#ifndef CRASHLOG_HOST_TEST
static uint32_t         s_prev_wait_overruns;
#else
static bool             s_test_usb_valid;
static crashlog_rec_t   s_test_usb_rec;
#endif

const char *crashlog_cat_name(crashlog_cat_t cat) {
    if ((unsigned)cat >= CRASHLOG_CAT_COUNT) { return "unknown"; }
    return s_cat_names[cat];
}

int crashlog_cat_from_name(const char *name) {
    if (!name) { return -1; }
    for (int i = 0; i < CRASHLOG_CAT_COUNT; i++) {
        if (strcmp(name, s_cat_names[i]) == 0) { return i; }
    }
    return -1;
}

void crashlog_cfg_defaults(crashlog_cfg_t *cfg) {
    if (!cfg) { return; }
    memset(cfg, 0, sizeof *cfg);
    cfg->enabled = true;
    cfg->cat[CRASHLOG_CAT_FAULT] = true;
    cfg->cat[CRASHLOG_CAT_WIFI]  = true;
    cfg->cat[CRASHLOG_CAT_RADIO] = true;
    cfg->cat[CRASHLOG_CAT_WG]    = true;
    cfg->cat[CRASHLOG_CAT_ETH]   = true;
    cfg->cat[CRASHLOG_CAT_BT]    = false;
    cfg->cat[CRASHLOG_CAT_USB]   = true;
    cfg->max_per_cat = CRASHLOG_DEF_MAX_PER_CAT;
    cfg->cooldown_s  = CRASHLOG_DEF_COOLDOWN_S;
}

/* ---- minimal strict JSON parser for crashlog_cfg_t ---------------------- */

static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; }
    return p;
}

static bool parse_jstr(const char **pp, char *out, size_t cap) {
    const char *p = skip_ws(*pp);
    if (*p != '"') { return false; }
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\') {
            if (!p[1]) { return false; }
            p++;
        }
        if (n + 1 < cap) { out[n++] = *p; }
        p++;
    }
    if (*p != '"') { return false; }
    out[n] = 0;
    *pp = p + 1;
    return true;
}

static bool parse_jbool(const char **pp, bool *out) {
    const char *p = skip_ws(*pp);
    if (strncmp(p, "true", 4) == 0 && !isalnum((unsigned char)p[4]) && p[4] != '_') {
        *out = true;
        *pp = p + 4;
        return true;
    }
    if (strncmp(p, "false", 5) == 0 && !isalnum((unsigned char)p[5]) && p[5] != '_') {
        *out = false;
        *pp = p + 5;
        return true;
    }
    return false;
}

static bool parse_jint(const char **pp, long *out) {
    const char *p = skip_ws(*pp);
    if (*p != '-' && (*p < '0' || *p > '9')) { return false; }
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p || *end == '.' || *end == 'e' || *end == 'E') { return false; }
    *out = v;
    *pp = end;
    return true;
}

static bool skip_jval(const char **pp, int depth) {
    if (depth > 8) { return false; }
    const char *p = skip_ws(*pp);
    if (*p == '"') {
        char tmp[4];
        return parse_jstr(pp, tmp, sizeof tmp);
    }
    if (*p == '{' || *p == '[') {
        char close = (*p == '{') ? '}' : ']';
        p = skip_ws(p + 1);
        if (*p == close) { *pp = p + 1; return true; }
        for (;;) {
            if (close == '}') {
                char k[4];
                if (!parse_jstr(&p, k, sizeof k)) { return false; }
                p = skip_ws(p);
                if (*p != ':') { return false; }
                p++;
            }
            if (!skip_jval(&p, depth + 1)) { return false; }
            p = skip_ws(p);
            if (*p == ',') { p++; continue; }
            if (*p == close) { *pp = p + 1; return true; }
            return false;
        }
    }
    if (strncmp(p, "true", 4) == 0)  { *pp = p + 4; return true; }
    if (strncmp(p, "false", 5) == 0) { *pp = p + 5; return true; }
    if (strncmp(p, "null", 4) == 0)  { *pp = p + 4; return true; }
    char *end = NULL;
    (void)strtod(p, &end);
    if (end == p) { return false; }
    *pp = end;
    return true;
}

static bool parse_categories_obj(const char **pp, crashlog_cfg_t *cfg, const char **why) {
    const char *p = skip_ws(*pp);
    if (*p != '{') {
        if (why) { *why = "categories must be an object"; }
        return false;
    }
    p = skip_ws(p + 1);
    if (*p == '}') { *pp = p + 1; return true; }
    for (;;) {
        char k[24];
        if (!parse_jstr(&p, k, sizeof k)) {
            if (why) { *why = "malformed categories key"; }
            return false;
        }
        p = skip_ws(p);
        if (*p != ':') {
            if (why) { *why = "expected ':' in categories"; }
            return false;
        }
        p++;
        int idx = crashlog_cat_from_name(k);
        if (idx < 0) {
            if (why) { *why = "unknown category"; }
            return false;
        }
        bool bv = false;
        if (!parse_jbool(&p, &bv)) {
            if (why) { *why = "category value must be boolean"; }
            return false;
        }
        cfg->cat[idx] = bv;
        p = skip_ws(p);
        if (*p == ',') { p++; continue; }
        if (*p == '}') { *pp = p + 1; return true; }
        if (why) { *why = "malformed categories object"; }
        return false;
    }
}

bool crashlog_cfg_parse(const char *json, crashlog_cfg_t *cfg, const char **why) {
    if (!json || !cfg) {
        if (why) { *why = "missing config"; }
        return false;
    }
    crashlog_cfg_t tmp = *cfg;
    const char *p = skip_ws(json);
    if (*p != '{') {
        if (why) { *why = "expected JSON object"; }
        return false;
    }
    p = skip_ws(p + 1);
    if (*p == '}') { *cfg = tmp; return true; }
    for (;;) {
        char key[32];
        if (!parse_jstr(&p, key, sizeof key)) {
            if (why) { *why = "malformed key"; }
            return false;
        }
        p = skip_ws(p);
        if (*p != ':') {
            if (why) { *why = "expected ':'"; }
            return false;
        }
        p++;
        if (strcmp(key, "enabled") == 0) {
            if (!parse_jbool(&p, &tmp.enabled)) {
                if (why) { *why = "enabled must be boolean"; }
                return false;
            }
        } else if (strcmp(key, "max_per_cat") == 0) {
            long v = 0;
            if (!parse_jint(&p, &v) || v < CRASHLOG_MIN_MAX_PER_CAT || v > CRASHLOG_MAX_MAX_PER_CAT) {
                if (why) { *why = "max_per_cat must be 5..500"; }
                return false;
            }
            tmp.max_per_cat = (uint16_t)v;
        } else if (strcmp(key, "cooldown_s") == 0) {
            long v = 0;
            if (!parse_jint(&p, &v) || v < 0 || v > CRASHLOG_MAX_COOLDOWN_S) {
                if (why) { *why = "cooldown_s must be 0..3600"; }
                return false;
            }
            tmp.cooldown_s = (uint16_t)v;
        } else if (strcmp(key, "categories") == 0) {
            if (!parse_categories_obj(&p, &tmp, why)) { return false; }
        } else {
            if (!skip_jval(&p, 0)) {
                if (why) { *why = "malformed JSON value"; }
                return false;
            }
        }
        p = skip_ws(p);
        if (*p == ',') { p++; continue; }
        if (*p == '}') {
            *cfg = tmp;
            return true;
        }
        if (why) { *why = "expected ',' or '}'"; }
        return false;
    }
}

size_t crashlog_cfg_json(const crashlog_cfg_t *cfg, char *dst, size_t cap) {
    if (!cfg || !dst || !cap) { return 0; }
    int n = snprintf(dst, cap,
        "{\"enabled\":%s,\"categories\":{\"fault\":%s,\"wifi\":%s,\"radio\":%s,"
        "\"wg\":%s,\"eth\":%s,\"bt\":%s,\"usb\":%s},\"max_per_cat\":%u,\"cooldown_s\":%u}",
        cfg->enabled ? "true" : "false",
        cfg->cat[CRASHLOG_CAT_FAULT] ? "true" : "false",
        cfg->cat[CRASHLOG_CAT_WIFI]  ? "true" : "false",
        cfg->cat[CRASHLOG_CAT_RADIO] ? "true" : "false",
        cfg->cat[CRASHLOG_CAT_WG]    ? "true" : "false",
        cfg->cat[CRASHLOG_CAT_ETH]   ? "true" : "false",
        cfg->cat[CRASHLOG_CAT_BT]    ? "true" : "false",
        cfg->cat[CRASHLOG_CAT_USB]   ? "true" : "false",
        (unsigned)cfg->max_per_cat,
        (unsigned)cfg->cooldown_s);
    if (n < 0) { return 0; }
    return (size_t)n < cap ? (size_t)n : cap - 1;
}

size_t crashlog_usb_snap_json(const crashlog_rec_t *r, char *dst, size_t cap) {
    if (!r || !dst || !cap || !(r->flags & CRASHLOG_FLAG_USB)) { return 0; }
    int n = snprintf(dst, cap,
        "{\"mounts\":%u,\"umounts\":%u,\"timeouts\":%u,"
        "\"aborts\":%u,\"stalls\":%u,\"dead_cutoffs\":%u,\"resets\":%u,"
        "\"vbus_cycles\":%u,\"event_drops\":%u,\"sof_max_gap_us\":%lu,"
        "\"last_err_code\":%d,\"last_err_ep\":%u}",
        (unsigned)r->u.usb.mounts,
        (unsigned)r->u.usb.umounts,
        (unsigned)r->u.usb.timeouts,
        (unsigned)r->u.usb.aborts,
        (unsigned)r->u.usb.stalls,
        (unsigned)r->u.usb.dead_cutoffs,
        (unsigned)r->u.usb.resets,
        (unsigned)r->u.usb.vbus_cycles,
        (unsigned)r->u.usb.event_drops,
        (unsigned long)r->u.usb.sof_max_gap_us,
        (int)r->u.usb.last_err_code,
        (unsigned)r->u.usb.last_err_ep);
    if (n < 0) { return 0; }
    return (size_t)n < cap ? (size_t)n : cap - 1;
}

/* ---- UTC conversion & filename formatting ------------------------------- */

void crashlog_unix_to_utc(int64_t unix_sec, int *year, int *mon, int *day,
                          int *hour, int *min, int *sec) {
    int64_t days = unix_sec / 86400;
    int64_t rem  = unix_sec % 86400;
    if (rem < 0) { rem += 86400; days -= 1; }
    int h = (int)(rem / 3600);
    int mi = (int)((rem % 3600) / 60);
    int s = (int)(rem % 60);

    /* Howard Hinnant's civil_from_days (proleptic Gregorian, exact). */
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int y = (int)yoe + (int)(era * 400);
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    int d = (int)(doy - (153u * mp + 2u) / 5u + 1u);
    int m = (int)(mp + (mp < 10u ? 3u : -9u));
    if (m <= 2) { y++; }

    if (year) { *year = y; }
    if (mon)  { *mon  = m; }
    if (day)  { *day  = d; }
    if (hour) { *hour = h; }
    if (min)  { *min  = mi; }
    if (sec)  { *sec  = s; }
}

size_t crashlog_format_filename(int64_t unix_sec, uint32_t seq, uint8_t collision,
                                char *dst, size_t cap) {
    if (!dst || !cap) { return 0; }
    int n;
    if (unix_sec > 0) {
        int y, mo, d, h, mi, s;
        crashlog_unix_to_utc(unix_sec, &y, &mo, &d, &h, &mi, &s);
        if (collision == 0) {
            n = snprintf(dst, cap, "%04d%02d%02d-%02d%02d%02d.json", y, mo, d, h, mi, s);
        } else {
            n = snprintf(dst, cap, "%04d%02d%02d-%02d%02d%02d-%02u.json",
                         y, mo, d, h, mi, s, (unsigned)collision);
        }
    } else {
        uint32_t s = seq ? seq : 1u;
        if (collision == 0) {
            n = snprintf(dst, cap, "%06lu.json", (unsigned long)s);
        } else {
            n = snprintf(dst, cap, "%06lu-%02u.json", (unsigned long)s, (unsigned)collision);
        }
    }
    if (n < 0) { return 0; }
    return (size_t)n < cap ? (size_t)n : cap - 1;
}

/* ---- snapshot population (firmware) ------------------------------------- */

#ifndef CRASHLOG_HOST_TEST
static uint32_t get_c_heap_free(void) {
    extern char __StackLimit;
    char *brk = (char *)sbrk(0);
    size_t top = (brk != (char *)-1 && brk < &__StackLimit) ? (size_t)(&__StackLimit - brk) : 0;
    struct mallinfo mi = mallinfo();
    return (uint32_t)(top + (size_t)mi.fordblks);
}

static void capture_snapshots(crashlog_rec_t *r, const uint8_t *bt_peer,
                              uint8_t hci_reason, uint8_t bt_stage) {
    r->c_heap_free = get_c_heap_free();
    r->stack_max   = stackmark_max_used();

#if MEMP_STATS
    const struct stats_mem *m = lwip_stats.memp[MEMP_PBUF_POOL];
    if (m) {
        r->pbuf_used  = (uint16_t)m->used;
        r->pbuf_avail = (uint16_t)m->avail;
        r->pbuf_err   = (uint32_t)m->err;
    }
#endif

    r->radio_wait_max_us     = cyw43_wait_max_us();
    r->radio_wait_max_at_ms  = cyw43_wait_max_at_ms();
    r->radio_wait_total_ms   = (uint32_t)(cyw43_wait_total_us() / 1000u);
    r->radio_wait_usb_max_us = cyw43_wait_usb_max_us();

    wg_diag_t wgd;
    wg_diag_snap(&wgd);
    r->boot_count = wgd.boot_count;

#if CONFIG_NET_WIFI
    {
        wifi_diag_t wd;
        wifi_diag_snap(&wd);
        r->flags |= CRASHLOG_FLAG_WIFI;
        r->wifi_mode = wd.mode;
        r->wifi_flags = (uint8_t)(
            (wd.driver_up ? 1u : 0u) |
            (wd.ap_up ? 2u : 0u) |
            (wd.scanning ? 4u : 0u) |
            (wd.link_up ? 8u : 0u) |
            (wd.deferred_for_bt ? 16u : 0u));
        r->wifi_dhcp       = wd.dhcp_state;
        r->wifi_join_state = wd.radio_join_state;
        r->wifi_ip4        = wd.ip4;
        r->wifi_fw_rejoins = (uint16_t)(wd.fw_rejoins > 0xFFFFu ? 0xFFFFu : wd.fw_rejoins);
        r->wifi_win_count  = (uint16_t)(wd.win_count > 0xFFFFu ? 0xFFFFu : wd.win_count);
        snprintf(r->wifi_ssid, sizeof r->wifi_ssid, "%s", wd.ssid);
        if (r->cat == CRASHLOG_CAT_WIFI) {
            r->u.wifi.last_join_ms = wd.last_join_ms;
            r->u.wifi.live_ok      = wd.live_joins_ok;
            r->u.wifi.live_fail    = wd.live_joins_fail;
            snprintf(r->u.wifi.last_err, sizeof r->u.wifi.last_err, "%s", wd.last_error);
        }
    }
#endif

#if CONFIG_BT_LE
    {
        le_link_snap_t sn[CRASHLOG_BT_SNAP_MAX];
        bool scanning = false;
        int total = le_diag_snap(sn, CRASHLOG_BT_SNAP_MAX, &scanning);
        r->flags |= CRASHLOG_FLAG_BT;
        r->bt_meta = (uint8_t)((scanning ? 0x80u : 0u) | ((unsigned)total & 0x0Fu));
        int show = total < CRASHLOG_BT_SNAP_MAX ? total : CRASHLOG_BT_SNAP_MAX;
        for (int i = 0; i < show; i++) {
            r->bt_links[i].valid = 1;
            r->bt_links[i].role  = sn[i].role;
            r->bt_links[i].mtu   = sn[i].mtu;
            memcpy(r->bt_links[i].addr, sn[i].addr, 6);
        }
    }
#endif

    switch (r->cat) {
    case CRASHLOG_CAT_FAULT:
        r->flags |= CRASHLOG_FLAG_FAULT;
        r->u.fault.last_crumb    = crumb_last;
        r->u.fault.last_fault_pc = crumb_last_fault_pc;
        r->u.fault.wd_reboot     = boot_after_watchdog ? 1u : 0u;
        r->u.fault.safe_mode     = launch_safe_mode() ? 1u : 0u;
        r->u.fault.prev_valid    = crumb_prev_valid() ? 1u : 0u;
        r->u.fault.prev_fault    = crumb_prev_was_fault() ? 1u : 0u;
        break;
    case CRASHLOG_CAT_RADIO: {
        cyw43_diag_snap_t cd;
        cyw43_diag_snap(&cd);
        r->flags |= CRASHLOG_FLAG_RADIO;
        r->u.radio.ioctl_errs     = cd.ioctl_errs;
        r->u.radio.ioctl_timeouts = cd.ioctl_timeouts;
        r->u.radio.ioctl_slow     = cd.ioctl_slow;
        r->u.radio.last_cmd       = cd.last_cmd;
        r->u.radio.last_us        = cd.last_us;
        r->u.radio.last_rc        = cd.last_rc;
        break;
    }
    case CRASHLOG_CAT_WG:
        r->flags |= CRASHLOG_FLAG_WG;
        r->u.wg.handshakes     = wgd.handshakes;
        r->u.wg.tx_bytes       = wgd.tx_bytes;
        r->u.wg.rx_bytes       = wgd.rx_bytes;
        r->u.wg.last_rx_age_ms = wgd.last_rx_age_ms;
        r->u.wg.endpoint_ip4   = wgd.endpoint_ip4;
        r->u.wg.endpoint_port  = wgd.endpoint_port;
        r->u.wg.wg_flags       = (uint8_t)(
            (wgd.configured ? 1u : 0u) |
            (wgd.connected ? 2u : 0u) |
            (wgd.confirmed ? 4u : 0u));
        r->u.wg.uplink[0]      = wgd.uplink[0];
        break;
    case CRASHLOG_CAT_ETH: {
        eth_diag_t ed;
        eth_diag_snap(&ed);
        r->flags |= CRASHLOG_FLAG_ETH;
        r->u.eth.ip4         = ed.ip4;
        r->u.eth.tx_timeouts = ed.tx_timeouts;
        r->u.eth.resyncs     = ed.resyncs;
        r->u.eth.tx_dropped  = ed.tx_dropped;
        r->u.eth.txq_full    = (uint16_t)(ed.txq_full > 0xFFFFu ? 0xFFFFu : ed.txq_full);
        r->u.eth.rx_nomem    = (uint16_t)(ed.rx_nomem > 0xFFFFu ? 0xFFFFu : ed.rx_nomem);
        r->u.eth.eth_flags   = (uint8_t)(
            (ed.present ? 1u : 0u) |
            (ed.link_up ? 2u : 0u) |
            (ed.full_duplex ? 4u : 0u) |
            (ed.speed >= 100 ? 8u : 0u));
        r->u.eth.dhcp_state  = ed.dhcp_state;
        break;
    }
    case CRASHLOG_CAT_BT:
        if (bt_peer) { memcpy(r->u.bt.peer_addr, bt_peer, 6); }
        r->u.bt.hci_reason = hci_reason;
        r->u.bt.stage      = bt_stage;
#if CONFIG_BT_LE
        r->u.bt.mtu        = bt_peer ? le_mtu(bt_peer) : 0;
        r->u.bt.link_count = (uint16_t)le_link_count();
#endif
        break;
    case CRASHLOG_CAT_USB:
#if CONFIG_USBH
    {
        usbh_core_stats_t us;
        usbh_core_stats(&us);
        uint32_t sof_frames = 0, sof_max_gap = 0;
        usbh_backend_sof_stats(&sof_frames, &sof_max_gap);
        r->flags |= CRASHLOG_FLAG_USB;
        r->u.usb.sof_max_gap_us = sof_max_gap;
        r->u.usb.mounts         = (uint16_t)(us.mounts > 0xFFFFu ? 0xFFFFu : us.mounts);
        r->u.usb.umounts        = (uint16_t)(us.umounts > 0xFFFFu ? 0xFFFFu : us.umounts);
        r->u.usb.timeouts       = (uint16_t)(us.timeouts > 0xFFFFu ? 0xFFFFu : us.timeouts);
        r->u.usb.aborts         = (uint16_t)(us.aborts > 0xFFFFu ? 0xFFFFu : us.aborts);
        r->u.usb.stalls         = (uint16_t)(us.stalls > 0xFFFFu ? 0xFFFFu : us.stalls);
        r->u.usb.dead_cutoffs   = (uint16_t)(us.dead_cutoffs > 0xFFFFu ? 0xFFFFu : us.dead_cutoffs);
        r->u.usb.resets         = (uint16_t)(us.resets > 0xFFFFu ? 0xFFFFu : us.resets);
        r->u.usb.vbus_cycles    = (uint16_t)(us.vbus_cycles > 0xFFFFu ? 0xFFFFu : us.vbus_cycles);
        r->u.usb.event_drops    = (uint16_t)(us.event_drops > 0xFFFFu ? 0xFFFFu : us.event_drops);
        r->u.usb.last_err_code  = us.last_err_code;
        r->u.usb.last_err_ep    = us.last_err_ep;
    }
#endif
        break;
    default:
        break;
    }
}
#endif

/* ---- queue & cooldown core ---------------------------------------------- */

bool crashlog_record_at(crashlog_cat_t cat, const char *reason, const char *detail,
                        uint32_t now_ms, int64_t unix_sec, bool bypass_cooldown,
                        const uint8_t *bt_peer, uint8_t hci_reason, uint8_t bt_stage) {
    if ((unsigned)cat >= CRASHLOG_CAT_COUNT) { return false; }

    if (!bypass_cooldown) {
        if (!s_cfg.enabled || !s_cfg.cat[cat]) { return false; }
        if (cat != CRASHLOG_CAT_FAULT && s_cfg.cooldown_s > 0 && s_has_last[cat]) {
            uint32_t elapsed = now_ms - s_last_ms[cat];
            if (elapsed < (uint32_t)s_cfg.cooldown_s * 1000u) {
                if (s_suppressed[cat] < UINT16_MAX) { s_suppressed[cat]++; }
                s_stats.suppressed++;
                return false;
            }
        }
    }

    if (s_q_count >= CRASHLOG_QUEUE_LEN) {
        s_stats.dropped++;
        return false;
    }

    crashlog_rec_t *r = &s_queue[s_q_tail];
    memset(r, 0, sizeof *r);
    r->cat = (uint8_t)cat;
    r->flags = (uint16_t)((bypass_cooldown ? CRASHLOG_FLAG_TEST : 0u) |
                          (unix_sec > 0 ? CRASHLOG_FLAG_UNIX_VALID : 0u));
    r->suppressed_since_last = s_suppressed[cat];
    r->uptime_ms = now_ms;
    r->unix_sec  = unix_sec > 0 ? unix_sec : 0;
    snprintf(r->reason, sizeof r->reason, "%s", reason ? reason : "event");
    snprintf(r->detail, sizeof r->detail, "%s", detail ? detail : "");

#ifndef CRASHLOG_HOST_TEST
    capture_snapshots(r, bt_peer, hci_reason, bt_stage);
#else
    if (cat == CRASHLOG_CAT_BT) {
        if (bt_peer) { memcpy(r->u.bt.peer_addr, bt_peer, 6); }
        r->u.bt.hci_reason = hci_reason;
        r->u.bt.stage      = bt_stage;
    } else if (cat == CRASHLOG_CAT_USB && s_test_usb_valid) {
        r->flags |= CRASHLOG_FLAG_USB;
        r->u.usb = s_test_usb_rec.u.usb;
    }
#endif

    s_suppressed[cat] = 0;
    if (!bypass_cooldown) {
        s_last_ms[cat]  = now_ms;
        s_has_last[cat] = true;
    }

    s_q_tail = (uint8_t)((s_q_tail + 1u) % CRASHLOG_QUEUE_LEN);
    s_q_count++;
    s_stats.queued++;
#ifndef CRASHLOG_HOST_TEST
    sdw_kick();
#endif
    return true;
}

#ifndef CRASHLOG_HOST_TEST

void crashlog_init(void) {
    crashlog_cfg_defaults(&s_cfg);
    char buf[256];
    if (cfg_file_read(CRASHLOG_CFG_PATH, buf, sizeof buf)) {
        const char *why = NULL;
        if (!crashlog_cfg_parse(buf, &s_cfg, &why)) {
            printf("crashlog: bad %s (%s), using defaults\n",
                   CRASHLOG_CFG_PATH, why ? why : "parse");
            crashlog_cfg_defaults(&s_cfg);
        }
    }
}

void crashlog_poll(void) {
    if (s_cfg_dirty) {
        char buf[224];
        crashlog_cfg_json(&s_cfg, buf, sizeof buf);
        if (cfg_file_write(CRASHLOG_CFG_PATH, buf)) {
            s_cfg_dirty = false;
        }
    }

    /* Poll cyw43_wait.c's plain overrun counter from main context (never
     * touched inside cyw43_wait.c itself). */
    uint32_t ov = cyw43_wait_overruns();
    if (ov != s_prev_wait_overruns) {
        uint32_t delta = ov - s_prev_wait_overruns;
        s_prev_wait_overruns = ov;
        char detail[CRASHLOG_DETAIL_MAX];
        snprintf(detail, sizeof detail, "overruns+%lu last=%luus asked=%luus at=%lums",
                 (unsigned long)delta,
                 (unsigned long)cyw43_wait_last_overrun_us(),
                 (unsigned long)cyw43_wait_last_overrun_asked_us(),
                 (unsigned long)cyw43_wait_last_overrun_at_ms());
        crashlog_record(CRASHLOG_CAT_RADIO, "wait_overrun", detail);
    }
}

bool crashlog_record(crashlog_cat_t cat, const char *reason, const char *detail) {
    if (__get_current_exception() != 0) { return false; }
    uint32_t now = to_ms_since_boot(get_absolute_time());
    int64_t ts = sntp_time_valid() ? sntp_time_unix() : 0;
    return crashlog_record_at(cat, reason, detail, now, ts, false, NULL, 0, 0);
}

bool crashlog_record_bt(const char *reason, const char *detail,
                        const uint8_t *peer_addr, uint8_t hci_reason, uint8_t stage) {
    if (__get_current_exception() != 0) { return false; }
    uint32_t now = to_ms_since_boot(get_absolute_time());
    int64_t ts = sntp_time_valid() ? sntp_time_unix() : 0;
    return crashlog_record_at(CRASHLOG_CAT_BT, reason, detail, now, ts, false,
                              peer_addr, hci_reason, stage);
}

bool crashlog_test(crashlog_cat_t cat) {
    if (__get_current_exception() != 0) { return false; }
    if ((unsigned)cat >= CRASHLOG_CAT_COUNT) { return false; }
    uint32_t now = to_ms_since_boot(get_absolute_time());
    int64_t ts = sntp_time_valid() ? sntp_time_unix() : 0;
    return crashlog_record_at(cat, "test_report", "manual test via crashlog.test",
                              now, ts, true, NULL, 0, 0);
}

bool crashlog_set_from_json(const char *json, const char **why) {
    crashlog_cfg_t next = s_cfg;
    if (!crashlog_cfg_parse(json, &next, why)) { return false; }
    if (memcmp(&next, &s_cfg, sizeof next) != 0) {
        s_cfg = next;
        s_cfg_dirty = true;
    }
    return true;
}

bool crashlog_request_clear(int cat_or_all) {
    if (cat_or_all < 0) {
        s_clear_mask = (uint8_t)((1u << CRASHLOG_CAT_COUNT) - 1u);
    } else if (cat_or_all < CRASHLOG_CAT_COUNT) {
        s_clear_mask |= (uint8_t)(1u << cat_or_all);
    } else {
        return false;
    }
    s_clearing = true;
    sdw_kick();
    return true;
}

#endif /* !CRASHLOG_HOST_TEST */

bool crashlog_is_clearing(void) { return s_clearing || s_clear_mask != 0; }
const crashlog_cfg_t   *crashlog_cfg(void)   { return &s_cfg; }
const crashlog_stats_t *crashlog_stats(void) { return &s_stats; }
uint8_t crashlog_pending_count(void)         { return s_q_count; }

bool crashlog_has_work(void) {
    return s_clear_mask != 0 || s_q_count > 0;
}

const crashlog_rec_t *crashlog_peek(void) {
    if (s_q_count == 0) { return NULL; }
    return &s_queue[s_q_head];
}

void crashlog_on_written(bool ok) {
    if (s_q_count == 0) { return; }
    uint8_t cat = s_queue[s_q_head].cat;
    s_q_head = (uint8_t)((s_q_head + 1u) % CRASHLOG_QUEUE_LEN);
    s_q_count--;
    if (ok) {
        s_stats.written++;
        if (cat < CRASHLOG_CAT_COUNT) { s_stats.per_cat[cat]++; }
    } else {
        s_stats.dropped++;
    }
}

uint8_t crashlog_take_clear_mask(void) {
    uint8_t m = s_clear_mask;
    s_clear_mask = 0;
    return m;
}

void crashlog_clear_done(void) {
    if (s_clear_mask == 0) { s_clearing = false; }
}

#ifdef CRASHLOG_HOST_TEST
void crashlog_reset_for_test(void) {
    crashlog_cfg_defaults(&s_cfg);
    memset(s_queue, 0, sizeof s_queue);
    s_q_head = s_q_tail = s_q_count = 0;
    memset(&s_stats, 0, sizeof s_stats);
    memset(s_last_ms, 0, sizeof s_last_ms);
    memset(s_has_last, 0, sizeof s_has_last);
    memset(s_suppressed, 0, sizeof s_suppressed);
    s_cfg_dirty = false;
    s_clear_mask = 0;
    s_clearing = false;
    s_test_usb_valid = false;
    memset(&s_test_usb_rec, 0, sizeof s_test_usb_rec);
}

void crashlog_set_usb_snap_for_test(uint16_t mounts, uint16_t umounts, uint16_t timeouts,
                                    uint16_t aborts, uint16_t stalls, uint16_t dead_cutoffs,
                                    uint16_t resets, uint16_t vbus_cycles, uint16_t event_drops,
                                    uint32_t sof_max_gap_us, int8_t last_err_code, uint8_t last_err_ep) {
    s_test_usb_valid = true;
    s_test_usb_rec.u.usb.mounts         = mounts;
    s_test_usb_rec.u.usb.umounts        = umounts;
    s_test_usb_rec.u.usb.timeouts       = timeouts;
    s_test_usb_rec.u.usb.aborts         = aborts;
    s_test_usb_rec.u.usb.stalls         = stalls;
    s_test_usb_rec.u.usb.dead_cutoffs   = dead_cutoffs;
    s_test_usb_rec.u.usb.resets         = resets;
    s_test_usb_rec.u.usb.vbus_cycles    = vbus_cycles;
    s_test_usb_rec.u.usb.event_drops    = event_drops;
    s_test_usb_rec.u.usb.sof_max_gap_us = sof_max_gap_us;
    s_test_usb_rec.u.usb.last_err_code  = last_err_code;
    s_test_usb_rec.u.usb.last_err_ep    = last_err_ep;
}
#endif

#endif /* CONFIG_SD_CRASHLOG || CRASHLOG_HOST_TEST */

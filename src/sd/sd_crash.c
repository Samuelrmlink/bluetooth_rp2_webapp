/* See sd_crash.h and util/crashlog.h. Worker context only. */
#include "sd/sd_crash.h"

#include "autoconf.h"

#if CONFIG_SD_CRASHLOG

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "fs/fs_watch.h"
#include "net/net_log.h"
#include "sd/sd_api.h"
#include "sd/sd_card.h"
#include "sd/sd_core.h"
#include "sd/sd_port.h"
#include "sd/sd_store.h"
#include "sd/sd_worker.h"
#include "util/crashlog.h"
#include "util/crumb.h"

#define CRASH_ROOT        "crash_reports"
#define CRASH_SEQ_PATH    "crash_reports/.seq"
#define CRASH_MIN_FREE    (1024u * 1024u)   /* 1 MiB free-space guard */
#define CRASH_NAME_CAP    40
#define CRASH_BATCH_MAX   32                /* 32 * 40 = 1280 B inside 4 KB borrowed ring */

#ifndef BTGW_VERSION_STR
#define BTGW_VERSION_STR "dev"
#endif
#ifndef PICO_BOARD
#define PICO_BOARD "pico"
#endif

static uint32_t s_seq;
static uint32_t s_seq_mount_gen = 0xFFFFFFFFu;
static uint64_t s_last_nospc_log_us;

static void mkdir_p(const char *path) {
    char tmp[SD_PATH_MAX];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof tmp) { return; }
    memcpy(tmp, path, n + 1);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            (void)ls_mkdir(tmp);
            *p = '/';
        }
    }
    (void)ls_mkdir(tmp);
}

static bool file_exists(const char *path) {
    ls_file *f = ls_open(path, LS_RD);
    if (!f) { return false; }
    (void)ls_close(f);
    return true;
}

static uint32_t next_seq(void) {
    uint32_t gen = ls_mount_count();
    if (gen != s_seq_mount_gen) {
        s_seq = 0;
        ls_file *f = ls_open(CRASH_SEQ_PATH, LS_RD);
        if (f) {
            char buf[24];
            int r = ls_read(f, buf, sizeof buf - 1);
            (void)ls_close(f);
            if (r > 0) {
                buf[r] = 0;
                s_seq = (uint32_t)strtoul(buf, NULL, 10);
            }
        }
        s_seq_mount_gen = gen;
    }
    s_seq++;
    if (s_seq == 0) { s_seq = 1; }
    ls_file *w = ls_open(CRASH_SEQ_PATH, LS_WR);
    if (w) {
        char buf[24];
        int n = snprintf(buf, sizeof buf, "%lu\n", (unsigned long)s_seq);
        if (n > 0) { (void)ls_write(w, buf, (uint32_t)n); }
        (void)ls_close(w);
    }
    return s_seq;
}

/* ---- JSON formatting into the borrowed 4 KB ring buffer ----------------- */

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
} jbuf_t;

static void jb_printf(jbuf_t *jb, const char *fmt, ...) {
    if (jb->len + 1 >= jb->cap) { return; }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(jb->buf + jb->len, jb->cap - jb->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t avail = jb->cap - 1 - jb->len;
        jb->len += (size_t)n < avail ? (size_t)n : avail;
    }
}

static void jb_str(jbuf_t *jb, const char *s) {
    jb_printf(jb, "\"");
    if (s && jb->len + 2 < jb->cap) {
        size_t n = api_json_escape(jb->buf + jb->len, jb->cap - 1 - jb->len, s);
        jb->len += n;
    }
    jb_printf(jb, "\"");
}

static void fmt_ip4(uint32_t ip4, char out[16]) {
    const uint8_t *b = (const uint8_t *)&ip4;
    snprintf(out, 16, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

static const char *wifi_mode_str(uint8_t m) {
    switch (m) {
    case 1: return "idle";
    case 2: return "connecting";
    case 3: return "sta";
    case 4: return "ap";
    default: return "down";
    }
}

static __attribute__((noinline)) void append_crumb_fault(jbuf_t *jb) {
    char tmp[768];
    crumb_report_json(tmp, sizeof tmp);
    jb_printf(jb, ",\"crumb\":%s", tmp);
}

static __attribute__((noinline)) void append_net_log(jbuf_t *jb) {
    char raw[512];
    (void)net_log_recent(raw, sizeof raw);
    jb_printf(jb, ",\"net_log\":");
    jb_str(jb, raw);
}

static __attribute__((noinline)) size_t format_report_json(
        const crashlog_rec_t *r, int64_t ts_eff, char *dst, size_t cap) {
    jbuf_t jb = { .buf = dst, .cap = cap, .len = 0 };
    if (cap < 64) { return 0; }
    dst[0] = 0;

    char utc[24] = "";
    if (ts_eff > 0) {
        int y, mo, d, h, mi, s;
        crashlog_unix_to_utc(ts_eff, &y, &mo, &d, &h, &mi, &s);
        snprintf(utc, sizeof utc, "%04d-%02d-%02dT%02d:%02d:%02dZ", y, mo, d, h, mi, s);
    }

    jb_printf(&jb, "{\"schema\":1,\"version\":");
    jb_str(&jb, BTGW_VERSION_STR);
    jb_printf(&jb, ",\"board\":");
    jb_str(&jb, PICO_BOARD);
    jb_printf(&jb, ",\"category\":\"%s\",\"reason\":", crashlog_cat_name((crashlog_cat_t)r->cat));
    jb_str(&jb, r->reason);
    jb_printf(&jb, ",\"detail\":");
    jb_str(&jb, r->detail);
    if (r->flags & CRASHLOG_FLAG_TEST) {
        jb_printf(&jb, ",\"test\":true");
    }
    jb_printf(&jb,
        ",\"uptime_ms\":%lu,\"unix_sec\":%lld,\"utc\":\"%s\","
        "\"suppressed_since_last\":%u,\"boot_count\":%lu,"
        "\"c_heap_free\":%lu,\"stack_max\":%lu,"
        "\"pbuf\":{\"used\":%u,\"avail\":%u,\"err\":%lu},"
        "\"radio_wait\":{\"max_us\":%lu,\"max_at_ms\":%lu,\"total_ms\":%lu,\"usb_max_us\":%lu}",
        (unsigned long)r->uptime_ms,
        (long long)ts_eff,
        utc,
        (unsigned)r->suppressed_since_last,
        (unsigned long)r->boot_count,
        (unsigned long)r->c_heap_free,
        (unsigned long)r->stack_max,
        (unsigned)r->pbuf_used, (unsigned)r->pbuf_avail, (unsigned long)r->pbuf_err,
        (unsigned long)r->radio_wait_max_us, (unsigned long)r->radio_wait_max_at_ms,
        (unsigned long)r->radio_wait_total_ms, (unsigned long)r->radio_wait_usb_max_us);

    if (r->flags & CRASHLOG_FLAG_WIFI) {
        char wip[16];
        fmt_ip4(r->wifi_ip4, wip);
        jb_printf(&jb, ",\"wifi\":{\"driver\":%s,\"mode\":\"%s\",\"ssid\":",
                  (r->wifi_flags & 1u) ? "true" : "false",
                  wifi_mode_str(r->wifi_mode));
        jb_str(&jb, r->wifi_ssid);
        jb_printf(&jb,
            ",\"ip\":\"%s\",\"ap\":%s,\"scanning\":%s,\"link\":%s,"
            "\"deferred_bt\":%s,\"dhcp\":%d,\"radio_join\":\"0x%04lx\","
            "\"fw_rejoins\":%u,\"bt_windows\":%u",
            wip,
            (r->wifi_flags & 2u) ? "true" : "false",
            (r->wifi_flags & 4u) ? "true" : "false",
            (r->wifi_flags & 8u) ? "true" : "false",
            (r->wifi_flags & 16u) ? "true" : "false",
            (int)r->wifi_dhcp,
            (unsigned long)r->wifi_join_state,
            (unsigned)r->wifi_fw_rejoins,
            (unsigned)r->wifi_win_count);
        if (r->cat == CRASHLOG_CAT_WIFI) {
            jb_printf(&jb, ",\"last_join_ms\":%lu,\"live_ok\":%u,\"live_fail\":%u,\"last_error\":",
                      (unsigned long)r->u.wifi.last_join_ms,
                      (unsigned)r->u.wifi.live_ok,
                      (unsigned)r->u.wifi.live_fail);
            jb_str(&jb, r->u.wifi.last_err);
        }
        jb_printf(&jb, "}");
    }

    if (r->flags & CRASHLOG_FLAG_BT) {
        jb_printf(&jb, ",\"ble\":{\"scanning\":%s,\"link_count\":%u,\"links\":[",
                  (r->bt_meta & 0x80u) ? "true" : "false",
                  (unsigned)(r->bt_meta & 0x0Fu));
        bool first = true;
        for (int i = 0; i < CRASHLOG_BT_SNAP_MAX; i++) {
            if (!r->bt_links[i].valid) { continue; }
            const uint8_t *a = r->bt_links[i].addr;
            jb_printf(&jb, "%s{\"addr\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"role\":\"%s\",\"mtu\":%u}",
                      first ? "" : ",",
                      a[0], a[1], a[2], a[3], a[4], a[5],
                      r->bt_links[i].role == 2 ? "peripheral" : "central",
                      (unsigned)r->bt_links[i].mtu);
            first = false;
        }
        jb_printf(&jb, "]}");
    }

    switch (r->cat) {
    case CRASHLOG_CAT_FAULT:
        jb_printf(&jb,
            ",\"fault\":{\"watchdog_reboot\":%s,\"safe_mode\":%s,"
            "\"prev_valid\":%s,\"prev_fault\":%s,\"last_crumb\":%lu,\"last_fault_pc\":%lu",
            r->u.fault.wd_reboot ? "true" : "false",
            r->u.fault.safe_mode ? "true" : "false",
            r->u.fault.prev_valid ? "true" : "false",
            r->u.fault.prev_fault ? "true" : "false",
            (unsigned long)r->u.fault.last_crumb,
            (unsigned long)r->u.fault.last_fault_pc);
        append_crumb_fault(&jb);
        jb_printf(&jb, "}");
        break;
    case CRASHLOG_CAT_RADIO:
        jb_printf(&jb,
            ",\"radio\":{\"ioctl_errs\":%lu,\"ioctl_timeouts\":%lu,\"ioctl_slow\":%lu,"
            "\"last_cmd\":\"0x%lx\",\"last_rc\":%ld,\"last_us\":%lu}",
            (unsigned long)r->u.radio.ioctl_errs,
            (unsigned long)r->u.radio.ioctl_timeouts,
            (unsigned long)r->u.radio.ioctl_slow,
            (unsigned long)r->u.radio.last_cmd,
            (long)r->u.radio.last_rc,
            (unsigned long)r->u.radio.last_us);
        break;
    case CRASHLOG_CAT_WG: {
        char ep[16];
        fmt_ip4(r->u.wg.endpoint_ip4, ep);
        jb_printf(&jb,
            ",\"wg\":{\"configured\":%s,\"connected\":%s,\"confirmed\":%s,"
            "\"handshakes\":%lu,\"tx_bytes\":%lu,\"rx_bytes\":%lu,"
            "\"last_rx_age_ms\":%lu,\"endpoint\":\"%s:%u\",\"uplink\":\"%c\"}",
            (r->u.wg.wg_flags & 1u) ? "true" : "false",
            (r->u.wg.wg_flags & 2u) ? "true" : "false",
            (r->u.wg.wg_flags & 4u) ? "true" : "false",
            (unsigned long)r->u.wg.handshakes,
            (unsigned long)r->u.wg.tx_bytes,
            (unsigned long)r->u.wg.rx_bytes,
            (unsigned long)r->u.wg.last_rx_age_ms,
            ep, (unsigned)r->u.wg.endpoint_port,
            r->u.wg.uplink[0] ? r->u.wg.uplink[0] : '-');
        break;
    }
    case CRASHLOG_CAT_ETH: {
        char eip[16];
        fmt_ip4(r->u.eth.ip4, eip);
        jb_printf(&jb,
            ",\"eth\":{\"present\":%s,\"link\":%s,\"speed\":%u,\"duplex\":\"%s\","
            "\"ip\":\"%s\",\"dhcp_state\":%d,\"tx_timeouts\":%lu,\"resyncs\":%lu,"
            "\"tx_dropped\":%lu,\"txq_full\":%u,\"rx_nomem\":%u}",
            (r->u.eth.eth_flags & 1u) ? "true" : "false",
            (r->u.eth.eth_flags & 2u) ? "true" : "false",
            (r->u.eth.eth_flags & 8u) ? 100u : 10u,
            (r->u.eth.eth_flags & 4u) ? "full" : "half",
            eip, (int)r->u.eth.dhcp_state,
            (unsigned long)r->u.eth.tx_timeouts,
            (unsigned long)r->u.eth.resyncs,
            (unsigned long)r->u.eth.tx_dropped,
            (unsigned)r->u.eth.txq_full,
            (unsigned)r->u.eth.rx_nomem);
        break;
    }
    case CRASHLOG_CAT_BT: {
        const uint8_t *a = r->u.bt.peer_addr;
        jb_printf(&jb,
            ",\"bt\":{\"peer\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
            "\"hci_reason\":%u,\"stage\":%u,\"mtu\":%u,\"link_count\":%u}",
            a[0], a[1], a[2], a[3], a[4], a[5],
            (unsigned)r->u.bt.hci_reason, (unsigned)r->u.bt.stage,
            (unsigned)r->u.bt.mtu, (unsigned)r->u.bt.link_count);
        break;
    }
    case CRASHLOG_CAT_USB:
        if (r->flags & CRASHLOG_FLAG_USB) {
            char usbj[256];
            if (crashlog_usb_snap_json(r, usbj, sizeof usbj) > 0) {
                jb_printf(&jb, ",\"usb\":%s", usbj);
            }
        }
        break;
    default:
        break;
    }

    append_net_log(&jb);

    /* Ensure valid closing brace even if buffer neared cap. */
    if (jb.len + 2 < jb.cap) {
        jb.buf[jb.len++] = '}';
        jb.buf[jb.len++] = '\n';
        jb.buf[jb.len] = 0;
    } else {
        jb.buf[jb.cap - 3] = '}';
        jb.buf[jb.cap - 2] = '\n';
        jb.buf[jb.cap - 1] = 0;
        jb.len = jb.cap - 1;
    }
    return jb.len;
}

/* ---- retention pruning & clearing (uses borrowed ring as scratch) ------- */

static bool is_json_name(const char *name) {
    size_t n = strlen(name);
    return n > 5 && n < CRASH_NAME_CAP && strcmp(name + n - 5, ".json") == 0;
}

/* Compare two report filenames chronologically: compare stems (before ".json")
 * so "20261220-002110.json" sorts before "20261220-002110-01.json", and
 * "000001.json" sorts before "2026...". */
static int cmp_report_name(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la > 5 && strcmp(a + la - 5, ".json") == 0) { la -= 5; }
    if (lb > 5 && strcmp(b + lb - 5, ".json") == 0) { lb -= 5; }
    size_t m = la < lb ? la : lb;
    int c = memcmp(a, b, m);
    if (c != 0) { return c; }
    return (la < lb) ? -1 : (la > lb) ? 1 : 0;
}

typedef struct {
    char (*names)[CRASH_NAME_CAP];
    int  cap;
    int  count;
    int  total;
} prune_ctx_t;

static bool prune_cb(const char *name, bool is_dir, uint64_t size, void *vctx) {
    (void)size;
    sdw_maybe_yield(SD_SLICE_US);
    if (is_dir || !is_json_name(name)) { return true; }
    prune_ctx_t *c = (prune_ctx_t *)vctx;
    c->total++;

    /* Maintain sorted smallest-K list (oldest reports first). */
    int pos = c->count;
    if (pos == c->cap && cmp_report_name(name, c->names[pos - 1]) >= 0) {
        return true;
    }
    if (pos < c->cap) {
        c->count++;
    } else {
        pos = c->cap - 1;
    }
    while (pos > 0 && cmp_report_name(name, c->names[pos - 1]) < 0) {
        memcpy(c->names[pos], c->names[pos - 1], CRASH_NAME_CAP);
        pos--;
    }
    snprintf(c->names[pos], CRASH_NAME_CAP, "%s", name);
    return true;
}

static void prune_category(const char *cat_name, uint16_t max_keep, uint8_t *scratch) {
    char dir[32];
    snprintf(dir, sizeof dir, "%s/%s", CRASH_ROOT, cat_name);
    char (*names)[CRASH_NAME_CAP] = (char (*)[CRASH_NAME_CAP])scratch;

    for (int round = 0; round < 16; round++) {
        prune_ctx_t ctx = { .names = names, .cap = CRASH_BATCH_MAX, .count = 0, .total = 0 };
        if (ls_list(dir, prune_cb, &ctx) < 0) { return; }
        if (ctx.total <= (int)max_keep) { return; }
        int to_del = ctx.total - (int)max_keep;
        if (to_del > ctx.count) { to_del = ctx.count; }
        if (to_del <= 0) { return; }
        for (int i = 0; i < to_del; i++) {
            char path[SD_PATH_MAX];
            snprintf(path, sizeof path, "%s/%s", dir, names[i]);
            if (ls_remove(path) == LS_OK) {
                fs_watch_note_sd(path, "delete");
            }
            sdw_maybe_yield(SD_SLICE_US);
        }
        if (ctx.total - to_del <= (int)max_keep) { return; }
    }
}

typedef struct {
    char (*names)[CRASH_NAME_CAP];
    int  cap;
    int  count;
} clear_ctx_t;

static bool clear_cb(const char *name, bool is_dir, uint64_t size, void *vctx) {
    (void)size;
    sdw_maybe_yield(SD_SLICE_US);
    if (is_dir || !is_json_name(name)) { return true; }
    clear_ctx_t *c = (clear_ctx_t *)vctx;
    if (c->count >= c->cap) { return false; }
    snprintf(c->names[c->count++], CRASH_NAME_CAP, "%s", name);
    return true;
}

static void clear_category(const char *cat_name, uint8_t *scratch) {
    char dir[32];
    snprintf(dir, sizeof dir, "%s/%s", CRASH_ROOT, cat_name);
    char (*names)[CRASH_NAME_CAP] = (char (*)[CRASH_NAME_CAP])scratch;

    for (int round = 0; round < 32; round++) {
        clear_ctx_t ctx = { .names = names, .cap = CRASH_BATCH_MAX, .count = 0 };
        int rc = ls_list(dir, clear_cb, &ctx);
        if (rc < 0 || ctx.count == 0) { break; }
        for (int i = 0; i < ctx.count; i++) {
            char path[SD_PATH_MAX];
            snprintf(path, sizeof path, "%s/%s", dir, names[i]);
            if (ls_remove(path) == LS_OK) {
                fs_watch_note_sd(path, "delete");
            }
            sdw_maybe_yield(SD_SLICE_US);
        }
        if (ctx.count < CRASH_BATCH_MAX) { break; }
    }
}

/* ---- worker entry point ------------------------------------------------- */

bool sd_crash_slice(void) {
    if (!crashlog_has_work()) { return false; }
    const struct sd_pub *pub = sd_pub();
    if (!pub || pub->media != LS_MEDIA_OK || pub->formatting) { return false; }

    int x = sd_xfer_borrow();
    if (x < 0) { return false; }
    uint8_t *buf = sd_xfer_buf(x);
    const char *prev_phase = sdw_set_phase("crashlog");

    /* Service pending clear requests first. */
    uint8_t cmask = crashlog_take_clear_mask();
    if (cmask != 0) {
        for (int c = 0; c < CRASHLOG_CAT_COUNT; c++) {
            if (cmask & (1u << c)) {
                clear_category(crashlog_cat_name((crashlog_cat_t)c), buf);
            }
        }
        crashlog_clear_done();
        sdw_set_phase(prev_phase);
        sd_xfer_return(x);
        return true;
    }

    const crashlog_rec_t *rec = crashlog_peek();
    if (!rec) {
        sdw_set_phase(prev_phase);
        sd_xfer_return(x);
        return false;
    }

    /* Free-space guard: refuse writes when free < 1 MiB. */
    if (pub->free_bytes < CRASH_MIN_FREE) {
        uint64_t now_us = sd_port_now_us();
        if (now_us - s_last_nospc_log_us > 10000000u) {
            printf("crashlog: SD free (%llu B) < 1 MiB, dropping report\n",
                   (unsigned long long)pub->free_bytes);
            s_last_nospc_log_us = now_us;
        }
        crashlog_on_written(false);
        sdw_set_phase(prev_phase);
        sd_xfer_return(x);
        return true;
    }

    const char *cat_name = crashlog_cat_name((crashlog_cat_t)rec->cat);
    char dir[32];
    snprintf(dir, sizeof dir, "%s/%s", CRASH_ROOT, cat_name);
    mkdir_p(dir);

    /* Choose timestamp (capture time, or flush time if SNTP synced since), or .seq. */
    int64_t ts_eff = rec->unix_sec > 0 ? rec->unix_sec : sd_port_unix_time();
    uint32_t seq = ts_eff > 0 ? 0u : next_seq();

    char fname[CRASH_NAME_CAP];
    char path[SD_PATH_MAX];
    bool found_slot = false;
    for (uint8_t col = 0; col <= 99; col++) {
        crashlog_format_filename(ts_eff, seq, col, fname, sizeof fname);
        snprintf(path, sizeof path, "%s/%s", dir, fname);
        if (!file_exists(path)) {
            found_slot = true;
            break;
        }
        sdw_maybe_yield(SD_SLICE_US);
    }

    bool ok = false;
    if (found_slot) {
        size_t jlen = format_report_json(rec, ts_eff, (char *)buf, SD_XFER_BUF);
        ls_file *f = ls_open(path, LS_WR);
        if (f) {
            int wr = ls_write(f, buf, (uint32_t)jlen);
            int cl = ls_close(f);
            ok = (wr == (int)jlen && cl == LS_OK);
            if (!ok) {
                (void)ls_remove(path);
            }
        }
    }

    crashlog_on_written(ok);
    if (ok) {
        fs_watch_note_sd(path, "write");
        prune_category(cat_name, crashlog_cfg()->max_per_cat, buf);
    }

    sdw_set_phase(prev_phase);
    sd_xfer_return(x);
    return true;
}

#endif /* CONFIG_SD_CRASHLOG */

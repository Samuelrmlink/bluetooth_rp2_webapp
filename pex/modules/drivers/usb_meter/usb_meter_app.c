/*
 * usb_meter.pex -- Common USB Meter Coordinator, Logging Engine & Frontend API.
 *
 * Responsibilities:
 *  1. Dynamic driver lifecycle: loads usb_drivers.json (with built-in defaults),
 *     listens on PEX USB Host Group 20 (pex_usb_listen / pex_usb_list),
 *     auto-launches matching driver PEX modules (km003c, km001, ...), runs an
 *     unresponsive-meter watchdog (single USB reset, then evict), and unloads
 *     idle drivers after a 3 s grace debounce to reclaim RAM.
 *  2. Zero-JSON binary ingest ABI: exports `meter_coord_api()` via PEX_EXPORT
 *     returning `const meter_coord_vtable_t *` for driver modules.
 *  3. Common logging engine (`meter_log.c`): per-meter RAM ring + 4 KiB
 *     buffered append-only SD binary `.mlog` / `.mpd` files with quota rotation
 *     and O(1) seek/decimated range queries.
 *  4. Single common frontend WebSocket/JSON-RPC API + UI registration
 *     (`usb_meter.*` ops & events, strict <= 1400 B live / <= 1200 B query).
 */
#ifndef PEX_H
#include "pex.h"
#endif
#include "pex_usb_abi.h"
#include "meter_abi.h"
#include "meter_log.h"

#include <string.h>

PEX_WEAK_IMPORT(pex_ui_register);
PEX_WEAK_IMPORT(pex_ui_unregister);
PEX_WEAK_IMPORT(pex_psram_info);
PEX_WEAK_IMPORT(pex_psram_alloc);
PEX_WEAK_IMPORT(pex_psram_free);

#define UM_CFG_PATH          "lfs:/cfg/usb_meter.json"
#define UM_UI_ID             "usb_meter"
#define UM_UI_TITLE          "USB Meters"
#define UM_UI_ENTRY          "js/pexui/usb_meter/index.js"

#define UM_TICK_MS           20u
#define UM_UNLOAD_GRACE_MS   3000u
#define UM_DEFAULT_WD_MS     9000u
#define UM_MAX_MANIFEST      16u
#define UM_MAX_DRIVERS       8u
#define UM_MAX_HANDLES       16u
#define UM_LIVE_FRAME_MAX    1400u
#define UM_QUERY_FRAME_MAX   1200u
#define UM_LIVE_RAW_CAP      METER_LIVE_RAW_CAP
#define UM_PD_QUEUE_CAP      12u
#define UM_READOUT_MS        250u   /* ~4 Hz latest-values summary */

/* ---- Driver manifest & hot-plug tracking --------------------------------- */
typedef struct {
    uint16_t vid;
    uint16_t pid;
    char     driver[24];
    char     model[24];
} um_manifest_t;

typedef struct {
    uint8_t  used;
    char     name[24];
    uint8_t  usb_count;        /* currently attached USB handles for this driver */
    uint8_t  reg_count;        /* currently registered meters for this driver */
    uint8_t  unload_armed;
    uint32_t unload_at_ms;
} um_driver_t;

typedef struct {
    uint8_t  used;
    uint32_t handle;
    uint16_t vid;
    uint16_t pid;
    int8_t   drv_idx;
} um_usb_handle_t;

/* ---- Per-meter live state + boxcar decimator ----------------------------- */
typedef struct {
    uint8_t        in_use;
    uint32_t       dev_id;
    meter_desc_t   desc;
    meter_ctrl_fn  ctrl;
    void          *ctrl_ctx;

    uint8_t        streaming;
    uint16_t       sps;
    uint8_t        pd_on;
    int64_t        energy_nwh;
    int64_t        charge_nah;

    /* Watchdog liveness & auto-start state */
    uint32_t       last_hb_ms;
    uint8_t        wd_reset_sent;
    uint8_t        auto_start_pending;
    uint8_t        user_stopped;

    /* Latest raw sample for readout summary */
    uint8_t        have_sample;
    meter_sample_t latest;
    uint32_t       last_readout_ms;

    /* On-board boxcar decimator for live subscribed clients */
    uint64_t       dec_bucket_t0_us;
    uint64_t       dec_last_ts_us;
    int64_t        dec_sum[METER_MAX_CHANNELS];
    uint32_t       dec_cnt;

    /* Live packed binary batch (fmt 1 full or fmt 2 compact delta-ts) */
    meter_live_batch_t batch;
    uint32_t           batch_seq;
    uint32_t           last_adc_emit_ms;
    uint32_t           live_drops;

    /* Live PD emit queue (drained in tick <= 1400 B/frame) */
    meter_pd_event_t pd_q[UM_PD_QUEUE_CAP];
    uint8_t          pd_q_head;
    uint8_t          pd_q_cnt;
} um_meter_t;

/* ---- Client subscription lease ------------------------------------------- */
typedef struct {
    uint8_t  active;
    char     serial[32];       /* empty or "*" = all meters */
    uint16_t max_sps;          /* 1..1000 (default 1000) */
    uint16_t batch_hz;         /* 1..50 (default 20) */
    uint8_t  want_pd;
    uint32_t expires_ms;
} um_sub_t;

/* ---- Async SD file query job (for sd:/ .mlog / .mpd queries) ------------- */
typedef enum {
    QJOB_IDLE = 0,
    QJOB_MLOG_QUEUED,
    QJOB_MLOG_OPEN,
    QJOB_MLOG_HDR,
    QJOB_MLOG_BS_LO_SEEK,
    QJOB_MLOG_BS_LO_READ,
    QJOB_MLOG_BS_HI_SEEK,
    QJOB_MLOG_BS_HI_READ,
    QJOB_MLOG_SEEK,
    QJOB_MLOG_READ,
    QJOB_MLOG_STRIDE_SEEK,
    QJOB_MLOG_STRIDE_READ,
    QJOB_MPD_QUEUED,
    QJOB_MPD_OPEN,
    QJOB_MPD_HDR,
    QJOB_MPD_SEEK,
    QJOB_MPD_READ,
    QJOB_YIELDED,
} um_qjob_state_t;

typedef struct {
    um_qjob_state_t state;
    um_qjob_state_t yield_resume_state;
    uint32_t        yield_seek_off;
    size_t          yield_read_len;
    uint8_t         yield_op;     /* 0 = none, 1 = seek, 2 = read */
    uint8_t         step_budget;  /* SD steps taken since last yield */
    uint32_t        pd_matched;   /* matched PD records for time-filtered MPD queries */
    uint32_t        query_id;
    int             fd;
    char            path[128];
    char            serial[32];
    char            session_id[32];
    uint64_t        t_start_us;
    uint64_t        t_end_us;
    uint32_t        max_points;
    uint32_t        cursor;
    uint32_t        file_size;
    union {
        mlog_file_hdr_t mlog;
        mpd_file_hdr_t  mpd;
    } hdr;
    uint32_t        total_recs;
    uint32_t        range_lo;
    uint32_t        range_hi;
    uint32_t        bs_lo;
    uint32_t        bs_hi;
    uint32_t        bs_mid;
    uint32_t        stride;
    uint32_t        pos;
    uint32_t        bucket_k;
    int64_t         bucket_sum[METER_MAX_CHANNELS];
    uint64_t        bucket_ts;
    uint8_t         io_buf[512];
    union {
        meter_log_query_res_t res;
        meter_pd_query_res_t  pd_res;
    } out;
} um_qjob_t;

/* ---- Global coordinator state -------------------------------------------- */
static struct {
    uint8_t         running;
    uint8_t         ui_registered;
    int             usb_listener;
    int             tick_task;
    uint32_t        next_dev_id;
    uint32_t        next_query_id;
    uint8_t         roster_dirty;
    uint8_t         warn_pending;
    char            warn_code[24];
    char            warn_msg[96];

    um_manifest_t   manifest[UM_MAX_MANIFEST];
    uint32_t        n_manifest;
    um_driver_t     drivers[UM_MAX_DRIVERS];
    um_usb_handle_t handles[UM_MAX_HANDLES];
    um_meter_t      meters[METER_MAX_DEVICES];
    um_sub_t        sub;
    meter_logger_t  logger;
    um_qjob_t       qjob;
} s_um;

static char s_emit_buf[1536];
static char s_b64_buf[1100];
static union {
    meter_log_query_res_t qres;
    meter_pd_query_res_t  pres;
} s_sync_q;

static const char *rec_state_str(uint8_t st) {
    if (st == MLOG_REC_RECORDING) { return "recording"; }
    if (st == MLOG_REC_PAUSED)    { return "paused"; }
    return "stopped";
}

/* ---- String & hex helpers ------------------------------------------------ */
static void cpy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) { return; }
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static int hex_dig(char c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

static int parse_hex16(const char *s, uint16_t *out) {
    if (!s || !s[0]) { return 0; }
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; }
    uint32_t v = 0;
    int digits = 0;
    while (*s) {
        int d = hex_dig(*s++);
        if (d < 0) { return 0; }
        v = (v << 4) | (uint32_t)d;
        digits++;
    }
    if (digits == 0 || digits > 4) { return 0; }
    *out = (uint16_t)v;
    return 1;
}

static void wr_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void wr_u64_le(uint8_t *p, uint64_t v) {
    wr_u32_le(p, (uint32_t)(v & 0xFFFFFFFFu));
    wr_u32_le(p + 4, (uint32_t)(v >> 32));
}

static void queue_warn(const char *code, const char *msg) {
    cpy_str(s_um.warn_code, sizeof(s_um.warn_code), code);
    cpy_str(s_um.warn_msg, sizeof(s_um.warn_msg), msg);
    s_um.warn_pending = 1u;
}

/* ---- Pluggable FS adapter for meter_log.c (backed by pex_fs_*) ----------- */
static int pexfs_media_cb(meter_fs_media_t *out) {
    pex_fs_media_t m;
    memset(&m, 0, sizeof(m));
    if (pex_fs_media(&m) != PEX_OK) { return -1; }
    out->sd_ok = (strcmp(m.sd_state, "ok") == 0) ? 1 : 0;
    out->sd_free = m.sd_free;
    out->sd_total = m.sd_total;
    return 0;
}

static int pexfs_open_cb(const char *path, int mode, meter_fs_cb_t cb, void *arg) {
    return pex_fs_open(path, mode, (pex_fs_cb)cb, arg);
}
static int pexfs_read_cb(int fd, void *buf, size_t n, meter_fs_cb_t cb, void *arg) {
    return pex_fs_read(fd, buf, n, (pex_fs_cb)cb, arg);
}
static int pexfs_write_cb(int fd, const void *buf, size_t n, meter_fs_cb_t cb, void *arg) {
    return pex_fs_write(fd, buf, n, (pex_fs_cb)cb, arg);
}
static int pexfs_seek_cb(int fd, uint32_t pos, meter_fs_cb_t cb, void *arg) {
    return pex_fs_seek(fd, pos, (pex_fs_cb)cb, arg);
}
static int32_t pexfs_size_cb(int fd) { return pex_fs_size(fd); }
static int pexfs_close_cb(int fd) { return pex_fs_close(fd); }
static int pexfs_mkdir_cb(const char *path, meter_fs_cb_t cb, void *arg) {
    return pex_fs_mkdir(path, (pex_fs_cb)cb, arg);
}
static int pexfs_remove_cb(const char *path, meter_fs_cb_t cb, void *arg) {
    return pex_fs_remove(path, (pex_fs_cb)cb, arg);
}

typedef struct {
    meter_fs_list_cb_t cb;
    void              *arg;
} list_wrap_t;
static list_wrap_t s_list_wrap;

static void pexfs_list_tramp(void *arg, const pex_fs_entry_t *e) {
    list_wrap_t *w = (list_wrap_t *)arg;
    if (!w || !w->cb) { return; }
    if (!e) {
        w->cb(w->arg, NULL);
        return;
    }
    meter_fs_entry_t me;
    memset(&me, 0, sizeof(me));
    cpy_str(me.name, sizeof(me.name), e->name);
    me.is_dir = e->is_dir;
    me.size = e->size;
    w->cb(w->arg, &me);
}

static int pexfs_list_cb(const char *dir, meter_fs_list_cb_t each, void *arg) {
    s_list_wrap.cb = each;
    s_list_wrap.arg = arg;
    return pex_fs_list(dir, pexfs_list_tramp, &s_list_wrap);
}

static void *pexfs_psram_alloc_cb(size_t n) {
    if (!pex_avail(pex_psram_info) || !pex_avail(pex_psram_alloc)) { return NULL; }
    pex_psram_info_t pi;
    memset(&pi, 0, sizeof(pi));
    if (pex_psram_info(&pi) != PEX_OK || !pi.present || pi.free < 512u * 1024u) {
        return NULL;
    }
    return pex_psram_alloc(n);
}

static void pexfs_psram_free_cb(void *p) {
    if (p && pex_avail(pex_psram_free)) {
        pex_psram_free(p);
    }
}

static PEX_PTR_TABLE meter_log_fs_t s_pex_fs_ops = {
    .media       = pexfs_media_cb,
    .open        = pexfs_open_cb,
    .read        = pexfs_read_cb,
    .write       = pexfs_write_cb,
    .seek        = pexfs_seek_cb,
    .size        = pexfs_size_cb,
    .close       = pexfs_close_cb,
    .mkdir       = pexfs_mkdir_cb,
    .remove      = pexfs_remove_cb,
    .list        = pexfs_list_cb,
    .alloc       = pex_alloc_long,
    .free        = pex_free,
    .psram_alloc = pexfs_psram_alloc_cb,
    .psram_free  = pexfs_psram_free_cb,
    .now_ms      = pex_ms,
    .unix_s      = pex_sys_time,
};

/* ---- Persisted logger config (lfs:/cfg/usb_meter.json) ------------------- */
static void cfg_load_file(void) {
    int fd = pex_fs_open(UM_CFG_PATH, PEX_FS_READ, NULL, NULL);
    if (fd < 0) { return; }
    int32_t sz = pex_fs_size(fd);
    if (sz <= 0 || sz > 512) {
        pex_fs_close(fd);
        return;
    }
    char buf[513];
    int got = pex_fs_read(fd, buf, (size_t)sz, NULL, NULL);
    pex_fs_close(fd);
    if (got <= 0) { return; }
    buf[got] = '\0';

    meter_log_cfg_t cfg = s_um.logger.cfg;
    int b = 0;
    int64_t iv = 0;
    char dir[48] = "";
    if (pex_json_bool(buf, "auto_log", &b))   { cfg.auto_log = b ? 1u : 0u; }
    if (pex_json_bool(buf, "ram_only", &b))   { cfg.ram_only = b ? 1u : 0u; }
    if (pex_json_bool(buf, "pd_enabled", &b)) { cfg.pd_enabled = b ? 1u : 0u; }
    if (pex_json_int(buf, "quota_mb", &iv) && iv >= 1) { cfg.quota_mb = (uint32_t)iv; }
    if (pex_json_int(buf, "min_free_pct", &iv)) {
        if (iv < 0) { iv = 0; }
        if (iv > 50) { iv = 50; }
        cfg.min_free_pct = (uint8_t)iv;
    }
    if (pex_json_int(buf, "flush_ms", &iv) && iv >= 100 && iv <= 60000) {
        cfg.flush_ms = (uint16_t)iv;
    }
    if (pex_json_int(buf, "default_sps", &iv) && iv >= 1 && iv <= 1000) {
        cfg.default_sps = (uint16_t)iv;
    } else if (pex_json_int(buf, "auto_start_sps", &iv) && iv >= 1 && iv <= 1000) {
        cfg.default_sps = (uint16_t)iv;
    }
    if (pex_json_str(buf, "root_dir", dir, sizeof(dir)) && dir[0]) {
        cpy_str(cfg.root_dir, sizeof(cfg.root_dir), dir);
    }
    meter_log_set_cfg(&s_um.logger, &cfg);
}

static void cfg_save_file(void) {
    char buf[384];
    pex_jw_t w;
    pex_jw_init(&w, buf, sizeof(buf));
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "auto_log", s_um.logger.cfg.auto_log);
    pex_jw_bool(&w, "ram_only", s_um.logger.cfg.ram_only);
    pex_jw_bool(&w, "pd_enabled", s_um.logger.cfg.pd_enabled);
    pex_jw_int(&w, "quota_mb", (int64_t)s_um.logger.cfg.quota_mb);
    pex_jw_int(&w, "min_free_pct", (int64_t)s_um.logger.cfg.min_free_pct);
    pex_jw_int(&w, "flush_ms", (int64_t)s_um.logger.cfg.flush_ms);
    pex_jw_int(&w, "default_sps", (int64_t)s_um.logger.cfg.default_sps);
    pex_jw_str(&w, "root_dir", s_um.logger.cfg.root_dir);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    if (n <= 0) { return; }
    (void)pex_fs_mkdir("lfs:/cfg", NULL, NULL);
    int fd = pex_fs_open(UM_CFG_PATH, PEX_FS_WRITE, NULL, NULL);
    if (fd < 0) { return; }
    (void)pex_fs_write(fd, buf, (size_t)n, NULL, NULL);
    pex_fs_close(fd);
}

static uint16_t pick_closest_rate(const meter_desc_t *desc, uint16_t want_sps) {
    if (!want_sps) { want_sps = METER_LOG_DEFAULT_SPS; }
    if (!desc || desc->n_rates == 0u) { return want_sps; }
    uint16_t best = desc->rates[0];
    uint32_t best_diff = (best >= want_sps) ? (uint32_t)(best - want_sps) : (uint32_t)(want_sps - best);
    for (uint8_t i = 1u; i < desc->n_rates && i < METER_MAX_RATES; i++) {
        uint16_t r = desc->rates[i];
        if (r == 0u) { continue; }
        uint32_t d = (r >= want_sps) ? (uint32_t)(r - want_sps) : (uint32_t)(want_sps - r);
        if (d < best_diff) {
            best = r;
            best_diff = d;
        }
    }
    return best ? best : want_sps;
}

/* ---- Manifest loading ---------------------------------------------------- */
static void manifest_add(uint16_t vid, uint16_t pid, const char *drv, const char *model) {
    for (uint32_t i = 0; i < s_um.n_manifest; i++) {
        if (s_um.manifest[i].vid == vid && s_um.manifest[i].pid == pid) {
            cpy_str(s_um.manifest[i].driver, sizeof(s_um.manifest[i].driver), drv);
            cpy_str(s_um.manifest[i].model, sizeof(s_um.manifest[i].model), model);
            return;
        }
    }
    if (s_um.n_manifest >= UM_MAX_MANIFEST) { return; }
    um_manifest_t *m = &s_um.manifest[s_um.n_manifest++];
    m->vid = vid;
    m->pid = pid;
    cpy_str(m->driver, sizeof(m->driver), drv);
    cpy_str(m->model, sizeof(m->model), model);
}

static void manifest_load_defaults(void) {
    s_um.n_manifest = 0u;
    manifest_add(0x5FC9u, 0x0063u, "km003c", "KM003C");
    manifest_add(0x0483u, 0x5750u, "km001",  "KM001C");
    manifest_add(0x0483u, 0x5F50u, "km001",  "KM001");
    manifest_add(0x0416u, 0x5750u, "km001",  "KM001-Pro");
    manifest_add(0x0416u, 0x5F50u, "km001",  "KM001-Pro");
}

static void manifest_try_load_file(const char *path) {
    int fd = pex_fs_open(path, PEX_FS_READ, NULL, NULL);
    if (fd < 0) { return; }
    int32_t sz = pex_fs_size(fd);
    if (sz <= 0 || sz > 2048) {
        pex_fs_close(fd);
        return;
    }
    char buf[2049];
    int got = pex_fs_read(fd, buf, (size_t)sz, NULL, NULL);
    pex_fs_close(fd);
    if (got <= 0) { return; }
    buf[got] = '\0';

    int n = pex_json_len(buf, "drivers");
    if (n <= 0) { return; }
    for (int i = 0; i < n && i < (int)UM_MAX_MANIFEST; i++) {
        char kp[48], vid_s[16], pid_s[16], drv[24], mdl[24];
        vid_s[0] = pid_s[0] = drv[0] = mdl[0] = '\0';
        pex_snprintf(kp, sizeof(kp), "drivers.%d.vid", i);
        pex_json_str(buf, kp, vid_s, sizeof(vid_s));
        pex_snprintf(kp, sizeof(kp), "drivers.%d.pid", i);
        pex_json_str(buf, kp, pid_s, sizeof(pid_s));
        pex_snprintf(kp, sizeof(kp), "drivers.%d.driver", i);
        pex_json_str(buf, kp, drv, sizeof(drv));
        pex_snprintf(kp, sizeof(kp), "drivers.%d.model", i);
        pex_json_str(buf, kp, mdl, sizeof(mdl));
        uint16_t vid = 0, pid = 0;
        if (parse_hex16(vid_s, &vid) && parse_hex16(pid_s, &pid) && drv[0]) {
            manifest_add(vid, pid, drv, mdl[0] ? mdl : drv);
        }
    }
}

static const um_manifest_t *manifest_match(uint16_t vid, uint16_t pid) {
    for (uint32_t i = 0; i < s_um.n_manifest; i++) {
        if (s_um.manifest[i].vid == vid && s_um.manifest[i].pid == pid) {
            return &s_um.manifest[i];
        }
    }
    return NULL;
}

/* ---- Driver lifecycle management ----------------------------------------- */
static int driver_slot_get(const char *name, int create) {
    if (!name || !name[0]) { return -1; }
    int empty = -1;
    for (int i = 0; i < (int)UM_MAX_DRIVERS; i++) {
        if (s_um.drivers[i].used && strcmp(s_um.drivers[i].name, name) == 0) {
            return i;
        }
        if (!s_um.drivers[i].used && empty < 0) { empty = i; }
    }
    if (!create || empty < 0) { return -1; }
    memset(&s_um.drivers[empty], 0, sizeof(s_um.drivers[empty]));
    s_um.drivers[empty].used = 1u;
    cpy_str(s_um.drivers[empty].name, sizeof(s_um.drivers[empty].name), name);
    return empty;
}

static int is_mod_active(const char *name) {
    char st[16] = "";
    if (pex_bus_mod_state(name, st, sizeof(st)) != PEX_OK) { return 0; }
    return strcmp(st, "running") == 0 || strcmp(st, "exited") == 0;
}

static void driver_ensure_running(int drv_idx) {
    if (drv_idx < 0 || drv_idx >= (int)UM_MAX_DRIVERS || !s_um.drivers[drv_idx].used) { return; }
    um_driver_t *d = &s_um.drivers[drv_idx];
    d->unload_armed = 0u;
    if (!is_mod_active(d->name)) {
        int rc = pex_bus_mod_launch(d->name, NULL);
        if (rc == PEX_OK) {
            pex_log(PEX_LOG_INFO, "usb_meter: launched driver %s", d->name);
        } else {
            pex_log(PEX_LOG_WARN, "usb_meter: failed to launch driver %s (rc=%d)", d->name, rc);
        }
    }
}

static void driver_check_idle(int drv_idx) {
    if (drv_idx < 0 || drv_idx >= (int)UM_MAX_DRIVERS || !s_um.drivers[drv_idx].used) { return; }
    um_driver_t *d = &s_um.drivers[drv_idx];
    if (d->usb_count == 0u && d->reg_count == 0u) {
        if (!d->unload_armed) {
            d->unload_armed = 1u;
            d->unload_at_ms = pex_ms() + UM_UNLOAD_GRACE_MS;
        }
    } else {
        d->unload_armed = 0u;
    }
}

/* Forward declarations */
static void coord_dev_unregister(uint32_t dev_id, uint8_t reason);
static void emit_adc_batch(um_meter_t *m);

static void handle_usb_attach(uint32_t handle, uint16_t vid, uint16_t pid) {
    /* Deduplicate */
    for (uint32_t i = 0; i < UM_MAX_HANDLES; i++) {
        if (s_um.handles[i].used && s_um.handles[i].handle == handle) {
            return;
        }
    }
    const um_manifest_t *mf = manifest_match(vid, pid);
    if (!mf) { return; }
    int drv_idx = driver_slot_get(mf->driver, 1);
    if (drv_idx < 0) { return; }

    for (uint32_t i = 0; i < UM_MAX_HANDLES; i++) {
        if (!s_um.handles[i].used) {
            s_um.handles[i].used = 1u;
            s_um.handles[i].handle = handle;
            s_um.handles[i].vid = vid;
            s_um.handles[i].pid = pid;
            s_um.handles[i].drv_idx = (int8_t)drv_idx;
            s_um.drivers[drv_idx].usb_count++;
            driver_ensure_running(drv_idx);
            s_um.roster_dirty = 1u;
            return;
        }
    }
}

static void handle_usb_detach(uint32_t handle) {
    /* Unregister any meter still bound to this USB handle */
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (s_um.meters[i].in_use && s_um.meters[i].desc.usb_handle == handle) {
            coord_dev_unregister(s_um.meters[i].dev_id, METER_DETACH_UNPLUG);
        }
    }
    for (uint32_t i = 0; i < UM_MAX_HANDLES; i++) {
        if (s_um.handles[i].used && s_um.handles[i].handle == handle) {
            int drv_idx = s_um.handles[i].drv_idx;
            s_um.handles[i].used = 0u;
            if (drv_idx >= 0 && drv_idx < (int)UM_MAX_DRIVERS &&
                s_um.drivers[drv_idx].usb_count > 0u) {
                s_um.drivers[drv_idx].usb_count--;
                driver_check_idle(drv_idx);
            }
            s_um.roster_dirty = 1u;
            return;
        }
    }
}

static void on_usb_event(const pex_usb_event_t *ev, const uint8_t *data, void *arg) {
    (void)data; (void)arg;
    if (!ev || !s_um.running) { return; }
    if (ev->kind == PEX_USB_EV_ATTACH) {
        pex_usb_dev_info_t info;
        memset(&info, 0, sizeof(info));
        if (pex_usb_dev_info(ev->dev_handle, &info) == PEX_USB_OK) {
            handle_usb_attach(info.handle, info.vid, info.pid);
        }
    } else if (ev->kind == PEX_USB_EV_DETACH) {
        handle_usb_detach(ev->dev_handle);
    } else if (ev->kind == PEX_USB_EV_OVER_LIMIT) {
        queue_warn("OVER_LIMIT", "USB device limit exceeded; unplug a device first");
    }
}

static void scan_existing_usb(void) {
    pex_usb_dev_info_t list[UM_MAX_HANDLES];
    int n = pex_usb_list(list, UM_MAX_HANDLES);
    if (n <= 0) { return; }
    for (int i = 0; i < n; i++) {
        handle_usb_attach(list[i].handle, list[i].vid, list[i].pid);
    }
}

/* ---- Meter lookup helpers ------------------------------------------------ */
static um_meter_t *meter_by_id(uint32_t dev_id) {
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (s_um.meters[i].in_use && s_um.meters[i].dev_id == dev_id) {
            return &s_um.meters[i];
        }
    }
    return NULL;
}

static um_meter_t *meter_by_serial(const char *serial) {
    if (serial && serial[0]) {
        for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
            if (s_um.meters[i].in_use && strcmp(s_um.meters[i].desc.serial, serial) == 0) {
                return &s_um.meters[i];
            }
        }
        return NULL;
    }
    /* No serial given: succeed only if exactly one meter is attached */
    um_meter_t *only = NULL;
    uint32_t cnt = 0u;
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (s_um.meters[i].in_use) { only = &s_um.meters[i]; cnt++; }
    }
    return cnt == 1u ? only : NULL;
}

static int sub_matches_meter(const um_meter_t *m) {
    if (!s_um.sub.active) { return 0; }
    if (!s_um.sub.serial[0] || strcmp(s_um.sub.serial, "*") == 0) { return 1; }
    return strcmp(s_um.sub.serial, m->desc.serial) == 0;
}

/* ---- Live boxcar decimator & batch pusher -------------------------------- */
static void emit_adc_batch_cb(void *ctx) {
    emit_adc_batch((um_meter_t *)ctx);
}

static void live_batch_push(um_meter_t *m, uint64_t ts_us, uint32_t seq, const int32_t *vals) {
    uint16_t eff_sps = m->sps;
    if (s_um.sub.max_sps > 0u && (eff_sps == 0u || s_um.sub.max_sps < eff_sps)) {
        eff_sps = s_um.sub.max_sps;
    }
    meter_live_batch_push(&m->batch, m->desc.n_channels, eff_sps,
                          ts_us, seq, vals, emit_adc_batch_cb, m);
}

static void live_decimator_feed(um_meter_t *m, const meter_sample_t *s) {
    if (!sub_matches_meter(m)) { return; }
    uint16_t max_sps = s_um.sub.max_sps ? s_um.sub.max_sps : 1000u;
    uint8_t n_ch = m->desc.n_channels;

    /* Fast path: native meter rate <= subscriber max_sps -> zero decimation */
    if (m->sps > 0u && m->sps <= max_sps) {
        if (m->dec_cnt > 0u) {
            int32_t avg[METER_MAX_CHANNELS];
            for (uint8_t c = 0; c < n_ch; c++) {
                avg[c] = (int32_t)(m->dec_sum[c] / (int64_t)m->dec_cnt);
                m->dec_sum[c] = 0;
            }
            live_batch_push(m, m->dec_last_ts_us, m->batch_seq++, avg);
            m->dec_cnt = 0u;
        }
        live_batch_push(m, s->ts_us, s->seq, s->values);
        return;
    }

    uint64_t bucket_us = 1000000ull / (uint64_t)max_sps;
    if (m->dec_cnt == 0u) {
        m->dec_bucket_t0_us = s->ts_us;
    } else if (s->ts_us >= m->dec_bucket_t0_us + bucket_us) {
        int32_t avg[METER_MAX_CHANNELS];
        for (uint8_t c = 0; c < n_ch; c++) {
            avg[c] = (int32_t)(m->dec_sum[c] / (int64_t)m->dec_cnt);
            m->dec_sum[c] = 0;
        }
        uint64_t mid_ts = m->dec_bucket_t0_us + (m->dec_last_ts_us - m->dec_bucket_t0_us) / 2u;
        live_batch_push(m, mid_ts, m->batch_seq++, avg);
        m->dec_cnt = 0u;
        m->dec_bucket_t0_us = s->ts_us;
    }

    for (uint8_t c = 0; c < n_ch; c++) {
        m->dec_sum[c] += s->values[c];
    }
    m->dec_last_ts_us = s->ts_us;
    m->dec_cnt++;
}

/* ---- Exported Coordinator Vtable (meter_coord_api) ----------------------- */
static int coord_dev_register(const meter_desc_t *desc, meter_ctrl_fn ctrl, void *ctrl_ctx) {
    if (!desc) { return PEX_EINVAL; }
    um_meter_t *slot = NULL;
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (!s_um.meters[i].in_use) { slot = &s_um.meters[i]; break; }
    }
    if (!slot) { return PEX_ENOMEM; }

    memset(slot, 0, sizeof(*slot));
    slot->in_use = 1u;
    slot->dev_id = ++s_um.next_dev_id;
    if (slot->dev_id == 0u) { slot->dev_id = ++s_um.next_dev_id; }
    slot->desc = *desc;
    if (slot->desc.n_channels == 0u) { slot->desc.n_channels = 2u; }
    if (slot->desc.n_channels > METER_MAX_CHANNELS) {
        slot->desc.n_channels = METER_MAX_CHANNELS;
    }
    if (slot->desc.watchdog_ms == 0u) {
        slot->desc.watchdog_ms = UM_DEFAULT_WD_MS;
    }
    slot->ctrl = ctrl;
    slot->ctrl_ctx = ctrl_ctx;
    slot->last_hb_ms = pex_ms();

    int drv_idx = driver_slot_get(slot->desc.driver_name, 1);
    if (drv_idx >= 0) {
        s_um.drivers[drv_idx].reg_count++;
        s_um.drivers[drv_idx].unload_armed = 0u;
    }

    (void)meter_log_stream_open(&s_um.logger, slot->dev_id, &slot->desc);
    if (s_um.logger.cfg.auto_log && !slot->desc.is_bootloader && slot->ctrl) {
        slot->auto_start_pending = 1u;
    }
    s_um.roster_dirty = 1u;
    pex_log(PEX_LOG_INFO, "usb_meter: registered %s (%s) serial=%s dev_id=%u",
            slot->desc.model, slot->desc.driver_name, slot->desc.serial,
            (unsigned)slot->dev_id);
    return (int)slot->dev_id;
}

static void coord_dev_unregister(uint32_t dev_id, uint8_t reason) {
    um_meter_t *m = meter_by_id(dev_id);
    if (!m) { return; }
    pex_log(PEX_LOG_INFO, "usb_meter: unregistered %s serial=%s dev_id=%u reason=%u",
            m->desc.model, m->desc.serial, (unsigned)dev_id, (unsigned)reason);

    int drv_idx = driver_slot_get(m->desc.driver_name, 0);
    meter_log_stream_close(&s_um.logger, dev_id);
    memset(m, 0, sizeof(*m));

    if (drv_idx >= 0 && s_um.drivers[drv_idx].reg_count > 0u) {
        s_um.drivers[drv_idx].reg_count--;
        driver_check_idle(drv_idx);
    }
    s_um.roster_dirty = 1u;
}

static int coord_ingest_samples(uint32_t dev_id, const meter_sample_t *samples, size_t count) {
    um_meter_t *m = meter_by_id(dev_id);
    if (!m || !samples || count == 0u) { return PEX_EINVAL; }

    m->last_hb_ms = pex_ms();
    m->wd_reset_sent = 0u;

    /* Full-rate SD + RAM ring logging (never decimated by client subscribe!) */
    meter_log_push_samples(&s_um.logger, dev_id, samples, count);

    for (size_t i = 0; i < count; i++) {
        m->latest = samples[i];
        m->have_sample = 1u;
        live_decimator_feed(m, &samples[i]);
    }
    return (int)count;
}

static int coord_ingest_pd(uint32_t dev_id, const meter_pd_event_t *ev) {
    um_meter_t *m = meter_by_id(dev_id);
    if (!m || !ev) { return PEX_EINVAL; }

    m->last_hb_ms = pex_ms();
    m->wd_reset_sent = 0u;

    meter_log_push_pd(&s_um.logger, dev_id, ev);

    if (sub_matches_meter(m) && s_um.sub.want_pd) {
        if (m->pd_q_cnt < UM_PD_QUEUE_CAP) {
            uint8_t idx = (uint8_t)((m->pd_q_head + m->pd_q_cnt) % UM_PD_QUEUE_CAP);
            m->pd_q[idx] = *ev;
            m->pd_q_cnt++;
        }
    }
    return PEX_OK;
}

static void coord_heartbeat(uint32_t dev_id) {
    um_meter_t *m = meter_by_id(dev_id);
    if (!m) { return; }
    m->last_hb_ms = pex_ms();
    m->wd_reset_sent = 0u;
}

static void coord_update_state(uint32_t dev_id, uint8_t streaming, uint16_t sps,
                               uint8_t pd_on, int64_t energy_nwh, int64_t charge_nah) {
    um_meter_t *m = meter_by_id(dev_id);
    if (!m) { return; }
    if (m->streaming != streaming || m->sps != sps || m->pd_on != pd_on) {
        s_um.roster_dirty = 1u;
    }
    m->streaming = streaming;
    m->sps = sps;
    m->pd_on = pd_on;
    m->energy_nwh = energy_nwh;
    m->charge_nah = charge_nah;
    m->last_hb_ms = pex_ms();
}

static PEX_PTR_TABLE meter_coord_vtable_t s_coord_vtable = {
    .version        = METER_ABI_VERSION,
    .dev_register   = coord_dev_register,
    .dev_unregister = coord_dev_unregister,
    .ingest_samples = coord_ingest_samples,
    .ingest_pd      = coord_ingest_pd,
    .heartbeat      = coord_heartbeat,
    .update_state   = coord_update_state,
};

const meter_coord_vtable_t *meter_coord_api(void) {
    return &s_coord_vtable;
}
PEX_EXPORT(meter_coord_api);

/* ---- JSON emitters for live events --------------------------------------- */
static void write_meter_schema(pex_jw_t *w, const um_meter_t *m, int full) {
    pex_jw_obj(w, NULL);
    pex_jw_int(w, "dev_id", (int64_t)m->dev_id);
    pex_jw_str(w, "serial", m->desc.serial);
    pex_jw_str(w, "model", m->desc.model);
    pex_jw_str(w, "driver", m->desc.driver_name);
    pex_jw_int(w, "vid", (int64_t)m->desc.vid);
    pex_jw_int(w, "pid", (int64_t)m->desc.pid);
    pex_jw_int(w, "usb_handle", (int64_t)m->desc.usb_handle);
    pex_jw_int(w, "hub_addr", (int64_t)m->desc.hub_addr);
    pex_jw_int(w, "hub_port", (int64_t)m->desc.hub_port);
    pex_jw_bool(w, "is_bootloader", m->desc.is_bootloader);
    pex_jw_int(w, "caps", (int64_t)m->desc.caps);
    pex_jw_bool(w, "streaming", m->streaming);
    pex_jw_int(w, "sps", (int64_t)m->sps);
    pex_jw_bool(w, "pd_on", m->pd_on);
    if (full) {
        if (m->desc.fw_ver[0]) { pex_jw_str(w, "fw_ver", m->desc.fw_ver); }
        if (m->desc.hw_ver[0]) { pex_jw_str(w, "hw_ver", m->desc.hw_ver); }
        pex_jw_int(w, "groups", (int64_t)m->desc.groups);
        pex_jw_int(w, "v_max_mv", (int64_t)m->desc.v_max_mv);
        pex_jw_int(w, "i_max_ma", (int64_t)m->desc.i_max_ma);
        pex_jw_int(w, "p_max_mw", (int64_t)m->desc.p_max_mw);
        pex_jw_int(w, "energy_nwh", m->energy_nwh);
        pex_jw_int(w, "charge_nah", m->charge_nah);
        pex_jw_int(w, "live_drops", (int64_t)m->live_drops);
        pex_jw_arr(w, "rates");
        for (uint8_t i = 0; i < m->desc.n_rates && i < METER_MAX_RATES; i++) {
            pex_jw_int(w, NULL, (int64_t)m->desc.rates[i]);
        }
        pex_jw_end(w);
        pex_jw_arr(w, "channels");
        for (uint8_t c = 0; c < m->desc.n_channels && c < METER_MAX_CHANNELS; c++) {
            const meter_channel_t *ch = &m->desc.channels[c];
            pex_jw_obj(w, NULL);
            pex_jw_str(w, "id", ch->id);
            pex_jw_str(w, "label", ch->label);
            pex_jw_str(w, "unit", ch->unit);
            pex_jw_int(w, "axis", (int64_t)ch->axis);
            pex_jw_int(w, "decimals", (int64_t)ch->decimals);
            pex_jw_int(w, "scale_num", (int64_t)ch->scale_num);
            pex_jw_int(w, "scale_den", (int64_t)ch->scale_den);
            pex_jw_int(w, "color_rgb", (int64_t)ch->color_rgb);
            pex_jw_bool(w, "default_on", ch->default_on);
            pex_jw_end(w);
        }
        pex_jw_end(w);
        if (m->have_sample) {
            pex_jw_obj(w, "latest");
            pex_jw_int(w, "ts_us", (int64_t)m->latest.ts_us);
            pex_jw_int(w, "seq", (int64_t)m->latest.seq);
            pex_jw_arr(w, "values");
            for (uint8_t c = 0; c < m->desc.n_channels; c++) {
                pex_jw_int(w, NULL, (int64_t)m->latest.values[c]);
            }
            pex_jw_end(w);
            pex_jw_end(w);
        }
        meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, m->dev_id);
        if (st) {
            pex_jw_str(w, "log_session_id", st->session_id);
            pex_jw_str(w, "rec_state", rec_state_str(st->rec_state));
            pex_jw_int(w, "log_samples", (int64_t)st->total_samples);
            pex_jw_int(w, "log_bytes", (int64_t)((uint64_t)st->sd_bytes_written + (uint64_t)st->pd_bytes_written));
            pex_jw_int(w, "log_t_start_us", (int64_t)st->first_ts_us);
            pex_jw_int(w, "log_t_end_us", (int64_t)st->last_ts_us);
        }
    }
    pex_jw_end(w);
}

static void emit_roster(void) {
    pex_jw_t w;
    pex_jw_init(&w, s_emit_buf, UM_LIVE_FRAME_MAX);
    pex_jw_obj(&w, NULL);
    pex_jw_arr(&w, "meters");
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (!s_um.meters[i].in_use) { continue; }
        write_meter_schema(&w, &s_um.meters[i], 0);
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) {
        pex_bus_emit("usb_meter.roster", s_emit_buf);
    }
}

static void emit_adc_batch(um_meter_t *m) {
    if (m->batch.pts == 0u || m->batch.len == 0u) { return; }
    uint8_t fmt = (m->batch.fmt == 2u) ? 2u : 1u;
    uint32_t stride = (uint32_t)meter_live_batch_stride(fmt, m->desc.n_channels);
    size_t b64_len = meter_log_b64_encode(m->batch.raw, m->batch.len, s_b64_buf, sizeof(s_b64_buf));
    if (b64_len == 0u) {
        m->live_drops++;
        meter_live_batch_reset(&m->batch);
        return;
    }
    pex_jw_t w;
    pex_jw_init(&w, s_emit_buf, UM_LIVE_FRAME_MAX);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "serial", m->desc.serial);
    pex_jw_int(&w, "dev_id", (int64_t)m->dev_id);
    pex_jw_int(&w, "fmt", (int64_t)fmt);
    pex_jw_int(&w, "n_ch", (int64_t)m->desc.n_channels);
    pex_jw_int(&w, "stride", (int64_t)stride);
    pex_jw_int(&w, "t0_us", (int64_t)m->batch.t0_us);
    if (fmt == 2u) {
        pex_jw_int(&w, "seq0", (int64_t)m->batch.seq0);
    }
    pex_jw_int(&w, "n", (int64_t)m->batch.pts);
    pex_jw_int(&w, "energy_nwh", m->energy_nwh);
    pex_jw_int(&w, "charge_nah", m->charge_nah);
    pex_jw_str(&w, "b64", s_b64_buf);
    pex_jw_end(&w);
    int len = pex_jw_finish(&w);
    if (len > 0 && (size_t)len <= UM_LIVE_FRAME_MAX) {
        if (pex_bus_emit("usb_meter.adc", s_emit_buf) != PEX_OK) {
            m->live_drops++;
        }
    } else {
        m->live_drops++;
    }
    meter_live_batch_reset(&m->batch);
    m->last_adc_emit_ms = pex_ms();
}

static void emit_readout(um_meter_t *m) {
    if (!m->have_sample) { return; }
    pex_jw_t w;
    pex_jw_init(&w, s_emit_buf, UM_LIVE_FRAME_MAX);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "serial", m->desc.serial);
    pex_jw_int(&w, "dev_id", (int64_t)m->dev_id);
    pex_jw_int(&w, "ts_us", (int64_t)m->latest.ts_us);
    pex_jw_int(&w, "seq", (int64_t)m->latest.seq);
    pex_jw_bool(&w, "streaming", m->streaming);
    pex_jw_int(&w, "sps", (int64_t)m->sps);
    pex_jw_bool(&w, "pd_on", m->pd_on);
    pex_jw_int(&w, "energy_nwh", m->energy_nwh);
    pex_jw_int(&w, "charge_nah", m->charge_nah);
    pex_jw_arr(&w, "values");
    for (uint8_t c = 0; c < m->desc.n_channels; c++) {
        pex_jw_int(&w, NULL, (int64_t)m->latest.values[c]);
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) {
        pex_bus_emit("usb_meter.readout", s_emit_buf);
    }
    m->last_readout_ms = pex_ms();
}

static void emit_pd_batch(um_meter_t *m) {
    if (m->pd_q_cnt == 0u) { return; }
    pex_jw_t w;
    pex_jw_init(&w, s_emit_buf, UM_LIVE_FRAME_MAX);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "serial", m->desc.serial);
    pex_jw_int(&w, "dev_id", (int64_t)m->dev_id);
    pex_jw_arr(&w, "events");
    uint8_t sent = 0u;
    while (m->pd_q_cnt > 0u) {
        /* Estimate worst-case entry size (~200 B); stop before 1400 B cap */
        if (w.len + 220u >= UM_LIVE_FRAME_MAX && sent > 0u) { break; }
        const meter_pd_event_t *ev = &m->pd_q[m->pd_q_head];
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "ts_us", (int64_t)ev->ts_us);
        pex_jw_int(&w, "meter_ms", (int64_t)ev->meter_ms);
        pex_jw_int(&w, "kind", (int64_t)ev->kind);
        pex_jw_int(&w, "sop", (int64_t)ev->sop);
        pex_jw_int(&w, "cc_pin", (int64_t)ev->cc_pin);
        pex_jw_bool(&w, "tx", ev->tx);
        uint16_t dl = ev->data_len <= sizeof(ev->data) ? ev->data_len : (uint16_t)sizeof(ev->data);
        pex_jw_int(&w, "data_len", (int64_t)dl);
        if (dl > 0u) { pex_jw_hex(&w, "data_hex", ev->data, dl); }
        pex_jw_end(&w);
        m->pd_q_head = (uint8_t)((m->pd_q_head + 1u) % UM_PD_QUEUE_CAP);
        m->pd_q_cnt--;
        sent++;
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    if (sent > 0u && pex_jw_finish(&w) > 0) {
        pex_bus_emit("usb_meter.pd", s_emit_buf);
    }
}

/* ---- Async SD file query state machine (emits usb_meter.log_chunk) ------- */
static void qjob_abort(int err_rc) {
    um_qjob_t *q = &s_um.qjob;
    if (q->fd >= 0) {
        pex_fs_close(q->fd);
        q->fd = -1;
    }
    pex_jw_t w;
    pex_jw_init(&w, s_emit_buf, UM_QUERY_FRAME_MAX);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "query_id", (int64_t)q->query_id);
    pex_jw_str(&w, "serial", q->serial);
    pex_jw_str(&w, "session_id", q->session_id);
    pex_jw_int(&w, "error", (int64_t)err_rc);
    pex_jw_bool(&w, "done", 1);
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) {
        pex_bus_emit("usb_meter.log_chunk", s_emit_buf);
    }
    q->state = QJOB_IDLE;
}

static void qjob_emit_mlog_result(void) {
    um_qjob_t *q = &s_um.qjob;
    if (q->fd >= 0) { pex_fs_close(q->fd); q->fd = -1; }
    size_t b64_len = meter_log_b64_encode(q->out.res.raw, q->out.res.raw_len, s_b64_buf, sizeof(s_b64_buf));
    pex_jw_t w;
    pex_jw_init(&w, s_emit_buf, UM_QUERY_FRAME_MAX);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "query_id", (int64_t)q->query_id);
    pex_jw_str(&w, "serial", q->serial);
    pex_jw_str(&w, "session_id", q->session_id);
    pex_jw_int(&w, "n_ch", (int64_t)q->out.res.n_channels);
    pex_jw_int(&w, "stride", (int64_t)(12u + 4u * (uint32_t)q->out.res.n_channels));
    pex_jw_int(&w, "t0_us", (int64_t)q->out.res.t0_us);
    pex_jw_int(&w, "t_start_us", (int64_t)q->out.res.t_start_us);
    pex_jw_int(&w, "t_end_us", (int64_t)q->out.res.t_end_us);
    pex_jw_int(&w, "n", (int64_t)q->out.res.n_points);
    pex_jw_int(&w, "total", (int64_t)q->out.res.total_records);
    pex_jw_int(&w, "decimate", (int64_t)q->out.res.stride_records);
    pex_jw_int(&w, "cursor_next", (int64_t)q->out.res.cursor_next);
    pex_jw_bool(&w, "done", q->out.res.done);
    pex_jw_str(&w, "b64", b64_len ? s_b64_buf : "");
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) {
        pex_bus_emit("usb_meter.log_chunk", s_emit_buf);
    }
    q->state = QJOB_IDLE;
}

static void qjob_cb(void *arg, int rc);
static void qjob_dispatch(int rc) {
    if (rc == PEX_EPENDING) { return; }
    qjob_cb(NULL, rc);
}

static int any_meter_streaming(void) {
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (s_um.meters[i].in_use && s_um.meters[i].streaming) { return 1; }
    }
    return 0;
}

static int qjob_should_yield(um_qjob_t *q) {
    q->step_budget++;
    if (meter_log_has_urgent_write(&s_um.logger)) { return 1; }
    if (any_meter_streaming() && q->step_budget >= 4u) { return 1; }
    return 0;
}

static void qjob_next_seek(um_qjob_t *q, um_qjob_state_t next_state, uint32_t off) {
    if (qjob_should_yield(q)) {
        q->yield_resume_state = next_state;
        q->yield_seek_off = off;
        q->yield_op = 1u;
        q->step_budget = 0u;
        q->state = QJOB_YIELDED;
        return;
    }
    q->state = next_state;
    qjob_dispatch(pex_fs_seek(q->fd, off, qjob_cb, NULL));
}

static void qjob_next_read(um_qjob_t *q, um_qjob_state_t next_state, size_t len) {
    if (qjob_should_yield(q)) {
        q->yield_resume_state = next_state;
        q->yield_read_len = len;
        q->yield_op = 2u;
        q->step_budget = 0u;
        q->state = QJOB_YIELDED;
        return;
    }
    q->state = next_state;
    qjob_dispatch(pex_fs_read(q->fd, q->io_buf, len, qjob_cb, NULL));
}

static void qjob_resume(um_qjob_t *q) {
    if (q->state != QJOB_YIELDED) { return; }
    uint8_t op = q->yield_op;
    q->yield_op = 0u;
    q->step_budget = 0u;
    q->state = q->yield_resume_state;
    if (op == 1u) {
        qjob_dispatch(pex_fs_seek(q->fd, q->yield_seek_off, qjob_cb, NULL));
    } else if (op == 2u) {
        qjob_dispatch(pex_fs_read(q->fd, q->io_buf, q->yield_read_len, qjob_cb, NULL));
    }
}

/* Serialize PD events into `arr_buf` as a JSON array `[...]`, stopping cleanly
 * before exceeding `arr_cap` so the caller can compute exact `cursor_next` and
 * `done` AFTER serialization without ever silently dropping an event. */
static uint8_t serialize_pd_events_json(const meter_pd_event_t *events, uint8_t n_events,
                                        char *arr_buf, size_t arr_cap) {
    pex_jw_t w;
    pex_jw_init(&w, arr_buf, arr_cap);
    pex_jw_arr(&w, NULL);
    uint8_t emitted = 0u;
    for (uint8_t i = 0; i < n_events; i++) {
        const meter_pd_event_t *ev = &events[i];
        uint16_t dl = ev->data_len <= sizeof(ev->data) ? ev->data_len : (uint16_t)sizeof(ev->data);
        /* Worst-case serialized entry length: ~144 B + 2 * dl hex bytes + closing "]" */
        size_t need = 152u + (size_t)dl * 2u;
        if (w.len + need >= arr_cap && emitted > 0u) { break; }
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "ts_us", (int64_t)ev->ts_us);
        pex_jw_int(&w, "meter_ms", (int64_t)ev->meter_ms);
        pex_jw_int(&w, "kind", (int64_t)ev->kind);
        pex_jw_int(&w, "sop", (int64_t)ev->sop);
        pex_jw_int(&w, "cc_pin", (int64_t)ev->cc_pin);
        pex_jw_bool(&w, "tx", ev->tx);
        pex_jw_int(&w, "data_len", (int64_t)dl);
        if (dl > 0u) { pex_jw_hex(&w, "data_hex", ev->data, dl); }
        pex_jw_end(&w);
        if (w.err) { break; }
        emitted++;
    }
    pex_jw_end(&w);
    if (pex_jw_finish(&w) <= 0) {
        cpy_str(arr_buf, arr_cap, "[]");
        return 0u;
    }
    return emitted;
}

static void qjob_emit_mpd_result(um_qjob_t *q) {
    if (q->fd >= 0) { pex_fs_close(q->fd); q->fd = -1; }
    int is_filt = (q->t_start_us != 0u || q->t_end_us != 0u);
    size_t env_est = 140u + strlen(q->serial) + strlen(q->session_id);
    size_t arr_cap = (UM_QUERY_FRAME_MAX > env_est) ? (UM_QUERY_FRAME_MAX - env_est) : 256u;
    if (arr_cap > sizeof(s_b64_buf)) { arr_cap = sizeof(s_b64_buf); }
    uint8_t emitted = serialize_pd_events_json(q->out.pd_res.events,
                                               q->out.pd_res.n_events,
                                               s_b64_buf, arr_cap);
    uint32_t total_ev = is_filt ? q->pd_matched : q->total_recs;
    int has_more = 0;
    if (!is_filt) {
        has_more = (q->cursor + (uint32_t)emitted < q->total_recs);
    } else {
        has_more = (emitted < q->out.pd_res.n_events) ||
                   (q->pd_matched > q->cursor + (uint32_t)emitted);
    }
    uint32_t cur_next = has_more ? (q->cursor + (uint32_t)emitted) : 0u;
    uint8_t is_done = has_more ? 0u : 1u;

    pex_jw_t w;
    pex_jw_init(&w, s_emit_buf, UM_QUERY_FRAME_MAX);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "query_id", (int64_t)q->query_id);
    pex_jw_str(&w, "serial", q->serial);
    pex_jw_str(&w, "session_id", q->session_id);
    pex_jw_int(&w, "total", (int64_t)total_ev);
    pex_jw_int(&w, "cursor_next", (int64_t)cur_next);
    pex_jw_bool(&w, "done", is_done);
    pex_jw_raw(&w, "events", s_b64_buf);
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) { pex_bus_emit("usb_meter.pd_chunk", s_emit_buf); }
    q->state = QJOB_IDLE;
}

static void qjob_mlog_start_bsearch_lo(um_qjob_t *q) {
    q->bs_lo = 0u;
    q->bs_hi = q->total_recs;
    q->bs_mid = q->bs_lo + ((q->bs_hi - q->bs_lo) >> 1);
    uint32_t off = (uint32_t)q->hdr.mlog.hdr_size + q->bs_mid * (uint32_t)q->hdr.mlog.rec_size;
    qjob_next_seek(q, QJOB_MLOG_BS_LO_SEEK, off);
}

static void qjob_mlog_start_bsearch_hi(um_qjob_t *q) {
    q->bs_lo = q->range_lo;
    q->bs_hi = q->total_recs;
    q->bs_mid = q->bs_lo + ((q->bs_hi - q->bs_lo) >> 1);
    uint32_t off = (uint32_t)q->hdr.mlog.hdr_size + q->bs_mid * (uint32_t)q->hdr.mlog.rec_size;
    qjob_next_seek(q, QJOB_MLOG_BS_HI_SEEK, off);
}

static void qjob_mlog_start_read(um_qjob_t *q) {
    uint32_t range_n = (q->range_hi > q->range_lo) ? (q->range_hi - q->range_lo) : 0u;
    q->out.res.total_records = range_n;
    q->pos = (q->cursor >= q->range_lo) ? q->cursor : q->range_lo;
    if (range_n == 0u || q->pos >= q->range_hi) {
        q->out.res.done = 1u;
        q->out.res.cursor_next = 0u;
        qjob_emit_mlog_result();
        return;
    }
    uint32_t mp = q->max_points ? q->max_points : 128u;
    q->stride = (range_n > mp) ? ((range_n + mp - 1u) / mp) : 1u;
    q->out.res.stride_records = q->stride;
    q->bucket_k = 0u;
    memset(q->bucket_sum, 0, sizeof(q->bucket_sum));
    uint32_t off = (uint32_t)q->hdr.mlog.hdr_size + q->pos * (uint32_t)q->hdr.mlog.rec_size;
    if (q->stride >= 8u) {
        /* O(max_per_page) direct stride-seek instead of linearly scanning whole file */
        qjob_next_seek(q, QJOB_MLOG_STRIDE_SEEK, off);
    } else {
        qjob_next_seek(q, QJOB_MLOG_SEEK, off);
    }
}

static void qjob_cb(void *arg, int rc) {
    (void)arg;
    um_qjob_t *q = &s_um.qjob;
    switch (q->state) {
    case QJOB_MLOG_OPEN:
        if (rc < 0) { qjob_abort(rc); return; }
        q->fd = rc;
        {
            int32_t sz = pex_fs_size(q->fd);
            if (sz < (int32_t)sizeof(mlog_file_hdr_t)) { qjob_abort(PEX_EFORMAT); return; }
            q->file_size = (uint32_t)sz;
        }
        q->state = QJOB_MLOG_HDR;
        qjob_dispatch(pex_fs_read(q->fd, &q->hdr.mlog, sizeof(q->hdr.mlog), qjob_cb, NULL));
        return;

    case QJOB_MLOG_HDR:
        if (rc < (int)sizeof(mlog_file_hdr_t) || q->hdr.mlog.magic != MLOG_MAGIC ||
            q->hdr.mlog.n_channels == 0u || q->hdr.mlog.n_channels > METER_MAX_CHANNELS ||
            q->hdr.mlog.rec_size != meter_log_record_size((uint8_t)q->hdr.mlog.n_channels)) {
            qjob_abort(PEX_EFORMAT);
            return;
        }
        q->total_recs = (q->file_size - (uint32_t)q->hdr.mlog.hdr_size) / (uint32_t)q->hdr.mlog.rec_size;
        memset(&q->out.res, 0, sizeof(q->out.res));
        q->out.res.n_channels = (uint8_t)q->hdr.mlog.n_channels;
        q->out.res.total_records = q->total_recs;
        q->range_lo = 0u;
        q->range_hi = q->total_recs;
        if (q->total_recs == 0u) {
            q->out.res.done = 1u;
            qjob_emit_mlog_result();
            return;
        }
        if (q->t_start_us > 0u) {
            qjob_mlog_start_bsearch_lo(q);
            return;
        }
        if (q->t_end_us > 0u) {
            qjob_mlog_start_bsearch_hi(q);
            return;
        }
        qjob_mlog_start_read(q);
        return;

    case QJOB_MLOG_BS_LO_SEEK:
        if (rc < 0) { qjob_abort(rc); return; }
        qjob_next_read(q, QJOB_MLOG_BS_LO_READ, (size_t)q->hdr.mlog.rec_size);
        return;

    case QJOB_MLOG_BS_LO_READ: {
        if (rc < (int)q->hdr.mlog.rec_size) { qjob_abort(PEX_EIO); return; }
        meter_sample_t s;
        meter_log_unpack_sample(q->io_buf, (uint8_t)q->hdr.mlog.n_channels, &s);
        if (s.ts_us < q->t_start_us) {
            q->bs_lo = q->bs_mid + 1u;
        } else {
            q->bs_hi = q->bs_mid;
        }
        if (q->bs_lo < q->bs_hi) {
            q->bs_mid = q->bs_lo + ((q->bs_hi - q->bs_lo) >> 1);
            uint32_t off = (uint32_t)q->hdr.mlog.hdr_size + q->bs_mid * (uint32_t)q->hdr.mlog.rec_size;
            qjob_next_seek(q, QJOB_MLOG_BS_LO_SEEK, off);
            return;
        }
        q->range_lo = q->bs_lo;
        if (q->t_end_us > 0u && q->range_lo < q->total_recs) {
            qjob_mlog_start_bsearch_hi(q);
            return;
        }
        qjob_mlog_start_read(q);
        return;
    }

    case QJOB_MLOG_BS_HI_SEEK:
        if (rc < 0) { qjob_abort(rc); return; }
        qjob_next_read(q, QJOB_MLOG_BS_HI_READ, (size_t)q->hdr.mlog.rec_size);
        return;

    case QJOB_MLOG_BS_HI_READ: {
        if (rc < (int)q->hdr.mlog.rec_size) { qjob_abort(PEX_EIO); return; }
        meter_sample_t s;
        meter_log_unpack_sample(q->io_buf, (uint8_t)q->hdr.mlog.n_channels, &s);
        if (s.ts_us <= q->t_end_us) {
            q->bs_lo = q->bs_mid + 1u;
        } else {
            q->bs_hi = q->bs_mid;
        }
        if (q->bs_lo < q->bs_hi) {
            q->bs_mid = q->bs_lo + ((q->bs_hi - q->bs_lo) >> 1);
            uint32_t off = (uint32_t)q->hdr.mlog.hdr_size + q->bs_mid * (uint32_t)q->hdr.mlog.rec_size;
            qjob_next_seek(q, QJOB_MLOG_BS_HI_SEEK, off);
            return;
        }
        q->range_hi = q->bs_lo;
        qjob_mlog_start_read(q);
        return;
    }

    case QJOB_MLOG_STRIDE_SEEK:
        if (rc < 0) { qjob_abort(rc); return; }
        qjob_next_read(q, QJOB_MLOG_STRIDE_READ, (size_t)q->hdr.mlog.rec_size);
        return;

    case QJOB_MLOG_STRIDE_READ: {
        uint32_t rsz = q->hdr.mlog.rec_size;
        uint8_t n_ch = (uint8_t)q->hdr.mlog.n_channels;
        if (rc < (int)rsz) {
            q->out.res.done = 1u;
            q->out.res.cursor_next = 0u;
            qjob_emit_mlog_result();
            return;
        }
        meter_sample_t s;
        meter_log_unpack_sample(q->io_buf, n_ch, &s);
        uint32_t pt_bytes = 12u + 4u * (uint32_t)n_ch;
        uint32_t max_per_page = (uint32_t)(sizeof(q->out.res.raw) / pt_bytes);
        if (q->max_points && max_per_page > q->max_points) { max_per_page = q->max_points; }

        if (q->out.res.n_points == 0u) {
            q->out.res.t0_us = s.ts_us;
            q->out.res.t_start_us = s.ts_us;
        }
        q->out.res.t_end_us = s.ts_us;
        uint8_t *p = q->out.res.raw + q->out.res.raw_len;
        wr_u64_le(p, s.ts_us);
        wr_u32_le(p + 8, s.seq);
        p += 12;
        for (uint8_t c = 0; c < n_ch; c++) {
            wr_u32_le(p, (uint32_t)s.values[c]);
            p += 4;
        }
        q->out.res.raw_len = (uint16_t)(q->out.res.raw_len + pt_bytes);
        q->out.res.n_points++;
        q->pos += q->stride;

        if (q->pos >= q->range_hi || q->out.res.n_points >= max_per_page) {
            q->out.res.done = (q->pos >= q->range_hi) ? 1u : 0u;
            q->out.res.cursor_next = q->out.res.done ? 0u : q->pos;
            qjob_emit_mlog_result();
            return;
        }
        uint32_t off = (uint32_t)q->hdr.mlog.hdr_size + q->pos * rsz;
        qjob_next_seek(q, QJOB_MLOG_STRIDE_SEEK, off);
        return;
    }

    case QJOB_MLOG_SEEK:
        if (rc < 0) { qjob_abort(rc); return; }
        {
            uint32_t rsz = q->hdr.mlog.rec_size;
            uint32_t max_r = (uint32_t)(sizeof(q->io_buf) / rsz);
            uint32_t rem = q->range_hi - q->pos;
            uint32_t want = rem < max_r ? rem : max_r;
            qjob_next_read(q, QJOB_MLOG_READ, (size_t)want * rsz);
        }
        return;

    case QJOB_MLOG_READ: {
        if (rc <= 0) { q->out.res.done = 1u; qjob_emit_mlog_result(); return; }
        uint32_t rsz = q->hdr.mlog.rec_size;
        uint8_t n_ch = (uint8_t)q->hdr.mlog.n_channels;
        uint32_t got_recs = (uint32_t)rc / rsz;
        uint32_t pt_bytes = 12u + 4u * (uint32_t)n_ch;
        uint32_t max_per_page = (uint32_t)(sizeof(q->out.res.raw) / pt_bytes);
        if (q->max_points && max_per_page > q->max_points) { max_per_page = q->max_points; }

        for (uint32_t i = 0; i < got_recs && q->out.res.n_points < max_per_page && q->pos < q->range_hi; i++) {
            meter_sample_t s;
            meter_log_unpack_sample(q->io_buf + (size_t)i * rsz, n_ch, &s);
            q->pos++;
            if (q->t_start_us && s.ts_us < q->t_start_us) { continue; }
            if (q->t_end_us && s.ts_us > q->t_end_us) { q->pos = q->range_hi; break; }
            if (q->bucket_k == q->stride / 2u || q->bucket_k == 0u) { q->bucket_ts = s.ts_us; }
            for (uint8_t c = 0; c < n_ch; c++) { q->bucket_sum[c] += s.values[c]; }
            q->bucket_k++;
            if (q->bucket_k >= q->stride || q->pos >= q->range_hi) {
                if (q->out.res.n_points == 0u) {
                    q->out.res.t0_us = q->bucket_ts;
                    q->out.res.t_start_us = q->bucket_ts;
                }
                q->out.res.t_end_us = q->bucket_ts;
                uint8_t *p = q->out.res.raw + q->out.res.raw_len;
                wr_u64_le(p, q->bucket_ts);
                wr_u32_le(p + 8, q->pos);
                p += 12;
                for (uint8_t c = 0; c < n_ch; c++) {
                    int32_t avg = (int32_t)(q->bucket_sum[c] / (int64_t)q->bucket_k);
                    wr_u32_le(p, (uint32_t)avg); p += 4;
                    q->bucket_sum[c] = 0;
                }
                q->out.res.raw_len = (uint16_t)(q->out.res.raw_len + pt_bytes);
                q->out.res.n_points++;
                q->bucket_k = 0u;
            }
        }
        if (q->pos >= q->range_hi || q->out.res.n_points >= max_per_page) {
            q->out.res.done = (q->pos >= q->range_hi) ? 1u : 0u;
            q->out.res.cursor_next = q->out.res.done ? 0u : q->pos;
            qjob_emit_mlog_result();
            return;
        }
        /* Continue reading next chunk */
        uint32_t max_r = (uint32_t)(sizeof(q->io_buf) / rsz);
        uint32_t rem = q->range_hi - q->pos;
        uint32_t want = rem < max_r ? rem : max_r;
        qjob_next_read(q, QJOB_MLOG_READ, (size_t)want * rsz);
        return;
    }

    case QJOB_MPD_OPEN:
        if (rc < 0) { qjob_abort(rc); return; }
        q->fd = rc;
        {
            int32_t sz = pex_fs_size(q->fd);
            if (sz < (int32_t)sizeof(mpd_file_hdr_t)) { qjob_abort(PEX_EFORMAT); return; }
            q->file_size = (uint32_t)sz;
        }
        q->state = QJOB_MPD_HDR;
        qjob_dispatch(pex_fs_read(q->fd, &q->hdr.mpd, sizeof(q->hdr.mpd), qjob_cb, NULL));
        return;

    case QJOB_MPD_HDR:
        if (rc < (int)sizeof(mpd_file_hdr_t) || q->hdr.mpd.magic != MPD_MAGIC ||
            q->hdr.mpd.rec_size != sizeof(meter_pd_event_t)) {
            qjob_abort(PEX_EFORMAT);
            return;
        }
        q->total_recs = (q->file_size - (uint32_t)q->hdr.mpd.hdr_size) / (uint32_t)q->hdr.mpd.rec_size;
        memset(&q->out.pd_res, 0, sizeof(q->out.pd_res));
        q->out.pd_res.total_events = q->total_recs;
        q->pd_matched = 0u;
        q->pos = (q->t_start_us == 0u && q->t_end_us == 0u) ? q->cursor : 0u;
        if (q->pos >= q->total_recs) {
            q->out.pd_res.done = 1u;
            qjob_emit_mpd_result(q);
            return;
        }
        qjob_next_seek(q, QJOB_MPD_SEEK,
                       (uint32_t)q->hdr.mpd.hdr_size + q->pos * (uint32_t)q->hdr.mpd.rec_size);
        return;

    case QJOB_MPD_SEEK:
        if (rc < 0) { qjob_abort(rc); return; }
        qjob_next_read(q, QJOB_MPD_READ, sizeof(meter_pd_event_t));
        return;

    case QJOB_MPD_READ: {
        uint8_t page_cap = (q->max_points == 0u || q->max_points > 6u) ? 6u : (uint8_t)q->max_points;
        int filtered = (q->t_start_us != 0u || q->t_end_us != 0u);
        if (rc >= (int)sizeof(meter_pd_event_t)) {
            meter_pd_event_t ev;
            memcpy(&ev, q->io_buf, sizeof(ev));
            q->pos++;
            int ok = 1;
            if (q->t_start_us && ev.ts_us < q->t_start_us) { ok = 0; }
            if (q->t_end_us && ev.ts_us > q->t_end_us) { ok = 0; q->pos = q->total_recs; }
            if (ok) {
                if (!filtered) {
                    if (q->out.pd_res.n_events < page_cap) {
                        q->out.pd_res.events[q->out.pd_res.n_events++] = ev;
                    }
                } else {
                    if (q->pd_matched >= q->cursor && q->out.pd_res.n_events < page_cap) {
                        q->out.pd_res.events[q->out.pd_res.n_events++] = ev;
                    }
                    q->pd_matched++;
                }
            }
            int keep_reading = 0;
            if (q->pos < q->total_recs) {
                if (!filtered) {
                    keep_reading = (q->out.pd_res.n_events < page_cap);
                } else {
                    /* Read until page is full plus one lookahead match so done/cursor_next are exact */
                    keep_reading = (q->pd_matched <= q->cursor + (uint32_t)page_cap);
                }
            }
            if (keep_reading) {
                qjob_next_read(q, QJOB_MPD_READ, sizeof(meter_pd_event_t));
                return;
            }
        }
        qjob_emit_mpd_result(q);
        return;
    }

    default:
        q->state = QJOB_IDLE;
        return;
    }
}

/* ---- Periodic cooperative tick (20 ms / 50 Hz) --------------------------- */
static int um_tick(void *arg) {
    (void)arg;
    if (!s_um.running) { return PEX_TASK_DONE; }

    uint32_t now = pex_ms();

    /* 1. Strict live-write priority: ALWAYS pump meter_log_poll() BEFORE
     * starting or resuming any SD read query job. */
    int qjob_in_flight = (s_um.qjob.state != QJOB_IDLE &&
                          s_um.qjob.state != QJOB_MLOG_QUEUED &&
                          s_um.qjob.state != QJOB_MPD_QUEUED &&
                          s_um.qjob.state != QJOB_YIELDED);
    if (!qjob_in_flight) {
        meter_log_poll(&s_um.logger);
    }
    if (s_um.logger.io_state == MLOG_IO_IDLE &&
        !meter_log_has_urgent_write(&s_um.logger)) {
        if (s_um.qjob.state == QJOB_YIELDED) {
            qjob_resume(&s_um.qjob);
        } else if (s_um.qjob.state == QJOB_MLOG_QUEUED) {
            s_um.qjob.step_budget = 0u;
            s_um.qjob.state = QJOB_MLOG_OPEN;
            qjob_dispatch(pex_fs_open(s_um.qjob.path, PEX_FS_READ, qjob_cb, NULL));
        } else if (s_um.qjob.state == QJOB_MPD_QUEUED) {
            s_um.qjob.step_budget = 0u;
            s_um.qjob.state = QJOB_MPD_OPEN;
            qjob_dispatch(pex_fs_open(s_um.qjob.path, PEX_FS_READ, qjob_cb, NULL));
        }
    }

    /* 2. Emit deferred roster / warning events */
    if (s_um.roster_dirty) {
        s_um.roster_dirty = 0u;
        emit_roster();
    }
    if (s_um.warn_pending) {
        s_um.warn_pending = 0u;
        pex_jw_t w;
        pex_jw_init(&w, s_emit_buf, UM_LIVE_FRAME_MAX);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "code", s_um.warn_code);
        pex_jw_str(&w, "msg", s_um.warn_msg);
        pex_jw_end(&w);
        if (pex_jw_finish(&w) > 0) { pex_bus_emit("usb_meter.warn", s_emit_buf); }
    }

    /* 3. Subscription lease expiry */
    if (s_um.sub.active && (int32_t)(now - s_um.sub.expires_ms) >= 0) {
        s_um.sub.active = 0u;
    }

    /* 4. Per-meter watchdog + live batch / readout / PD emit */
    uint32_t batch_ms = (s_um.sub.active && s_um.sub.batch_hz > 0u)
                            ? (1000u / (uint32_t)s_um.sub.batch_hz)
                            : 50u;
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        um_meter_t *m = &s_um.meters[i];
        if (!m->in_use) { continue; }

        /* Deferred auto-start for freshly registered meters when auto_log is enabled */
        if (m->auto_start_pending) {
            m->auto_start_pending = 0u;
            if (s_um.logger.cfg.auto_log && !m->desc.is_bootloader &&
                !m->streaming && !m->user_stopped && m->ctrl) {
                uint16_t target_sps = pick_closest_rate(&m->desc, s_um.logger.cfg.default_sps);
                char pbuf[32], tmp[64];
                tmp[0] = '\0';
                pex_snprintf(pbuf, sizeof(pbuf), "{\"sps\":%u}", (unsigned)target_sps);
                int rc = m->ctrl(m->ctrl_ctx, m->dev_id, METER_CMD_START, (uint32_t)target_sps,
                                 pbuf, tmp, sizeof(tmp));
                pex_log(PEX_LOG_INFO, "usb_meter: auto-start %s at %u sps (rc=%d)",
                        m->desc.serial, (unsigned)target_sps, rc);
            }
        }

        /* Watchdog check */
        uint32_t wd = m->desc.watchdog_ms ? m->desc.watchdog_ms : UM_DEFAULT_WD_MS;
        if ((now - m->last_hb_ms) >= wd) {
            if (!m->wd_reset_sent) {
                m->wd_reset_sent = 1u;
                m->last_hb_ms = now;
                pex_log(PEX_LOG_WARN, "usb_meter: watchdog resetting %s (handle=%u)",
                        m->desc.serial, (unsigned)m->desc.usb_handle);
                if (m->desc.usb_handle != 0u) {
                    (void)pex_usb_reset_device(m->desc.usb_handle);
                }
                queue_warn("WATCHDOG_RESET", "Unresponsive meter reset issued");
            } else {
                pex_log(PEX_LOG_ERR, "usb_meter: watchdog evicting unresponsive %s",
                        m->desc.serial);
                uint32_t id = m->dev_id;
                coord_dev_unregister(id, METER_DETACH_UNRESPONSIVE);
                queue_warn("WATCHDOG_EVICT", "Unresponsive meter evicted");
                continue;
            }
        }

        /* Live emits for subscribed clients */
        if (sub_matches_meter(m)) {
            uint16_t pt_sz = meter_live_batch_stride(m->batch.fmt, m->desc.n_channels);
            if (m->batch.pts > 0u &&
                ((now - m->last_adc_emit_ms) >= batch_ms ||
                 m->batch.len + pt_sz > UM_LIVE_RAW_CAP)) {
                emit_adc_batch(m);
            }
            if (m->have_sample && (now - m->last_readout_ms) >= UM_READOUT_MS) {
                emit_readout(m);
            }
            if (m->pd_q_cnt > 0u) {
                emit_pd_batch(m);
            }
        }
    }

    /* 5. Grace-debounce auto-unload of idle drivers (3 s with 0 active devices) */
    for (int i = 0; i < (int)UM_MAX_DRIVERS; i++) {
        um_driver_t *d = &s_um.drivers[i];
        if (!d->used || !d->unload_armed) { continue; }
        if (d->usb_count > 0u || d->reg_count > 0u) {
            d->unload_armed = 0u;
            continue;
        }
        if ((int32_t)(now - d->unload_at_ms) >= 0) {
            d->unload_armed = 0u;
            if (is_mod_active(d->name)) {
                int rc = pex_bus_mod_stop(d->name, 1);
                pex_log(PEX_LOG_INFO, "usb_meter: unloaded idle driver %s (rc=%d)", d->name, rc);
            }
        }
    }

    return PEX_TASK_AGAIN;
}

/* ---- JSON-RPC bus op helpers --------------------------------------------- */
static int reply_err(char *reply, size_t cap, const char *err, const char *msg) {
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "error", err);
    pex_jw_str(&w, "message", msg);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 1. usb_meter.status */
static int op_status(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    pex_usb_host_info_t hinfo;
    memset(&hinfo, 0, sizeof(hinfo));
    (void)pex_usb_host_info(&hinfo);

    pex_fs_media_t med;
    memset(&med, 0, sizeof(med));
    (void)pex_fs_media(&med);

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);

    /* Connected meters */
    pex_jw_arr(&w, "meters");
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (s_um.meters[i].in_use) {
            write_meter_schema(&w, &s_um.meters[i], 1);
        }
    }
    pex_jw_end(&w);

    /* Loaded / tracked drivers */
    pex_jw_arr(&w, "drivers");
    for (int i = 0; i < (int)UM_MAX_DRIVERS; i++) {
        const um_driver_t *d = &s_um.drivers[i];
        if (!d->used) { continue; }
        char st[16] = "unloaded";
        (void)pex_bus_mod_state(d->name, st, sizeof(st));
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "name", d->name);
        pex_jw_str(&w, "state", st);
        pex_jw_int(&w, "usb_count", (int64_t)d->usb_count);
        pex_jw_int(&w, "reg_count", (int64_t)d->reg_count);
        pex_jw_bool(&w, "unload_armed", d->unload_armed);
        pex_jw_end(&w);
    }
    pex_jw_end(&w);

    /* SD logging status */
    pex_jw_obj(&w, "sd");
    pex_jw_str(&w, "state", med.sd_state[0] ? med.sd_state : "none");
    pex_jw_bool(&w, "auto_log", s_um.logger.cfg.auto_log);
    pex_jw_bool(&w, "ram_only", s_um.logger.cfg.ram_only);
    pex_jw_int(&w, "quota_mb", (int64_t)s_um.logger.cfg.quota_mb);
    pex_jw_int(&w, "min_free_pct", (int64_t)s_um.logger.cfg.min_free_pct);
    pex_jw_int(&w, "used_bytes", (int64_t)s_um.logger.total_sd_bytes);
    pex_jw_int(&w, "free_bytes", (int64_t)med.sd_free);
    pex_jw_int(&w, "total_bytes", (int64_t)med.sd_total);
    pex_jw_int(&w, "sessions", (int64_t)s_um.logger.n_sessions);
    pex_jw_bool(&w, "full", s_um.logger.sd_full);
    pex_jw_int(&w, "drops", (int64_t)s_um.logger.sd_drops);
    pex_jw_end(&w);

    /* Unified logger config & runtime stats */
    {
        const char *active_sid = "";
        uint8_t agg_rec = MLOG_REC_STOPPED;
        uint64_t bytes_written = 0u;
        uint64_t samples_logged = 0u;
        for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
            const meter_log_stream_t *st = &s_um.logger.streams[i];
            if (!st->in_use || st->sd_closing) { continue; }
            if (!active_sid[0] && st->rec_state != MLOG_REC_STOPPED) { active_sid = st->session_id; }
            if (st->rec_state == MLOG_REC_RECORDING) { agg_rec = MLOG_REC_RECORDING; }
            else if (st->rec_state == MLOG_REC_PAUSED && agg_rec == MLOG_REC_STOPPED) { agg_rec = MLOG_REC_PAUSED; }
            bytes_written += (uint64_t)st->sd_bytes_written + (uint64_t)st->pd_bytes_written;
            samples_logged += st->total_samples;
        }
        pex_jw_obj(&w, "log");
        pex_jw_bool(&w, "enabled", s_um.logger.cfg.auto_log && !s_um.logger.cfg.ram_only);
        pex_jw_bool(&w, "auto_log", s_um.logger.cfg.auto_log);
        pex_jw_bool(&w, "ram_only", s_um.logger.cfg.ram_only);
        pex_jw_str(&w, "rec_state", rec_state_str(agg_rec));
        pex_jw_int(&w, "max_mb", (int64_t)s_um.logger.cfg.quota_mb);
        pex_jw_int(&w, "min_free_pct", (int64_t)s_um.logger.cfg.min_free_pct);
        pex_jw_int(&w, "flush_ms", (int64_t)s_um.logger.cfg.flush_ms);
        pex_jw_int(&w, "default_sps", (int64_t)s_um.logger.cfg.default_sps);
        pex_jw_str(&w, "dir", s_um.logger.cfg.root_dir);
        pex_jw_bool(&w, "pd_enabled", s_um.logger.cfg.pd_enabled);
        pex_jw_str(&w, "active_session", active_sid);
        pex_jw_int(&w, "bytes_written", (int64_t)bytes_written);
        pex_jw_int(&w, "samples_logged", (int64_t)samples_logged);
        pex_jw_int(&w, "drops", (int64_t)s_um.logger.sd_drops);
        pex_jw_int(&w, "quota_drops", (int64_t)s_um.logger.quota_drops);
        pex_jw_int(&w, "write_errors", (int64_t)s_um.logger.write_errors);
        pex_jw_bool(&w, "full", s_um.logger.sd_full);
        pex_jw_end(&w);
    }

    /* USB host & VBUS state */
    pex_jw_obj(&w, "host");
    pex_jw_int(&w, "backend", (int64_t)hinfo.backend);
    pex_jw_int(&w, "max_devices", (int64_t)hinfo.max_devices);
    pex_jw_int(&w, "max_hubs", (int64_t)hinfo.max_hubs);
    pex_jw_bool(&w, "vbus_ctrl", hinfo.vbus_ctrl);
    pex_jw_bool(&w, "vbus_on", hinfo.vbus_on);
    pex_jw_bool(&w, "dual_role", hinfo.dual_role);
    pex_jw_end(&w);

    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 2. usb_meter.subscribe */
static int op_subscribe(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "";
    int64_t max_sps = 1000, batch_hz = 20, ttl_ms = 30000;
    int want_pd = 1;

    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_int(params, "max_sps", &max_sps);
        pex_json_int(params, "batch_hz", &batch_hz);
        pex_json_int(params, "ttl_ms", &ttl_ms);
        pex_json_bool(params, "pd", &want_pd);
    }
    if (max_sps < 1) { max_sps = 1; }
    if (max_sps > 1000) { max_sps = 1000; }
    if (batch_hz < 1) { batch_hz = 1; }
    if (batch_hz > 50) { batch_hz = 50; }
    if (ttl_ms < 0) { ttl_ms = 0; }
    if (ttl_ms > 300000) { ttl_ms = 300000; }

    if (ttl_ms == 0) {
        s_um.sub.active = 0u;
    } else {
        s_um.sub.active = 1u;
        cpy_str(s_um.sub.serial, sizeof(s_um.sub.serial), serial);
        s_um.sub.max_sps = (uint16_t)max_sps;
        s_um.sub.batch_hz = (uint16_t)batch_hz;
        s_um.sub.want_pd = want_pd ? 1u : 0u;
        s_um.sub.expires_ms = pex_ms() + (uint32_t)ttl_ms;
    }

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "subscribed", s_um.sub.active);
    pex_jw_str(&w, "serial", s_um.sub.serial[0] ? s_um.sub.serial : "*");
    pex_jw_int(&w, "max_sps", (int64_t)s_um.sub.max_sps);
    pex_jw_int(&w, "batch_hz", (int64_t)s_um.sub.batch_hz);
    pex_jw_bool(&w, "pd", s_um.sub.want_pd);
    pex_jw_int(&w, "ttl_ms", ttl_ms);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 3. usb_meter.control */
static uint32_t map_ctrl_cmd(const char *cmd_str) {
    if (!cmd_str || !cmd_str[0]) { return 0u; }
    if (strcmp(cmd_str, "start") == 0)        { return METER_CMD_START; }
    if (strcmp(cmd_str, "stop") == 0)         { return METER_CMD_STOP; }
    if (strcmp(cmd_str, "rate") == 0)         { return METER_CMD_SET_RATE; }
    if (strcmp(cmd_str, "pd") == 0)           { return METER_CMD_PD_ENABLE; }
    if (strcmp(cmd_str, "energy_reset") == 0) { return METER_CMD_ENERGY_RESET; }
    if (strcmp(cmd_str, "reboot") == 0)       { return METER_CMD_REBOOT; }
    if (strcmp(cmd_str, "regs") == 0)         { return METER_CMD_READ_REGS; }
    if (strncmp(cmd_str, "record_", 7) == 0 ||
        strcmp(cmd_str, "speed") == 0 ||
        strncmp(cmd_str, "counters", 8) == 0) { return METER_CMD_RECORD_CTRL; }
    if (strcmp(cmd_str, "offline_list") == 0) { return METER_CMD_OFFLINE_LIST; }
    if (strcmp(cmd_str, "offline_read") == 0) { return METER_CMD_OFFLINE_READ; }
    if (strcmp(cmd_str, "offline_del") == 0)  { return METER_CMD_OFFLINE_DEL; }
    if (strcmp(cmd_str, "pdtest") == 0)       { return METER_CMD_PDTEST; }
    if (strcmp(cmd_str, "qctest") == 0)       { return METER_CMD_QCTEST; }
    if (strcmp(cmd_str, "dfu_start") == 0)    { return METER_CMD_DFU_START; }
    if (strcmp(cmd_str, "dfu_status") == 0)   { return METER_CMD_DFU_STATUS; }
    if (strcmp(cmd_str, "dfu_boot_app") == 0) { return METER_CMD_DFU_BOOT_APP; }
    return 0u;
}

static int dfu_status_fallback(const char *params, char *reply, size_t cap) {
    int rc = pex_bus_call("km003c.dfu_status", params ? params : "{}", reply, cap);
    if (rc > 0 && reply[0] == '{') {
        return rc;
    }
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_bool(&w, "active", 0);
    pex_jw_bool(&w, "running", 0);
    pex_jw_str(&w, "state", "idle");
    pex_jw_str(&w, "stage", "idle");
    pex_jw_int(&w, "pct", 0);
    pex_jw_int(&w, "sent", 0);
    pex_jw_int(&w, "total", 0);
    pex_jw_int(&w, "bytes_sent", 0);
    pex_jw_int(&w, "bytes_total", 0);
    pex_jw_str(&w, "error", "");
    pex_jw_str(&w, "serial", "");
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

static int op_control(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "", cmd_s[24] = "";
    int64_t arg0 = 0;
    int bval = 0;
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_str(params, "cmd", cmd_s, sizeof(cmd_s));
        if (pex_json_int(params, "sps", &arg0)) { /* ok */ }
        else if (pex_json_int(params, "arg0", &arg0)) { /* ok */ }
        else if (pex_json_bool(params, "enable", &bval)) { arg0 = bval ? 1 : 0; }
        else if (pex_json_int(params, "enable", &arg0)) { /* ok */ }
        else if (pex_json_bool(params, "on", &bval)) { arg0 = bval ? 1 : 0; }
        else if (pex_json_int(params, "on", &arg0)) { /* ok */ }
    }
    uint32_t cmd = map_ctrl_cmd(cmd_s);
    if (cmd == 0u) { return reply_err(reply, cap, "bad_cmd", "unknown control cmd"); }

    um_meter_t *m = meter_by_serial(serial);
    if (!m) {
        /* During DFU jump/reboot the target meter temporarily detaches from USB */
        if (cmd == METER_CMD_DFU_STATUS) {
            return dfu_status_fallback(params, reply, cap);
        }
        return reply_err(reply, cap, "no_meter", "matching meter not found");
    }
    if (!m->ctrl) { return reply_err(reply, cap, "not_supported", "driver has no ctrl handler"); }

    if (cmd == METER_CMD_STOP) {
        m->user_stopped = 1u;
        m->auto_start_pending = 0u;
    } else if (cmd == METER_CMD_START) {
        m->user_stopped = 0u;
        m->auto_start_pending = 0u;
    }

    reply[0] = '\0';
    int rc = m->ctrl(m->ctrl_ctx, m->dev_id, cmd, (uint32_t)arg0,
                     params ? params : "{}", reply, cap);
    if (rc < 0) {
        if (reply[0] == '{') { return (int)strlen(reply); }
        return reply_err(reply, cap, "ctrl_failed", reply[0] ? reply : "driver control failed");
    }
    if (reply[0] == '\0') {
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_str(&w, "cmd", cmd_s);
        pex_jw_str(&w, "serial", m->desc.serial);
        pex_jw_end(&w);
        int n = pex_jw_finish(&w);
        return n < 0 ? PEX_ENOSPC : n;
    }
    return (int)strlen(reply);
}

/* 4. usb_meter.vbus */
static int op_vbus(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    int64_t cycle_ms = 0;
    int on = -1;
    if (params) {
        pex_json_int(params, "cycle_ms", &cycle_ms);
        if (!pex_json_bool(params, "on", &on)) {
            int64_t iv = -1;
            if (pex_json_int(params, "on", &iv)) { on = iv ? 1 : 0; }
        }
    }
    int rc = PEX_USB_OK;
    if (cycle_ms > 0) {
        rc = pex_usb_vbus_cycle((uint32_t)cycle_ms);
    } else if (on >= 0) {
        rc = pex_usb_vbus_set(on);
    }
    pex_usb_host_info_t hinfo;
    memset(&hinfo, 0, sizeof(hinfo));
    (void)pex_usb_host_info(&hinfo);

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", rc == PEX_USB_OK);
    pex_jw_int(&w, "rc", (int64_t)rc);
    pex_jw_bool(&w, "vbus_on", hinfo.vbus_on);
    pex_jw_bool(&w, "vbus_ctrl", hinfo.vbus_ctrl);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 5. usb_meter.reset */
static int op_reset(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "";
    int64_t handle = 0;
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_int(params, "handle", &handle);
    }
    if (handle == 0) {
        um_meter_t *m = meter_by_serial(serial);
        if (!m) { return reply_err(reply, cap, "no_meter", "meter not found"); }
        handle = (int64_t)m->desc.usb_handle;
    }
    int rc = pex_usb_reset_device((uint32_t)handle);
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", rc == PEX_USB_OK);
    pex_jw_int(&w, "rc", (int64_t)rc);
    pex_jw_int(&w, "handle", handle);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 6. usb_meter.log_sessions */
static int op_log_sessions(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "";
    int refresh = 0;
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_bool(params, "refresh", &refresh);
    }
    if (refresh) {
        meter_log_request_scan(&s_um.logger);
    }

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);

    /* SD & RAM sessions */
    pex_jw_arr(&w, "sessions");
    for (uint32_t i = 0; i < s_um.logger.n_sessions; i++) {
        const meter_log_session_t *se = &s_um.logger.sessions[i];
        if (serial[0] && strcmp(se->serial, serial) != 0) { continue; }
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "session_id", se->session_id);
        pex_jw_str(&w, "serial", se->serial);
        if (se->model[0]) { pex_jw_str(&w, "model", se->model); }
        pex_jw_str(&w, "source", se->on_sd ? "sd" : "ram");
        pex_jw_bool(&w, "active", se->active);
        pex_jw_bool(&w, "has_pd", se->has_pd);
        pex_jw_int(&w, "mlog_bytes", (int64_t)se->mlog_bytes);
        pex_jw_int(&w, "mpd_bytes", (int64_t)se->mpd_bytes);
        pex_jw_int(&w, "samples", (int64_t)se->sample_count);
        pex_jw_int(&w, "t_start_us", (int64_t)se->t_start_us);
        pex_jw_int(&w, "t_end_us", (int64_t)se->t_end_us);
        pex_jw_end(&w);
    }
    pex_jw_end(&w);

    /* On-meter flash recordings via METER_CMD_OFFLINE_LIST */
    pex_jw_arr(&w, "meter_recordings");
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        um_meter_t *m = &s_um.meters[i];
        if (!m->in_use || !m->ctrl || !(m->desc.caps & METER_CAP_OFFLINE)) { continue; }
        if (serial[0] && strcmp(m->desc.serial, serial) != 0) { continue; }
        char mbuf[512];
        mbuf[0] = '\0';
        int rc = m->ctrl(m->ctrl_ctx, m->dev_id, METER_CMD_OFFLINE_LIST, 0u,
                         params ? params : "{}", mbuf, sizeof(mbuf));
        if (rc >= 0 && mbuf[0] == '{') {
            pex_jw_obj(&w, NULL);
            pex_jw_str(&w, "serial", m->desc.serial);
            pex_jw_str(&w, "model", m->desc.model);
            pex_jw_raw(&w, "offline", mbuf);
            pex_jw_end(&w);
        }
    }
    pex_jw_end(&w);

    pex_jw_bool(&w, "scanning", s_um.logger.scan_active);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 7. usb_meter.log_query (strictly <= 1200 B/chunk) */
static int format_query_reply(char *reply, size_t cap, const char *serial,
                              const char *session_id, const char *source,
                              const meter_log_query_res_t *res) {
    size_t use_cap = cap > UM_QUERY_FRAME_MAX ? UM_QUERY_FRAME_MAX : cap;
    size_t b64_len = meter_log_b64_encode(res->raw, res->raw_len, s_b64_buf, sizeof(s_b64_buf));
    pex_jw_t w;
    pex_jw_init(&w, reply, use_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "source", source);
    if (serial && serial[0]) { pex_jw_str(&w, "serial", serial); }
    if (session_id && session_id[0]) { pex_jw_str(&w, "session_id", session_id); }
    pex_jw_int(&w, "n_ch", (int64_t)res->n_channels);
    pex_jw_int(&w, "stride", (int64_t)(12u + 4u * (uint32_t)res->n_channels));
    pex_jw_int(&w, "t0_us", (int64_t)res->t0_us);
    pex_jw_int(&w, "t_start_us", (int64_t)res->t_start_us);
    pex_jw_int(&w, "t_end_us", (int64_t)res->t_end_us);
    pex_jw_int(&w, "n", (int64_t)res->n_points);
    pex_jw_int(&w, "total", (int64_t)res->total_records);
    pex_jw_int(&w, "decimate", (int64_t)res->stride_records);
    pex_jw_int(&w, "cursor_next", (int64_t)res->cursor_next);
    pex_jw_bool(&w, "done", res->done);
    pex_jw_str(&w, "b64", b64_len ? s_b64_buf : "");
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

static int op_log_query(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "", session_id[32] = "", source[16] = "";
    int64_t t_start = 0, t_end = 0, max_pts = 128, cursor = 0;
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_str(params, "session_id", session_id, sizeof(session_id));
        pex_json_str(params, "source", source, sizeof(source));
        pex_json_int(params, "t_start_us", &t_start);
        pex_json_int(params, "t_end_us", &t_end);
        pex_json_int(params, "max_points", &max_pts);
        pex_json_int(params, "cursor", &cursor);
    }
    if (max_pts < 1) { max_pts = 1; }
    if (cursor < 0) { cursor = 0; }

    /* Case A: On-meter offline recording query */
    if (strcmp(source, "meter") == 0 || strncmp(session_id, "meter:", 6) == 0) {
        um_meter_t *m = meter_by_serial(serial);
        if (!m || !m->ctrl) { return reply_err(reply, cap, "no_meter", "meter not connected"); }
        size_t use_cap = cap > UM_QUERY_FRAME_MAX ? UM_QUERY_FRAME_MAX : cap;
        reply[0] = '\0';
        int rc = m->ctrl(m->ctrl_ctx, m->dev_id, METER_CMD_OFFLINE_READ, (uint32_t)cursor,
                         params ? params : "{}", reply, use_cap);
        if (rc < 0) { return reply_err(reply, cap, "offline_read_failed", reply[0] ? reply : "failed"); }
        return (int)strlen(reply);
    }

    /* Case B: Live RAM ring query */
    meter_log_stream_t *st = serial[0] ? meter_log_stream_find_serial(&s_um.logger, serial) : NULL;
    if (!st && session_id[0]) {
        for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
            if (s_um.logger.streams[i].in_use &&
                strcmp(s_um.logger.streams[i].session_id, session_id) == 0) {
                st = &s_um.logger.streams[i];
                break;
            }
        }
    }
    int active_match = st && (!session_id[0] || strcmp(session_id, st->session_id) == 0);
    int ram_covers_window = 0;
    if (active_match && st->ram_ring && st->ram_count > 0u) {
        if (st->total_samples <= st->ram_cap) {
            ram_covers_window = 1;
        } else if (t_start > 0) {
            uint32_t oldest = (st->ram_count < st->ram_cap) ? 0u : st->ram_head;
            if ((uint64_t)t_start >= st->ram_ring[oldest].ts_us) {
                ram_covers_window = 1;
            }
        }
    }
    if (st && strcmp(source, "sd") != 0 &&
        (strcmp(source, "ram") == 0 || !s_um.logger.sd_present ||
         (active_match && (st->sd_bytes_written == 0u || ram_covers_window)))) {
        if (meter_log_query_ram(st, (uint64_t)t_start, (uint64_t)t_end,
                                (uint32_t)max_pts, (uint32_t)cursor, &s_sync_q.qres) != 0) {
            return reply_err(reply, cap, "query_failed", "RAM ring query failed");
        }
        return format_query_reply(reply, cap, st->desc.serial, st->session_id, "ram", &s_sync_q.qres);
    }

    /* Case C: SD card .mlog query */
    if (!session_id[0] && st) {
        cpy_str(session_id, sizeof(session_id), st->session_id);
        if (!serial[0]) { cpy_str(serial, sizeof(serial), st->desc.serial); }
    }
    char mlog_path[128] = "";
    for (uint32_t i = 0; i < s_um.logger.n_sessions; i++) {
        const meter_log_session_t *se = &s_um.logger.sessions[i];
        if (session_id[0] && strcmp(se->session_id, session_id) == 0 &&
            (!serial[0] || strcmp(se->serial, serial) == 0)) {
            cpy_str(mlog_path, sizeof(mlog_path), se->path);
            if (!serial[0]) { cpy_str(serial, sizeof(serial), se->serial); }
            break;
        }
    }
    if (!mlog_path[0]) {
        return reply_err(reply, cap, "not_found", "session not found");
    }

    /* Synchronous read only for non-SD volumes (e.g. lfs:/); sd:/ always uses async qjob */
    if (strncmp(mlog_path, "sd:/", 4) != 0) {
        int rc = meter_log_query_file_sync(&s_pex_fs_ops, mlog_path,
                                           (uint64_t)t_start, (uint64_t)t_end,
                                           (uint32_t)max_pts, (uint32_t)cursor, &s_sync_q.qres, NULL);
        if (rc == 0) {
            return format_query_reply(reply, cap, serial, session_id, "sd", &s_sync_q.qres);
        }
    }

    /* Async SD card query job: ALWAYS queue so um_tick() arbitrates live-write priority */
    if (s_um.qjob.state != QJOB_IDLE) {
        return reply_err(reply, cap, "busy", "another SD query is in progress");
    }
    um_qjob_t *q = &s_um.qjob;
    memset(q, 0, sizeof(*q));
    q->fd = -1;
    q->query_id = ++s_um.next_query_id;
    cpy_str(q->path, sizeof(q->path), mlog_path);
    cpy_str(q->serial, sizeof(q->serial), serial);
    cpy_str(q->session_id, sizeof(q->session_id), session_id);
    q->t_start_us = (uint64_t)t_start;
    q->t_end_us = (uint64_t)t_end;
    q->max_points = (uint32_t)max_pts;
    q->cursor = (uint32_t)cursor;
    q->state = QJOB_MLOG_QUEUED;

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "pending", 1);
    pex_jw_int(&w, "query_id", (int64_t)q->query_id);
    pex_jw_str(&w, "event", "usb_meter.log_chunk");
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 8. usb_meter.pd_query */
static int format_pd_reply(char *reply, size_t cap, const char *serial,
                           const char *session_id, const char *source,
                           uint32_t req_cursor, const meter_pd_query_res_t *pres) {
    size_t use_cap = cap > UM_QUERY_FRAME_MAX ? UM_QUERY_FRAME_MAX : cap;
    size_t env_est = 140u + strlen(source) + strlen(serial) + strlen(session_id);
    size_t arr_cap = (use_cap > env_est) ? (use_cap - env_est) : 256u;
    if (arr_cap > sizeof(s_b64_buf)) { arr_cap = sizeof(s_b64_buf); }
    uint8_t emitted = serialize_pd_events_json(pres->events, pres->n_events, s_b64_buf, arr_cap);
    uint32_t next_cur = req_cursor + (uint32_t)emitted;
    uint8_t is_done = (emitted < pres->n_events) ? 0u : pres->done;
    if (!is_done && next_cur >= pres->total_events) { is_done = 1u; }
    if (is_done) { next_cur = 0u; }

    pex_jw_t w;
    pex_jw_init(&w, reply, use_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "source", source);
    pex_jw_str(&w, "serial", serial);
    pex_jw_str(&w, "session_id", session_id);
    pex_jw_int(&w, "total", (int64_t)pres->total_events);
    pex_jw_int(&w, "cursor_next", (int64_t)next_cur);
    pex_jw_bool(&w, "done", is_done);
    pex_jw_raw(&w, "events", s_b64_buf);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

static int op_pd_query(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "", session_id[32] = "", source[16] = "";
    int64_t t_start = 0, t_end = 0, max_ev = 6, cursor = 0;
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_str(params, "session_id", session_id, sizeof(session_id));
        pex_json_str(params, "source", source, sizeof(source));
        pex_json_int(params, "t_start_us", &t_start);
        pex_json_int(params, "t_end_us", &t_end);
        pex_json_int(params, "max_events", &max_ev);
        pex_json_int(params, "cursor", &cursor);
    }
    if (max_ev < 1) { max_ev = 1; }
    if (max_ev > 6) { max_ev = 6; }
    if (cursor < 0) { cursor = 0; }

    meter_log_stream_t *st = serial[0] ? meter_log_stream_find_serial(&s_um.logger, serial) : NULL;
    if (!st && session_id[0]) {
        for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
            if (s_um.logger.streams[i].in_use &&
                strcmp(s_um.logger.streams[i].session_id, session_id) == 0) {
                st = &s_um.logger.streams[i];
                break;
            }
        }
    }
    if (!st && !session_id[0]) {
        um_meter_t *m = meter_by_serial(serial);
        if (m) { st = meter_log_stream_find(&s_um.logger, m->dev_id); }
    }

    int active_match = st && (!session_id[0] || strcmp(session_id, st->session_id) == 0);
    int fits_in_ram = st && st->pd_ring && st->pd_cap > 0u && st->total_pd <= st->pd_cap;
    if (st && strcmp(source, "sd") != 0 &&
        (strcmp(source, "ram") == 0 || !s_um.logger.sd_present ||
         (active_match && (st->pd_bytes_written == 0u || fits_in_ram)))) {
        if (meter_log_pd_query_ram(st, (uint64_t)t_start, (uint64_t)t_end,
                                   (uint32_t)max_ev, (uint32_t)cursor, &s_sync_q.pres) != 0) {
            return reply_err(reply, cap, "query_failed", "PD query failed");
        }
        return format_pd_reply(reply, cap, st->desc.serial, st->session_id, "ram",
                               (uint32_t)cursor, &s_sync_q.pres);
    }

    /* SD .mpd file query */
    if (!session_id[0] && st) {
        cpy_str(session_id, sizeof(session_id), st->session_id);
        if (!serial[0]) { cpy_str(serial, sizeof(serial), st->desc.serial); }
    }
    char mpd_path[128] = "";
    for (uint32_t i = 0; i < s_um.logger.n_sessions; i++) {
        const meter_log_session_t *se = &s_um.logger.sessions[i];
        if (session_id[0] && strcmp(se->session_id, session_id) == 0 &&
            (!serial[0] || strcmp(se->serial, serial) == 0)) {
            char safe_ser[32];
            meter_log_sanitize_id(se->serial, safe_ser, sizeof(safe_ser));
            pex_snprintf(mpd_path, sizeof(mpd_path), "%s/%s/%s.mpd",
                         s_um.logger.cfg.root_dir, safe_ser, se->session_id);
            if (!serial[0]) { cpy_str(serial, sizeof(serial), se->serial); }
            break;
        }
    }
    if (!mpd_path[0]) { return reply_err(reply, cap, "not_found", "PD session not found"); }

    if (strncmp(mpd_path, "sd:/", 4) != 0) {
        if (meter_log_pd_query_file_sync(&s_pex_fs_ops, mpd_path, (uint64_t)t_start,
                                         (uint64_t)t_end, (uint32_t)max_ev, (uint32_t)cursor,
                                         &s_sync_q.pres) == 0) {
            return format_pd_reply(reply, cap, serial, session_id, "sd",
                                   (uint32_t)cursor, &s_sync_q.pres);
        }
    }

    /* ALWAYS queue so um_tick() arbitrates live-write priority */
    if (s_um.qjob.state != QJOB_IDLE) {
        return reply_err(reply, cap, "busy", "another SD query is in progress");
    }
    um_qjob_t *q = &s_um.qjob;
    memset(q, 0, sizeof(*q));
    q->fd = -1;
    q->query_id = ++s_um.next_query_id;
    cpy_str(q->path, sizeof(q->path), mpd_path);
    cpy_str(q->serial, sizeof(q->serial), serial);
    cpy_str(q->session_id, sizeof(q->session_id), session_id);
    q->t_start_us = (uint64_t)t_start;
    q->t_end_us = (uint64_t)t_end;
    q->max_points = (uint32_t)max_ev;
    q->cursor = (uint32_t)cursor;
    q->state = QJOB_MPD_QUEUED;

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "pending", 1);
    pex_jw_int(&w, "query_id", (int64_t)q->query_id);
    pex_jw_str(&w, "event", "usb_meter.pd_chunk");
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 9. usb_meter.log_config */
static int op_log_config(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    meter_log_cfg_t cfg = s_um.logger.cfg;
    if (params) {
        int b = 0;
        int64_t iv = 0;
        char dir[48] = "";
        if (pex_json_bool(params, "enabled", &b)) { cfg.auto_log = b ? 1u : 0u; }
        if (pex_json_bool(params, "auto_log", &b)) { cfg.auto_log = b ? 1u : 0u; }
        if (pex_json_bool(params, "ram_only", &b)) { cfg.ram_only = b ? 1u : 0u; }
        if (pex_json_bool(params, "pd_enabled", &b)) { cfg.pd_enabled = b ? 1u : 0u; }
        if (pex_json_int(params, "max_mb", &iv) && iv >= 1) { cfg.quota_mb = (uint32_t)iv; }
        if (pex_json_int(params, "quota_mb", &iv) && iv >= 1) { cfg.quota_mb = (uint32_t)iv; }
        if (pex_json_int(params, "min_free_pct", &iv)) {
            if (iv < 0) { iv = 0; }
            if (iv > 50) { iv = 50; }
            cfg.min_free_pct = (uint8_t)iv;
        }
        if (pex_json_int(params, "flush_ms", &iv) && iv >= 100) { cfg.flush_ms = (uint16_t)iv; }
        if (pex_json_int(params, "default_sps", &iv) && iv >= 1 && iv <= 1000) {
            cfg.default_sps = (uint16_t)iv;
        }
        if (pex_json_int(params, "auto_start_sps", &iv) && iv >= 1 && iv <= 1000) {
            cfg.default_sps = (uint16_t)iv;
        }
        if (pex_json_str(params, "dir", dir, sizeof(dir)) && dir[0]) {
            cpy_str(cfg.root_dir, sizeof(cfg.root_dir), dir);
        }
        if (pex_json_str(params, "root_dir", dir, sizeof(dir)) && dir[0]) {
            cpy_str(cfg.root_dir, sizeof(cfg.root_dir), dir);
        }
        meter_log_set_cfg(&s_um.logger, &cfg);
        cfg_save_file();
    }
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "enabled", s_um.logger.cfg.auto_log && !s_um.logger.cfg.ram_only);
    pex_jw_bool(&w, "auto_log", s_um.logger.cfg.auto_log);
    pex_jw_bool(&w, "ram_only", s_um.logger.cfg.ram_only);
    pex_jw_bool(&w, "pd_enabled", s_um.logger.cfg.pd_enabled);
    pex_jw_int(&w, "max_mb", (int64_t)s_um.logger.cfg.quota_mb);
    pex_jw_int(&w, "quota_mb", (int64_t)s_um.logger.cfg.quota_mb);
    pex_jw_int(&w, "min_free_pct", (int64_t)s_um.logger.cfg.min_free_pct);
    pex_jw_int(&w, "flush_ms", (int64_t)s_um.logger.cfg.flush_ms);
    pex_jw_int(&w, "default_sps", (int64_t)s_um.logger.cfg.default_sps);
    pex_jw_int(&w, "auto_start_sps", (int64_t)s_um.logger.cfg.default_sps);
    pex_jw_str(&w, "dir", s_um.logger.cfg.root_dir);
    pex_jw_str(&w, "root_dir", s_um.logger.cfg.root_dir);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 9b. usb_meter.log_control (start / pause / resume / stop SD recording) */
static int op_log_control(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "", action_s[16] = "";
    int64_t dev_id = 0;
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_str(params, "action", action_s, sizeof(action_s));
        pex_json_int(params, "dev_id", &dev_id);
    }
    uint8_t act = 0xFFu;
    if (strcmp(action_s, "start") == 0)       { act = MLOG_ACT_START; }
    else if (strcmp(action_s, "pause") == 0)  { act = MLOG_ACT_PAUSE; }
    else if (strcmp(action_s, "resume") == 0) { act = MLOG_ACT_RESUME; }
    else if (strcmp(action_s, "stop") == 0)   { act = MLOG_ACT_STOP; }
    if (act == 0xFFu) {
        return reply_err(reply, cap, "bad_action", "expected start/pause/resume/stop");
    }

    um_meter_t *m = (dev_id > 0) ? meter_by_id((uint32_t)dev_id) : meter_by_serial(serial);
    if (!m) {
        return reply_err(reply, cap, "no_meter", "matching meter not found");
    }

    int rc = meter_log_rec_control(&s_um.logger, m->dev_id, act);
    if (rc == -10) {
        return reply_err(reply, cap, "busy", "flushing previous session; retry shortly");
    }
    if (rc < 0) {
        return reply_err(reply, cap, "log_ctrl_failed", "failed to update recording state");
    }
    if (s_um.qjob.state == QJOB_IDLE ||
        s_um.qjob.state == QJOB_MLOG_QUEUED ||
        s_um.qjob.state == QJOB_MPD_QUEUED ||
        s_um.qjob.state == QJOB_YIELDED) {
        meter_log_poll(&s_um.logger);
    }
    s_um.roster_dirty = 1u;

    meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, m->dev_id);
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_int(&w, "dev_id", (int64_t)m->dev_id);
    pex_jw_str(&w, "serial", m->desc.serial);
    pex_jw_str(&w, "rec_state", st ? rec_state_str(st->rec_state) : "stopped");
    pex_jw_str(&w, "session_id", st ? st->session_id : "");
    pex_jw_int(&w, "samples", st ? (int64_t)st->total_samples : 0);
    pex_jw_int(&w, "bytes_written", st ? (int64_t)((uint64_t)st->sd_bytes_written + (uint64_t)st->pd_bytes_written) : 0);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 10. usb_meter.dfu_status */
static int op_dfu_status(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "";
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
    }
    um_meter_t *m = meter_by_serial(serial);
    if (m && m->ctrl && (m->desc.caps & METER_CAP_DFU)) {
        reply[0] = '\0';
        int rc = m->ctrl(m->ctrl_ctx, m->dev_id, METER_CMD_DFU_STATUS, 0u,
                         params ? params : "{}", reply, cap);
        if (rc >= 0 && reply[0] == '{') {
            return (int)strlen(reply);
        }
    }
    return dfu_status_fallback(params, reply, cap);
}

/* 10. usb_meter.log_delete */
static int op_log_delete(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "", session_id[32] = "", source[16] = "";
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_str(params, "session_id", session_id, sizeof(session_id));
        pex_json_str(params, "source", source, sizeof(source));
    }
    if (strcmp(source, "meter") == 0) {
        um_meter_t *m = meter_by_serial(serial);
        if (!m || !m->ctrl) { return reply_err(reply, cap, "no_meter", "meter not connected"); }
        int rc = m->ctrl(m->ctrl_ctx, m->dev_id, METER_CMD_OFFLINE_DEL, 0u,
                         params ? params : "{}", reply, cap);
        if (rc < 0) { return reply_err(reply, cap, "delete_failed", reply[0] ? reply : "failed"); }
        return (int)strlen(reply);
    }
    if (!serial[0] || !session_id[0]) {
        return reply_err(reply, cap, "bad_request", "serial and session_id required");
    }
    int rc = meter_log_delete_session(&s_um.logger, serial, session_id);
    if (rc < 0) {
        return reply_err(reply, cap, "delete_failed", "session busy or cannot delete");
    }
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "deleted", 1);
    pex_jw_str(&w, "serial", serial);
    pex_jw_str(&w, "session_id", session_id);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* ---- Shutdown helper ----------------------------------------------------- */
static void um_shutdown(void) {
    s_um.running = 0u;
    if (s_um.tick_task > 0) {
        pex_sched_cancel(s_um.tick_task);
        s_um.tick_task = 0;
    }
    if (s_um.usb_listener >= 0) {
        pex_usb_unlisten(s_um.usb_listener);
        s_um.usb_listener = -1;
    }
    if (s_um.qjob.fd >= 0) {
        pex_fs_close(s_um.qjob.fd);
        s_um.qjob.fd = -1;
        s_um.qjob.state = QJOB_IDLE;
    }
    meter_log_flush_all(&s_um.logger);
    meter_log_deinit(&s_um.logger);
    if (s_um.ui_registered && pex_avail(pex_ui_unregister)) {
        pex_ui_unregister(UM_UI_ID);
        s_um.ui_registered = 0u;
    }
}

/* ---- PEX entry point ----------------------------------------------------- */
int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host; (void)arg;
    switch (reason) {
    case PEX_INIT:
        memset(&s_um, 0, sizeof(s_um));
        s_um.usb_listener = -1;
        s_um.qjob.fd = -1;
        pex_bus_op("usb_meter.status",       op_status,       NULL);
        pex_bus_op("usb_meter.subscribe",    op_subscribe,    NULL);
        pex_bus_op("usb_meter.control",      op_control,      NULL);
        pex_bus_op("usb_meter.vbus",         op_vbus,         NULL);
        pex_bus_op("usb_meter.reset",        op_reset,        NULL);
        pex_bus_op("usb_meter.log_sessions", op_log_sessions, NULL);
        pex_bus_op("usb_meter.log_query",    op_log_query,    NULL);
        pex_bus_op("usb_meter.pd_query",     op_pd_query,     NULL);
        pex_bus_op("usb_meter.log_config",   op_log_config,   NULL);
        pex_bus_op("usb_meter.log_control",  op_log_control,  NULL);
        pex_bus_op("usb_meter.log_delete",   op_log_delete,   NULL);
        pex_bus_op("usb_meter.dfu_status",   op_dfu_status,   NULL);
        return PEX_OK;

    case PEX_APP_RUN:
        manifest_load_defaults();
        manifest_try_load_file("lfs:/cfg/usb_drivers.json");
        manifest_try_load_file("lfs:/pex/usb_drivers.json");
        meter_log_init(&s_um.logger, &s_pex_fs_ops);
        cfg_load_file();
        s_um.running = 1u;

        if (pex_avail(pex_ui_register)) {
            if (pex_ui_register(UM_UI_ID, UM_UI_TITLE, UM_UI_ENTRY) == PEX_OK) {
                s_um.ui_registered = 1u;
            }
        }
        s_um.usb_listener = pex_usb_listen(0u, 0u, on_usb_event, NULL);
        if (s_um.usb_listener < 0) {
            pex_log(PEX_LOG_WARN, "usb_meter: pex_usb_listen failed (%d)", s_um.usb_listener);
        }
        scan_existing_usb();
        s_um.tick_task = pex_sched_every(UM_TICK_MS, um_tick, NULL);
        if (s_um.tick_task <= 0) {
            um_shutdown();
            return s_um.tick_task;
        }
        pex_log(PEX_LOG_INFO, "usb_meter: coordinator running (%u manifest entries)",
                (unsigned)s_um.n_manifest);
        return PEX_OK;

    case PEX_APP_STOP:
    case PEX_DEINIT:
        um_shutdown();
        return PEX_OK;

    default:
        return PEX_OK;
    }
}

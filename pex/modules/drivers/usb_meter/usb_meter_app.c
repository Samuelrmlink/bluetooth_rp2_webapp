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
PEX_WEAK_IMPORT(pex_fs_open);
PEX_WEAK_IMPORT(pex_fs_close);
PEX_WEAK_IMPORT(pex_psram_info);
PEX_WEAK_IMPORT(pex_psram_alloc);
PEX_WEAK_IMPORT(pex_psram_free);
PEX_WEAK_IMPORT(pex_bus_declare_events);
PEX_WEAK_IMPORT(pex_bus_caller);
PEX_WEAK_IMPORT(pex_bus_caller_id);
PEX_WEAK_IMPORT(pex_bus_emit_to);
PEX_WEAK_IMPORT(pex_bus_has_subs);
PEX_WEAK_IMPORT(pexlua_settop);
PEX_WEAK_IMPORT(pexlua_type);
PEX_WEAK_IMPORT(pexlua_checkint);
PEX_WEAK_IMPORT(pexlua_checkstr);
PEX_WEAK_IMPORT(pexlua_toboolean);
PEX_WEAK_IMPORT(pexlua_pushint);
PEX_WEAK_IMPORT(pexlua_pushnum);
PEX_WEAK_IMPORT(pexlua_pushstr);
PEX_WEAK_IMPORT(pexlua_pushbool);
PEX_WEAK_IMPORT(pexlua_pushnil);
PEX_WEAK_IMPORT(pexlua_newtable);
PEX_WEAK_IMPORT(pexlua_setfield);
PEX_WEAK_IMPORT(pexlua_getfield);
PEX_WEAK_IMPORT(pexlua_seti);
PEX_WEAK_IMPORT(pexlua_register);

#define UM_CFG_PATH          "lfs:/cfg/usb_meter.json"
#define UM_UI_ID             "usb_meter"
#define UM_UI_TITLE          "USB Meters"
#define UM_UI_ENTRY          "js/pexui/usb_meter/index.js"
#define UM_UI_ADV_ID         "usb_meter_adv"
#define UM_UI_ADV_TITLE      "USB Meters (Advanced)"
#define UM_UI_ADV_ENTRY      "js/pexui/usb_meter_adv/index.js"
#define UM_MAX_DEV_UIS       4u

#define UM_TICK_MS           20u
#define UM_UNLOAD_GRACE_MS   3000u
#define UM_DEFAULT_WD_MS     9000u
#define UM_MAX_MANIFEST      16u
#define UM_MAX_DRIVERS       8u
#define UM_MAX_HANDLES       16u
#define UM_LIVE_FRAME_MAX    1400u
#define UM_LIVE_FRAME_PSRAM  2800u
#define UM_QUERY_FRAME_MAX   1200u
#define UM_QUERY_FRAME_MIN   1024u
#define UM_QUERY_FRAME_PSRAM 3400u
#define UM_MROL_PSRAM_RECS   200u
#define UM_MROL_SRAM_RECS    24u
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
    uint32_t       last_sample_ms;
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

/* ---- Client subscription leases (per-client table + aggregated effective view) ---- */
#define UM_MAX_SUBS 8u

typedef struct {
    uint8_t  active;
    char     client_id[16];
    char     serial[32];       /* empty or "*" = all meters */
    uint16_t max_sps;          /* 1..1000 (default 1000) */
    uint16_t batch_hz;         /* 1..50 (default 20) */
    uint8_t  want_pd;
    uint32_t expires_ms;
} um_sub_slot_t;

typedef struct {
    uint8_t  active;
    char     serial[32];       /* empty or "*" = all meters */
    uint16_t max_sps;          /* 1..1000 (default 1000) */
    uint16_t batch_hz;         /* 1..50 (default 20) */
    uint8_t  want_pd;
    uint32_t expires_ms;
} um_sub_t;

/* ---- Async SD file query job (for sd:/ .mlog / .mrol / .mpd queries) ----- */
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
    QJOB_MLOG_TAIL_SEEK,
    QJOB_MLOG_TAIL_READ,
    QJOB_MROL_QUEUED,
    QJOB_MROL_OPEN,
    QJOB_MROL_HDR,
    QJOB_MROL_LAST_SEEK,
    QJOB_MROL_LAST_READ,
    QJOB_MROL_PROBE_SEEK,
    QJOB_MROL_PROBE_READ,
    QJOB_MROL_BS_SEEK,
    QJOB_MROL_BS_READ,
    QJOB_MROL_SEEK,
    QJOB_MROL_READ,
    QJOB_MPD_QUEUED,
    QJOB_MPD_OPEN,
    QJOB_MPD_HDR,
    QJOB_MPD_SEEK,
    QJOB_MPD_READ,
    QJOB_YIELDED,
} um_qjob_state_t;

/* Compact 1-slot superseding request queue */
typedef struct {
    uint8_t  valid;
    uint8_t  is_mpd;
    uint8_t  tier;          /* MLOG_TIER_RAW .. MLOG_TIER_1M */
    uint8_t  ch_mask;
    uint8_t  req_fmt;       /* 1 or 2 for raw */
    uint8_t  desc_order;    /* 1 = paginate newest-first (ascending inside each page) */
    uint16_t max_frame;     /* 1024..3400 */
    uint32_t query_id;
    uint32_t max_points;
    uint32_t cursor;
    uint64_t t_start_us;
    uint64_t t_end_us;
    char     path[128];
    char     serial[32];
    char     session_id[32];
    char     client_id[16];
    uint64_t caller;
    int32_t  rid;
} um_qjob_req_t;

/* PSRAM-backed query & live-batch staging workspace (zero static SRAM impact) */
typedef struct {
    uint8_t       io_buf[4096];
    mrol_record_t recs[UM_MROL_PSRAM_RECS];
    uint8_t       wire[2560];
    char          b64[3456];
    char          emit[3584];
    uint8_t       live_raw[METER_MAX_DEVICES][METER_LIVE_PSRAM_RAW_CAP];
    char          live_b64[2432];
    char          live_emit[2880];
} um_qbuf_t;

typedef struct {
    um_qjob_state_t state;
    um_qjob_state_t yield_resume_state;
    uint32_t        yield_seek_off;
    size_t          yield_read_len;
    uint8_t         yield_op;       /* 0 = none, 1 = seek, 2 = read */
    uint8_t         step_budget;    /* SD steps taken since last yield */
    uint8_t         is_mpd;
    uint8_t         tier;           /* MLOG_TIER_RAW .. MLOG_TIER_1M */
    uint8_t         ch_mask;
    uint8_t         req_fmt;        /* 1 or 2 for raw */
    uint8_t         cancel_pending; /* 1 = superseded while SD op in flight */
    uint8_t         mrol_have_fold;
    uint8_t         mrol_stopped;
    uint8_t         mrol_hit_hi;
    uint8_t         mrol_have_disk_bidx;
    uint8_t         mrol_desc_gap;
    uint8_t         mrol_have_file_hi;
    uint8_t         raw_fmt_actual; /* 1 or 2 */
    uint8_t         desc_order;     /* 1 = newest-first pagination */
    uint16_t        max_frame;
    uint16_t        mrol_n_out;
    uint16_t        mrol_max_out;
    uint32_t        pd_matched;     /* matched PD records for time-filtered MPD queries */
    uint32_t        query_id;
    uint64_t        caller;
    int32_t         rid;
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
        mrol_file_hdr_t mrol;
    } hdr;
    uint32_t        total_recs;
    uint32_t        range_lo;
    uint32_t        range_hi;
    uint32_t        desc_orig_lo;
    uint32_t        desc_orig_hi;
    uint32_t        bs_lo;
    uint32_t        bs_hi;
    uint32_t        bs_mid;
    uint32_t        stride;
    uint32_t        pos;
    uint32_t        bucket_k;
    int64_t         bucket_sum[METER_MAX_CHANNELS];
    uint64_t        bucket_ts;
    /* Raw fmt:2 continuity tracking */
    uint32_t        raw_seq0;
    uint32_t        raw_last_seq;
    uint64_t        raw_last_ts;
    /* Rollup query range & folding state */
    uint32_t        want_lo_idx;
    uint32_t        want_hi_idx;
    uint32_t        start_idx;
    uint32_t        mrol_total_est;
    uint32_t        mrol_last_disk_bidx;
    uint32_t        mrol_file_hi_bidx;
    uint32_t        mrol_stop_next;
    uint32_t        mrol_fold_grp;
    uint32_t        mrol_fold_bidx;
    uint32_t        mrol_fold_cnt;
    int32_t         mrol_fold_min[MROL_MINMAX_CH];
    int32_t         mrol_fold_max[MROL_MINMAX_CH];
    uint8_t         io_buf[512];
    union {
        meter_log_query_res_t res;
        meter_pd_query_res_t  pd_res;
        mrol_record_t         mrol_recs[UM_MROL_SRAM_RECS];
    } out;
} um_qjob_t;

/* ---- Global coordinator state -------------------------------------------- */
static struct {
    uint8_t         running;
    uint8_t         ui_registered;
    char            hub_ui_id[32];
    char            dev_ui_ids[UM_MAX_DEV_UIS][32];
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
    um_sub_slot_t   subs[UM_MAX_SUBS];
    um_sub_t        sub;
    meter_logger_t  logger;
    um_qjob_t       qjob;
    um_qjob_req_t   qjob_next;
    um_qbuf_t      *qbuf;
} s_um;

static char s_emit_buf[1536];
static char s_b64_buf[1100];
static union {
    meter_log_query_res_t qres;
    meter_pd_query_res_t  pres;
    mrol_record_t         mrol_recs[UM_MROL_SRAM_RECS];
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

static void wr_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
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

static uint16_t rd_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64_le(const uint8_t *p) {
    return (uint64_t)rd_u32_le(p) | ((uint64_t)rd_u32_le(p + 4) << 32);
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
static int pexfs_rename_cb(const char *from, const char *to, meter_fs_cb_t cb, void *arg) {
    if (!pex_avail(pex_fs_rename)) { return PEX_ENOTSUP; }
    return pex_fs_rename(from, to, (pex_fs_cb)cb, arg);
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
    .rename      = pexfs_rename_cb,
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
    if (!pex_avail(pex_fs_open) || !pex_avail(pex_fs_close)) { return; }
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
    if (!pex_avail(pex_fs_open) || !pex_avail(pex_fs_close)) { return; }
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
static int  reply_err(char *reply, size_t cap, const char *err, const char *msg);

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

static void recompute_effective_sub(uint32_t now) {
    um_sub_t eff;
    memset(&eff, 0, sizeof(eff));
    uint8_t first = 1u;
    for (uint32_t i = 0; i < UM_MAX_SUBS; i++) {
        um_sub_slot_t *sl = &s_um.subs[i];
        if (!sl->active) { continue; }
        if ((int32_t)(now - sl->expires_ms) >= 0) {
            sl->active = 0u;
            continue;
        }
        eff.active = 1u;
        if (sl->max_sps > eff.max_sps) { eff.max_sps = sl->max_sps; }
        if (sl->batch_hz > eff.batch_hz) { eff.batch_hz = sl->batch_hz; }
        if (sl->want_pd) { eff.want_pd = 1u; }
        if (first) {
            cpy_str(eff.serial, sizeof(eff.serial), sl->serial);
            eff.expires_ms = sl->expires_ms;
            first = 0u;
        } else {
            if ((int32_t)(sl->expires_ms - eff.expires_ms) > 0) {
                eff.expires_ms = sl->expires_ms;
            }
            if (eff.serial[0] && strcmp(eff.serial, "*") != 0) {
                if (!sl->serial[0] || strcmp(sl->serial, "*") == 0 ||
                    strcmp(eff.serial, sl->serial) != 0) {
                    eff.serial[0] = '\0'; /* multiple meters requested -> broadcast all */
                }
            }
        }
    }
    s_um.sub = eff;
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

/* ---- Dynamic per-meter-type PEX UI registration -------------------------- */
static int um_is_alnum_us(char c) {
    return (c >= 'a' && c <= 'z') ||
           (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') ||
           c == '_';
}

static int um_ui_file_exists(const char *entry) {
    if (!entry || !entry[0]) { return 0; }
    if (pex_has(PEX_GROUP_FS) < 0x00010000u ||
        !pex_avail(pex_fs_open) || !pex_avail(pex_fs_close)) {
        return 0;
    }
    char path[96];
    int n = pex_snprintf(path, sizeof(path), "lfs:/%s", entry);
    if (n <= 0 || (size_t)n >= sizeof(path)) { return 0; }
    int fd = pex_fs_open(path, PEX_FS_READ, NULL, NULL);
    if (fd >= 0) {
        (void)pex_fs_close(fd);
        return 1;
    }
    n = pex_snprintf(path, sizeof(path), "lfs:/%s.gz", entry);
    if (n <= 0 || (size_t)n >= sizeof(path)) { return 0; }
    fd = pex_fs_open(path, PEX_FS_READ, NULL, NULL);
    if (fd >= 0) {
        (void)pex_fs_close(fd);
        return 1;
    }
    return 0;
}

static int um_driver_ui_spec(const char *driver,
                             char *id_out, size_t id_cap,
                             char *title_out, size_t title_cap,
                             char *entry_out, size_t entry_cap) {
    if (!driver || !driver[0]) { return 0; }
    size_t dlen = 0u;
    while (driver[dlen]) {
        if (!um_is_alnum_us(driver[dlen])) { return 0; }
        dlen++;
    }
    /* "usb_meter_" (10) + dlen must fit in 31-char PEX UI id limit */
    if (dlen == 0u || dlen > 21u) { return 0; }

    const char *id_s = NULL;
    const char *title_s = NULL;
    const char *entry_s = NULL;
    char id_buf[32];
    char title_buf[49];
    char entry_buf[64];

    if (strcmp(driver, "km003c") == 0) {
        id_s    = "usb_meter_km003c";
        title_s = "KM003C";
        entry_s = "js/pexui/usb_meter_km003c/index.js";
    } else if (strcmp(driver, "km001") == 0) {
        id_s    = "usb_meter_km001";
        title_s = "KM001";
        entry_s = "js/pexui/usb_meter_km001/index.js";
    } else {
        int n1 = pex_snprintf(id_buf, sizeof(id_buf), "usb_meter_%s", driver);
        int n2 = pex_snprintf(title_buf, sizeof(title_buf), "USB Meter (%s)", driver);
        int n3 = pex_snprintf(entry_buf, sizeof(entry_buf), "js/pexui/usb_meter_%s/index.js", driver);
        if (n1 <= 0 || (size_t)n1 >= sizeof(id_buf) ||
            n2 <= 0 || (size_t)n2 >= sizeof(title_buf) ||
            n3 <= 0 || (size_t)n3 >= sizeof(entry_buf)) {
            return 0;
        }
        id_s    = id_buf;
        title_s = title_buf;
        entry_s = entry_buf;
    }

    if (id_out && id_cap > 0u) {
        if (strlen(id_s) + 1u > id_cap) { return 0; }
        cpy_str(id_out, id_cap, id_s);
    }
    if (title_out && title_cap > 0u) {
        if (strlen(title_s) + 1u > title_cap) { return 0; }
        cpy_str(title_out, title_cap, title_s);
    }
    if (entry_out && entry_cap > 0u) {
        if (strlen(entry_s) + 1u > entry_cap) { return 0; }
        cpy_str(entry_out, entry_cap, entry_s);
    }
    return 1;
}

static int um_dev_ui_find(const char *id) {
    if (!id || !id[0]) { return -1; }
    for (uint32_t i = 0; i < UM_MAX_DEV_UIS; i++) {
        if (s_um.dev_ui_ids[i][0] && strcmp(s_um.dev_ui_ids[i], id) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void um_dev_ui_register_for_driver(const char *driver) {
    char id[32], title[49], entry[64];
    if (!um_driver_ui_spec(driver, id, sizeof(id), title, sizeof(title), entry, sizeof(entry))) {
        return;
    }
    if (um_dev_ui_find(id) >= 0) { return; }
    int empty = -1;
    for (uint32_t i = 0; i < UM_MAX_DEV_UIS; i++) {
        if (!s_um.dev_ui_ids[i][0]) { empty = (int)i; break; }
    }
    if (empty < 0) { return; }
    if (pex_has(PEX_GROUP_UI) < 0x00010000u || !pex_avail(pex_ui_register)) { return; }
    if (!um_ui_file_exists(entry)) { return; }
    if (pex_ui_register(id, title, entry) == PEX_OK) {
        cpy_str(s_um.dev_ui_ids[empty], sizeof(s_um.dev_ui_ids[empty]), id);
        pex_log(PEX_LOG_INFO, "usb_meter: registered device UI %s for %s", id, driver);
    }
}

static void um_dev_ui_unregister_if_unused(const char *driver) {
    char id[32];
    if (!um_driver_ui_spec(driver, id, sizeof(id), NULL, 0u, NULL, 0u)) { return; }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (s_um.meters[i].in_use &&
            strcmp(s_um.meters[i].desc.driver_name, driver) == 0) {
            return;
        }
    }
    int slot = um_dev_ui_find(id);
    if (slot < 0) { return; }
    s_um.dev_ui_ids[slot][0] = '\0';
    if (pex_has(PEX_GROUP_UI) >= 0x00010000u && pex_avail(pex_ui_unregister)) {
        (void)pex_ui_unregister(id);
        pex_log(PEX_LOG_INFO, "usb_meter: unregistered device UI %s", id);
    }
}

static void um_dev_ui_unregister_all(void) {
    for (uint32_t i = 0; i < UM_MAX_DEV_UIS; i++) {
        if (!s_um.dev_ui_ids[i][0]) { continue; }
        if (pex_has(PEX_GROUP_UI) >= 0x00010000u && pex_avail(pex_ui_unregister)) {
            (void)pex_ui_unregister(s_um.dev_ui_ids[i]);
        }
        s_um.dev_ui_ids[i][0] = '\0';
    }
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
    um_dev_ui_register_for_driver(slot->desc.driver_name);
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

    char drv_name[sizeof(m->desc.driver_name)];
    cpy_str(drv_name, sizeof(drv_name), m->desc.driver_name);
    int drv_idx = driver_slot_get(drv_name, 0);
    meter_log_stream_close(&s_um.logger, dev_id);
    memset(m, 0, sizeof(*m));

    um_dev_ui_unregister_if_unused(drv_name);
    if (drv_idx >= 0 && s_um.drivers[drv_idx].reg_count > 0u) {
        s_um.drivers[drv_idx].reg_count--;
        driver_check_idle(drv_idx);
    }
    s_um.roster_dirty = 1u;
}

static int coord_ingest_samples(uint32_t dev_id, const meter_sample_t *samples, size_t count) {
    um_meter_t *m = meter_by_id(dev_id);
    if (!m || !samples || count == 0u) { return PEX_EINVAL; }

    uint32_t now_ms = pex_ms();
    m->last_hb_ms = now_ms;
    m->last_sample_ms = now_ms;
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
    meter_log_set_stream_sps(&s_um.logger, dev_id, sps);
    meter_log_set_stream_energy(&s_um.logger, dev_id, energy_nwh, charge_nah);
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
static void write_meter_schema(pex_jw_t *w, const um_meter_t *m, int mode) {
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
    {
        char ui_id[32];
        if (um_driver_ui_spec(m->desc.driver_name, ui_id, sizeof(ui_id),
                              NULL, 0u, NULL, 0u) &&
            um_dev_ui_find(ui_id) >= 0) {
            pex_jw_str(w, "pex_ui", ui_id);
        }
    }
    if (mode >= 1) {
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
            if (mode >= 2 || ch->scale_num != 1) {
                pex_jw_int(w, "scale_num", (int64_t)ch->scale_num);
            }
            pex_jw_int(w, "scale_den", (int64_t)ch->scale_den);
            pex_jw_int(w, "color_rgb", (int64_t)ch->color_rgb);
            pex_jw_bool(w, "default_on", ch->default_on);
            pex_jw_end(w);
        }
        pex_jw_end(w);
        if (mode >= 2 && m->have_sample) {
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
            if (st->pending_restart) {
                pex_jw_bool(w, "pending_restart", 1);
            }
            pex_jw_int(w, "log_samples", (int64_t)st->total_samples);
            pex_jw_int(w, "log_bytes", (int64_t)((uint64_t)st->sd_bytes_written +
                                                 (uint64_t)st->pd_bytes_written +
                                                 (uint64_t)meter_log_stream_rollup_bytes(st)));
            pex_jw_int(w, "log_t_start_us", (int64_t)st->first_ts_us);
            pex_jw_int(w, "log_t_end_us", (int64_t)st->last_ts_us);
            pex_jw_int(w, "tiers_mask", (int64_t)(st->tiers_mask ? st->tiers_mask : MLOG_TIER_BIT_RAW));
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
    if (pex_avail(pex_bus_has_subs) && !pex_bus_has_subs("usb_meter.adc")) {
        meter_live_batch_reset(&m->batch);
        m->last_adc_emit_ms = pex_ms();
        return;
    }
    uint8_t fmt = (m->batch.fmt == 2u) ? 2u : 1u;
    uint32_t stride = (uint32_t)meter_live_batch_stride(fmt, m->desc.n_channels);
    int use_psram = (s_um.qbuf != NULL);
    char  *b64_buf  = use_psram ? s_um.qbuf->live_b64  : s_b64_buf;
    size_t b64_cap  = use_psram ? sizeof(s_um.qbuf->live_b64) : sizeof(s_b64_buf);
    char  *emit_buf = use_psram ? s_um.qbuf->live_emit : s_emit_buf;
    size_t emit_cap = use_psram ? UM_LIVE_FRAME_PSRAM  : UM_LIVE_FRAME_MAX;
    const uint8_t *raw_buf = meter_live_batch_buf(&m->batch);
    size_t b64_len = meter_log_b64_encode(raw_buf, m->batch.len, b64_buf, b64_cap);
    if (b64_len == 0u) {
        m->live_drops++;
        meter_live_batch_reset(&m->batch);
        return;
    }
    pex_jw_t w;
    pex_jw_init(&w, emit_buf, emit_cap);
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
    pex_jw_str(&w, "b64", b64_buf);
    pex_jw_end(&w);
    int len = pex_jw_finish(&w);
    if (len > 0 && (size_t)len <= emit_cap) {
        if (pex_bus_emit("usb_meter.adc", emit_buf) != PEX_OK) {
            m->live_drops++;
        }
    } else {
        m->live_drops++;
    }
    meter_live_batch_reset(&m->batch);
    if (!m->batch.ext_raw && s_um.qbuf) {
        int slot = (int)(m - s_um.meters);
        if (slot >= 0 && (unsigned)slot < METER_MAX_DEVICES) {
            m->batch.ext_raw = s_um.qbuf->live_raw[slot];
            m->batch.ext_cap = METER_LIVE_PSRAM_RAW_CAP;
        }
    }
    m->last_adc_emit_ms = pex_ms();
}

static void emit_readout(um_meter_t *m) {
    if (!m->have_sample) { return; }
    if (pex_avail(pex_bus_has_subs) && !pex_bus_has_subs("usb_meter.readout")) {
        m->last_readout_ms = pex_ms();
        return;
    }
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
    if (pex_avail(pex_bus_has_subs) && !pex_bus_has_subs("usb_meter.pd")) {
        m->pd_q_head = 0u;
        m->pd_q_cnt = 0u;
        return;
    }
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
static um_qbuf_t *ensure_qbuf(void) {
    if (!s_um.qbuf) {
        s_um.qbuf = (um_qbuf_t *)pexfs_psram_alloc_cb(sizeof(um_qbuf_t));
    }
    return s_um.qbuf;
}

static uint8_t *qbuf_io(void) {
    return s_um.qbuf ? s_um.qbuf->io_buf : s_um.qjob.io_buf;
}
static size_t qbuf_io_cap(void) {
    return s_um.qbuf ? sizeof(s_um.qbuf->io_buf) : sizeof(s_um.qjob.io_buf);
}
static mrol_record_t *qbuf_recs(void) {
    return s_um.qbuf ? s_um.qbuf->recs : s_um.qjob.out.mrol_recs;
}
static uint16_t qbuf_recs_cap(void) {
    return s_um.qbuf ? (uint16_t)UM_MROL_PSRAM_RECS : (uint16_t)UM_MROL_SRAM_RECS;
}
static uint8_t *qbuf_wire(void) {
    return s_um.qbuf ? s_um.qbuf->wire : s_sync_q.qres.raw;
}
static size_t qbuf_wire_cap(void) {
    return s_um.qbuf ? sizeof(s_um.qbuf->wire) : sizeof(s_sync_q.qres.raw);
}
static char *qbuf_b64(void) {
    return s_um.qbuf ? s_um.qbuf->b64 : s_b64_buf;
}
static size_t qbuf_b64_cap(void) {
    return s_um.qbuf ? sizeof(s_um.qbuf->b64) : sizeof(s_b64_buf);
}
static char *qbuf_emit(void) {
    return s_um.qbuf ? s_um.qbuf->emit : s_emit_buf;
}
static size_t qbuf_emit_cap(void) {
    return s_um.qbuf ? sizeof(s_um.qbuf->emit) : sizeof(s_emit_buf);
}

static uint16_t clamp_max_frame(int64_t mf, int allow_psram) {
    if (mf <= 0) { return UM_QUERY_FRAME_MAX; }
    if (mf < (int64_t)UM_QUERY_FRAME_MIN) { mf = (int64_t)UM_QUERY_FRAME_MIN; }
    uint16_t hi = (allow_psram && s_um.qbuf != NULL) ? UM_QUERY_FRAME_PSRAM : UM_QUERY_FRAME_MAX;
    if (mf > (int64_t)hi) { mf = (int64_t)hi; }
    return (uint16_t)mf;
}

static meter_log_stream_t *find_active_stream_by_sid(const char *session_id) {
    if (!session_id || !session_id[0]) { return NULL; }
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (s_um.logger.streams[i].in_use && !s_um.logger.streams[i].sd_closing &&
            strcmp(s_um.logger.streams[i].session_id, session_id) == 0) {
            return &s_um.logger.streams[i];
        }
    }
    return NULL;
}

static uint16_t quant_nearest(int32_t v, int32_t base, int32_t step) {
    int64_t diff = (int64_t)v - (int64_t)base;
    if (diff <= 0) { return 0u; }
    uint64_t s = (step > 0) ? (uint64_t)step : 1ull;
    uint64_t q = ((uint64_t)diff + s / 2ull) / s;
    return (q > 65535ull) ? 65535u : (uint16_t)q;
}

static uint16_t quant_floor(int32_t v, int32_t base, int32_t step) {
    int64_t diff = (int64_t)v - (int64_t)base;
    if (diff <= 0) { return 0u; }
    uint64_t s = (step > 0) ? (uint64_t)step : 1ull;
    uint64_t q = (uint64_t)diff / s;
    return (q > 65535ull) ? 65535u : (uint16_t)q;
}

static uint16_t quant_ceil(int32_t v, int32_t base, int32_t step) {
    int64_t diff = (int64_t)v - (int64_t)base;
    if (diff <= 0) { return 0u; }
    uint64_t s = (step > 0) ? (uint64_t)step : 1ull;
    uint64_t q = ((uint64_t)diff + s - 1ull) / s;
    return (q > 65535ull) ? 65535u : (uint16_t)q;
}

/* Encode rollup buckets into fmt: 4 wire JSON strictly within max_frame bytes. */
static int encode_mrol_fmt4_json(char *out_json, size_t out_cap, uint16_t max_frame,
                                 uint32_t query_id, const char *source,
                                 const char *serial, const char *session_id,
                                 uint8_t tier_id, uint8_t n_ch_total, uint8_t req_ch_mask,
                                 uint64_t t0_us, uint64_t file_t_start_us,
                                 uint32_t total_est, uint32_t stride,
                                 const mrol_record_t *recs, uint16_t n_recs,
                                 uint32_t cursor_next, uint8_t done, uint8_t desc_order,
                                 uint32_t desc_orig_hi,
                                 uint8_t *wire_buf, size_t wire_cap,
                                 char *b64_buf, size_t b64_cap) {
    if (!out_json || out_cap < 64u) { return PEX_ENOSPC; }
    if (n_ch_total == 0u) { n_ch_total = 2u; }
    if (n_ch_total > METER_MAX_CHANNELS) { n_ch_total = METER_MAX_CHANNELS; }

    uint8_t all_mask = (uint8_t)((1u << n_ch_total) - 1u);
    uint8_t ch_mask = (req_ch_mask == 0u)
                          ? all_mask
                          : (uint8_t)((req_ch_mask | 0x03u) & all_mask);
    if (ch_mask == 0u) { ch_mask = all_mask; }

    uint8_t sel_ch[METER_MAX_CHANNELS];
    uint8_t n_sel = 0u;
    for (uint8_t c = 0; c < n_ch_total; c++) {
        if (ch_mask & (1u << c)) { sel_ch[n_sel++] = c; }
    }
    if (n_sel == 0u) { sel_ch[n_sel++] = 0u; ch_mask = 1u; }
    uint8_t minmax_ch = (n_sel >= 2u && n_ch_total >= 2u) ? 2u : n_sel;

    uint32_t wire_rec_sz = 3u + 2u * (uint32_t)n_sel + 4u * (uint32_t)minmax_ch;
    uint32_t bucket_us = meter_log_tier_bucket_us(tier_id);
    if (stride == 0u) { stride = 1u; }

    size_t frame_lim = max_frame;
    if (frame_lim == 0u || frame_lim > out_cap - 1u) { frame_lim = out_cap - 1u; }
    size_t jw_cap = frame_lim + 1u;
    if (jw_cap > out_cap) { jw_cap = out_cap; }

    uint16_t rec_start = 0u;
    uint16_t cur_n = n_recs;
    uint32_t cur_next = cursor_next;
    uint8_t  cur_done = done;

    /* Clamp to wire & base64 scratch capacities */
    uint32_t cap_by_wire = (uint32_t)(wire_cap / wire_rec_sz);
    uint32_t cap_by_b64 = (b64_cap > 4u) ? (uint32_t)((((b64_cap - 1u) / 4u) * 3u) / wire_rec_sz) : 0u;
    uint32_t hard_cap = (cap_by_wire < cap_by_b64) ? cap_by_wire : cap_by_b64;
    if (cur_n > hard_cap) {
        if (hard_cap == 0u) { return PEX_ENOSPC; }
        uint16_t drop = (uint16_t)(cur_n - hard_cap);
        cur_n = (uint16_t)hard_cap;
        cur_done = 0u;
        if (desc_order) {
            rec_start = (uint16_t)(rec_start + drop);
            uint32_t first_b = recs[rec_start].bucket_idx;
            cur_next = (desc_orig_hi >= first_b) ? (desc_orig_hi - first_b + 1u) : (cursor_next + 1u);
        } else {
            cur_next = recs[rec_start + cur_n].bucket_idx;
        }
    }

    for (int attempt = 0; attempt < 32; attempt++) {
        const mrol_record_t *slice = recs + rec_start;
        int32_t q_base[METER_MAX_CHANNELS];
        int32_t q_step[METER_MAX_CHANNELS];
        if (cur_n == 0u) {
            for (uint8_t s = 0; s < n_sel; s++) { q_base[s] = 0; q_step[s] = 1; }
        } else {
            for (uint8_t s = 0; s < n_sel; s++) {
                uint8_t c = sel_ch[s];
                int32_t lo = slice[0].mean[c];
                int32_t hi = lo;
                for (uint16_t i = 0; i < cur_n; i++) {
                    int32_t m = slice[i].mean[c];
                    if (m < lo) { lo = m; }
                    if (m > hi) { hi = m; }
                    if (s < minmax_ch && c < MROL_MINMAX_CH) {
                        if (slice[i].min[c] < lo) { lo = slice[i].min[c]; }
                        if (slice[i].max[c] > hi) { hi = slice[i].max[c]; }
                    }
                }
                uint64_t span = (uint64_t)((int64_t)hi - (int64_t)lo);
                uint64_t step64 = (span == 0ull) ? 1ull : ((span + 65534ull) / 65535ull);
                q_base[s] = lo;
                q_step[s] = (step64 > 0x7FFFFFFFull) ? 0x7FFFFFFF : (int32_t)step64;
            }
        }

        size_t wire_len = 0u;
        for (uint16_t i = 0; i < cur_n; i++) {
            uint8_t *p = wire_buf + wire_len;
            uint8_t d_idx = (i == 0u) ? 0u : (uint8_t)(slice[i].bucket_idx - slice[i - 1u].bucket_idx);
            p[0] = d_idx;
            wr_u16_le(p + 1, slice[i].count);
            p += 3;
            for (uint8_t s = 0; s < n_sel; s++) {
                uint8_t c = sel_ch[s];
                uint16_t mq = quant_nearest(slice[i].mean[c], q_base[s], q_step[s]);
                wr_u16_le(p, mq);
                p += 2;
            }
            for (uint8_t s = 0; s < minmax_ch; s++) {
                uint8_t c = sel_ch[s];
                uint16_t mnq = quant_floor(slice[i].min[c], q_base[s], q_step[s]);
                uint16_t mxq = quant_ceil(slice[i].max[c], q_base[s], q_step[s]);
                if (mnq > mxq) { mnq = mxq; }
                wr_u16_le(p, mnq);
                wr_u16_le(p + 2, mxq);
                p += 4;
            }
            wire_len += wire_rec_sz;
        }

        size_t b64_len = (wire_len > 0u)
                             ? meter_log_b64_encode(wire_buf, wire_len, b64_buf, b64_cap)
                             : 0u;
        if (wire_len == 0u) { b64_buf[0] = '\0'; }

        if (wire_len == 0u || b64_len > 0u) {
            uint32_t first_idx = (cur_n > 0u) ? slice[0].bucket_idx : 0u;
            uint64_t f_start = (cur_n > 0u) ? (t0_us + (uint64_t)slice[0].bucket_idx * (uint64_t)bucket_us) : 0ull;
            uint64_t f_end   = (cur_n > 0u) ? (t0_us + (uint64_t)slice[cur_n - 1u].bucket_idx * (uint64_t)bucket_us) : 0ull;

            pex_jw_t w;
            pex_jw_init(&w, out_json, jw_cap);
            pex_jw_obj(&w, NULL);
            if (query_id > 0u) { pex_jw_int(&w, "query_id", (int64_t)query_id); }
            pex_jw_str(&w, "source", source ? source : "sd");
            if (serial && serial[0]) { pex_jw_str(&w, "serial", serial); }
            if (session_id && session_id[0]) { pex_jw_str(&w, "session_id", session_id); }
            pex_jw_str(&w, "tier", meter_log_tier_name(tier_id));
            pex_jw_int(&w, "bucket_us", (int64_t)bucket_us);
            pex_jw_int(&w, "fmt", 4);
            pex_jw_int(&w, "n_ch", (int64_t)n_sel);
            pex_jw_int(&w, "ch_mask", (int64_t)ch_mask);
            pex_jw_int(&w, "minmax_ch", (int64_t)minmax_ch);
            pex_jw_int(&w, "t0_us", (int64_t)t0_us);
            if (file_t_start_us > 0u) { pex_jw_int(&w, "file_t_start_us", (int64_t)file_t_start_us); }
            pex_jw_int(&w, "first_idx", (int64_t)first_idx);
            pex_jw_int(&w, "t_start_us", (int64_t)f_start);
            pex_jw_int(&w, "t_end_us", (int64_t)f_end);
            pex_jw_int(&w, "n", (int64_t)cur_n);
            pex_jw_int(&w, "total", (int64_t)total_est);
            pex_jw_int(&w, "stride", (int64_t)wire_rec_sz);
            pex_jw_int(&w, "fold_stride", (int64_t)stride);
            if (desc_order) { pex_jw_str(&w, "order", "desc"); }
            pex_jw_int(&w, "cursor_next", (int64_t)(cur_done ? 0u : cur_next));
            pex_jw_bool(&w, "done", cur_done);
            pex_jw_arr(&w, "q_base");
            for (uint8_t s = 0; s < n_sel; s++) { pex_jw_int(&w, NULL, (int64_t)q_base[s]); }
            pex_jw_end(&w);
            pex_jw_arr(&w, "q_step");
            for (uint8_t s = 0; s < n_sel; s++) { pex_jw_int(&w, NULL, (int64_t)q_step[s]); }
            pex_jw_end(&w);
            pex_jw_str(&w, "b64", b64_len ? b64_buf : "");
            pex_jw_end(&w);

            int jlen = pex_jw_finish(&w);
            if (jlen > 0 && (size_t)jlen <= frame_lim) {
                return jlen;
            }
        }
        if (cur_n <= 1u) {
            return PEX_ENOSPC;
        }
        /* Shrink record count and retry so JSON strictly fits <= max_frame.
         * For desc_order, drop from the OLDEST end (front of ascending slice) so the
         * right edge stays contiguous with the previous (newer) page and cursor_next
         * remains a valid desc backward offset from desc_orig_hi. */
        uint16_t shrink = (cur_n > 16u && attempt < 4) ? (uint16_t)(cur_n / 4u) : 1u;
        if (shrink >= cur_n) { shrink = (uint16_t)(cur_n - 1u); }
        cur_n = (uint16_t)(cur_n - shrink);
        cur_done = 0u;
        if (desc_order) {
            rec_start = (uint16_t)(rec_start + shrink);
            uint32_t first_b = recs[rec_start].bucket_idx;
            cur_next = (desc_orig_hi >= first_b) ? (desc_orig_hi - first_b + 1u) : (cursor_next + 1u);
        } else {
            cur_next = recs[rec_start + cur_n].bucket_idx;
        }
    }
    return PEX_ENOSPC;
}

/* ---- Superseding helpers ------------------------------------------------- */
static void qjob_bus_emit(uint64_t caller, int32_t rid, const char *topic, const char *json) {
    if (caller != 0u && pex_avail(pex_bus_emit_to)) {
        (void)pex_bus_emit_to(caller, rid, topic, json);
        return;
    }
    (void)pex_bus_emit(topic, json);
}

static void qjob_emit_cancelled(uint32_t query_id, uint8_t is_mpd, uint64_t caller, int32_t rid) {
    if (query_id == 0u) { return; }
    pex_jw_t w;
    pex_jw_init(&w, s_emit_buf, UM_QUERY_FRAME_MAX);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "query_id", (int64_t)query_id);
    pex_jw_bool(&w, "cancelled", 1);
    pex_jw_bool(&w, "done", 1);
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) {
        qjob_bus_emit(caller, rid, is_mpd ? "usb_meter.pd_chunk" : "usb_meter.log_chunk", s_emit_buf);
    }
}

static void qjob_load_req(const um_qjob_req_t *req) {
    um_qjob_t *q = &s_um.qjob;
    memset(q, 0, sizeof(*q));
    q->fd = -1;
    q->query_id = req->query_id;
    q->caller = req->caller;
    q->rid = req->rid;
    q->is_mpd = req->is_mpd;
    q->tier = req->tier;
    q->ch_mask = req->ch_mask;
    q->req_fmt = req->req_fmt;
    q->desc_order = req->desc_order;
    q->max_frame = req->max_frame;
    cpy_str(q->path, sizeof(q->path), req->path);
    cpy_str(q->serial, sizeof(q->serial), req->serial);
    cpy_str(q->session_id, sizeof(q->session_id), req->session_id);
    q->t_start_us = req->t_start_us;
    q->t_end_us = req->t_end_us;
    q->max_points = req->max_points;
    q->cursor = req->cursor;
    if (req->is_mpd) {
        q->state = QJOB_MPD_QUEUED;
    } else if (req->tier >= MLOG_TIER_100MS && req->tier <= MLOG_TIER_1M) {
        q->state = QJOB_MROL_QUEUED;
    } else {
        q->state = QJOB_MLOG_QUEUED;
    }
}

static void qjob_promote_next(void) {
    if (s_um.qjob.state != QJOB_IDLE || !s_um.qjob_next.valid) { return; }
    um_qjob_req_t req = s_um.qjob_next;
    s_um.qjob_next.valid = 0u;
    qjob_load_req(&req);
}

static int qjob_is_swappable(um_qjob_state_t st) {
    return st == QJOB_MLOG_QUEUED || st == QJOB_MPD_QUEUED ||
           st == QJOB_MROL_QUEUED || st == QJOB_YIELDED;
}

static int qjob_submit_req(const um_qjob_req_t *req_in, int supersede, char *reply, size_t cap) {
    um_qjob_req_t req = *req_in;
    req.caller = pex_avail(pex_bus_caller) ? pex_bus_caller() : 0u;
    req.rid    = pex_avail(pex_bus_caller_id) ? pex_bus_caller_id() : 0;
    if (s_um.qjob.state == QJOB_IDLE) {
        qjob_load_req(&req);
    } else if (!supersede) {
        return reply_err(reply, cap, "busy", "another SD query is in progress");
    } else if (qjob_is_swappable(s_um.qjob.state)) {
        if (s_um.qjob_next.valid) {
            qjob_emit_cancelled(s_um.qjob_next.query_id, s_um.qjob_next.is_mpd,
                                s_um.qjob_next.caller, s_um.qjob_next.rid);
            s_um.qjob_next.valid = 0u;
        }
        uint32_t old_id = s_um.qjob.query_id;
        uint8_t was_mpd = s_um.qjob.is_mpd;
        uint64_t old_caller = s_um.qjob.caller;
        int32_t old_rid = s_um.qjob.rid;
        if (s_um.qjob.fd >= 0) {
            pex_fs_close(s_um.qjob.fd);
            s_um.qjob.fd = -1;
        }
        s_um.qjob.state = QJOB_IDLE;
        qjob_emit_cancelled(old_id, was_mpd, old_caller, old_rid);
        qjob_load_req(&req);
    } else {
        /* SD op is mid-flight: cancel on callback completion and swap in req */
        if (s_um.qjob_next.valid) {
            qjob_emit_cancelled(s_um.qjob_next.query_id, s_um.qjob_next.is_mpd,
                                s_um.qjob_next.caller, s_um.qjob_next.rid);
        }
        s_um.qjob_next = req;
        s_um.qjob_next.valid = 1u;
        s_um.qjob.cancel_pending = 1u;
    }

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "pending", 1);
    pex_jw_int(&w, "query_id", (int64_t)req.query_id);
    pex_jw_str(&w, "event", req.is_mpd ? "usb_meter.pd_chunk" : "usb_meter.log_chunk");
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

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
        qjob_bus_emit(q->caller, q->rid, q->is_mpd ? "usb_meter.pd_chunk" : "usb_meter.log_chunk", s_emit_buf);
    }
    q->state = QJOB_IDLE;
    qjob_promote_next();
}

static uint8_t *qjob_raw_buf(um_qjob_t *q) {
    return s_um.qbuf ? s_um.qbuf->wire : q->out.res.raw;
}
static size_t qjob_raw_cap(um_qjob_t *q) {
    return s_um.qbuf ? sizeof(s_um.qbuf->wire) : sizeof(q->out.res.raw);
}

static uint64_t find_session_t_start_us(const char *serial, const char *session_id) {
    meter_log_stream_t *st = (session_id && session_id[0])
                                 ? find_active_stream_by_sid(session_id)
                                 : NULL;
    if (st && st->first_ts_us > 0u) { return st->first_ts_us; }
    for (uint32_t i = 0; i < s_um.logger.n_sessions; i++) {
        const meter_log_session_t *se = &s_um.logger.sessions[i];
        if (session_id && session_id[0] && strcmp(se->session_id, session_id) == 0 &&
            (!serial || !serial[0] || strcmp(se->serial, serial) == 0)) {
            if (se->t_start_us > 0u) { return se->t_start_us; }
        }
    }
    return 0u;
}

static void backfill_session_t_start_us(const char *serial, const char *session_id, uint64_t ts_us) {
    if (ts_us == 0u || !session_id || !session_id[0]) { return; }
    for (uint32_t i = 0; i < s_um.logger.n_sessions; i++) {
        meter_log_session_t *se = &s_um.logger.sessions[i];
        if (strcmp(se->session_id, session_id) == 0 &&
            (!serial || !serial[0] || strcmp(se->serial, serial) == 0)) {
            if (se->t_start_us == 0u) { se->t_start_us = ts_us; }
            break;
        }
    }
}

static uint32_t raw_max_points_for_frame(uint16_t max_frame, uint8_t n_ch, uint8_t fmt,
                                         const char *serial, const char *session_id,
                                         size_t wire_cap, size_t b64_cap,
                                         uint32_t req_max_points) {
    uint32_t pt_bytes = (fmt == 2u)
                            ? (2u + 4u * (uint32_t)n_ch)
                            : (12u + 4u * (uint32_t)n_ch);
    size_t mf = max_frame ? (size_t)max_frame : UM_QUERY_FRAME_MAX;
    size_t env = 384u + (serial ? strlen(serial) : 0u) + (session_id ? strlen(session_id) : 0u);
    size_t b64_lim = (mf > env) ? (mf - env) : 64u;
    if (b64_cap > 1u && b64_lim > b64_cap - 1u) { b64_lim = b64_cap - 1u; }
    size_t raw_lim = (b64_lim / 4u) * 3u;
    if (raw_lim > 3u) { raw_lim -= 3u; }
    if (raw_lim > wire_cap) { raw_lim = wire_cap; }
    uint32_t cap_pts = (uint32_t)(raw_lim / pt_bytes);
    if (cap_pts == 0u) { cap_pts = 1u; }
    if (req_max_points > 0u && cap_pts > req_max_points) { cap_pts = req_max_points; }
    return cap_pts;
}

static void qjob_emit_mlog_result(void) {
    um_qjob_t *q = &s_um.qjob;
    if (q->fd >= 0) { pex_fs_close(q->fd); q->fd = -1; }
    uint8_t fmt = (q->raw_fmt_actual == 2u) ? 2u : 1u;
    uint32_t pt_stride = (fmt == 2u)
                             ? (2u + 4u * (uint32_t)q->out.res.n_channels)
                             : (12u + 4u * (uint32_t)q->out.res.n_channels);
    char *ebuf = qbuf_emit();
    size_t ecap = qbuf_emit_cap();
    char *bbuf = qbuf_b64();
    size_t bcap = qbuf_b64_cap();
    const uint8_t *rbuf = qjob_raw_buf(q);
    size_t lim = q->max_frame ? (size_t)q->max_frame : UM_QUERY_FRAME_MAX;
    if (lim + 1u > ecap) { lim = ecap - 1u; }

    uint64_t file_t_start = q->hdr.mlog.start_ts_us;
    if (file_t_start == 0u) {
        file_t_start = find_session_t_start_us(q->serial, q->session_id);
    }

    uint32_t orig_n = q->out.res.n_points;
    uint32_t cur_n = orig_n;
    uint32_t drop_front = 0u;
    uint32_t cur_next = q->out.res.cursor_next;
    uint8_t  cur_done = q->out.res.done;
    uint64_t cur_t0 = q->out.res.t0_us;
    uint64_t cur_t_start = q->out.res.t_start_us;
    uint64_t cur_t_end = q->out.res.t_end_us;
    uint32_t stride_eff = q->stride ? q->stride : 1u;

    for (int attempt = 0; attempt < 32; attempt++) {
        const uint8_t *slice = rbuf + (size_t)drop_front * pt_stride;
        size_t raw_len = (size_t)cur_n * pt_stride;
        size_t b64_len = raw_len ? meter_log_b64_encode(slice, raw_len, bbuf, bcap) : 0u;
        if (raw_len == 0u) { bbuf[0] = '\0'; }

        if (raw_len == 0u || b64_len > 0u) {
            pex_jw_t w;
            pex_jw_init(&w, ebuf, lim + 1u);
            pex_jw_obj(&w, NULL);
            pex_jw_int(&w, "query_id", (int64_t)q->query_id);
            pex_jw_str(&w, "source", "sd");
            pex_jw_str(&w, "serial", q->serial);
            pex_jw_str(&w, "session_id", q->session_id);
            pex_jw_str(&w, "tier", "raw");
            pex_jw_int(&w, "fmt", (int64_t)fmt);
            pex_jw_int(&w, "n_ch", (int64_t)q->out.res.n_channels);
            pex_jw_int(&w, "stride", (int64_t)pt_stride);
            pex_jw_int(&w, "t0_us", (int64_t)cur_t0);
            if (file_t_start > 0u) { pex_jw_int(&w, "file_t_start_us", (int64_t)file_t_start); }
            if (fmt == 2u) { pex_jw_int(&w, "seq0", (int64_t)q->raw_seq0); }
            pex_jw_int(&w, "t_start_us", (int64_t)cur_t_start);
            pex_jw_int(&w, "t_end_us", (int64_t)cur_t_end);
            pex_jw_int(&w, "n", (int64_t)cur_n);
            pex_jw_int(&w, "total", (int64_t)q->out.res.total_records);
            pex_jw_int(&w, "decimate", (int64_t)q->out.res.stride_records);
            if (q->desc_order) { pex_jw_str(&w, "order", "desc"); }
            pex_jw_int(&w, "cursor_next", (int64_t)(cur_done ? 0u : cur_next));
            pex_jw_bool(&w, "done", cur_done);
            pex_jw_str(&w, "b64", b64_len ? bbuf : "");
            pex_jw_end(&w);
            int jlen = pex_jw_finish(&w);
            if (jlen > 0 && (size_t)jlen <= lim) {
                qjob_bus_emit(q->caller, q->rid, "usb_meter.log_chunk", ebuf);
                q->state = QJOB_IDLE;
                qjob_promote_next();
                return;
            }
        }
        if (cur_n <= 1u) {
            break;
        }
        uint32_t shrink = (cur_n > 16u && attempt < 4) ? (cur_n / 4u) : 1u;
        if (shrink >= cur_n) { shrink = cur_n - 1u; }
        cur_n -= shrink;
        cur_done = 0u;
        if (q->desc_order) {
            drop_front += shrink;
            uint32_t kept_lo = q->range_lo + drop_front * stride_eff;
            if (kept_lo >= q->range_hi && q->range_hi > q->range_lo) {
                kept_lo = q->range_hi - 1u;
            }
            cur_next = (q->desc_orig_hi > kept_lo)
                           ? (q->desc_orig_hi - kept_lo)
                           : (q->cursor + 1u);
            const uint8_t *ns = rbuf + (size_t)drop_front * pt_stride;
            cur_t0 = rd_u64_le(ns);
            cur_t_start = cur_t0;
            cur_t_end = rd_u64_le(ns + (size_t)(cur_n - 1u) * pt_stride);
        } else {
            uint32_t dropped = orig_n - cur_n;
            if (stride_eff <= 1u) {
                cur_next = (q->pos >= dropped) ? (q->pos - dropped) : q->range_lo;
            } else {
                uint32_t page_start = (q->cursor >= q->range_lo) ? q->cursor : q->range_lo;
                uint32_t next_pos = page_start + cur_n * stride_eff;
                cur_next = (next_pos < q->pos) ? next_pos : q->pos;
            }
            if (fmt == 2u) {
                uint64_t ts = cur_t0;
                for (uint32_t i = 1u; i < cur_n; i++) {
                    ts += (uint64_t)rd_u16_le(rbuf + (size_t)i * pt_stride);
                }
                cur_t_end = ts;
            } else {
                cur_t_end = rd_u64_le(rbuf + (size_t)(cur_n - 1u) * pt_stride);
            }
        }
    }
    qjob_abort(PEX_ENOSPC);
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
    if (any_meter_streaming() && q->step_budget >= 8u) { return 1; }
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
    size_t cap = qbuf_io_cap();
    if (len > cap) { len = cap; }
    if (qjob_should_yield(q)) {
        q->yield_resume_state = next_state;
        q->yield_read_len = len;
        q->yield_op = 2u;
        q->step_budget = 0u;
        q->state = QJOB_YIELDED;
        return;
    }
    q->state = next_state;
    qjob_dispatch(pex_fs_read(q->fd, qbuf_io(), len, qjob_cb, NULL));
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
        qjob_dispatch(pex_fs_read(q->fd, qbuf_io(), q->yield_read_len, qjob_cb, NULL));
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
    if (pex_jw_finish(&w) > 0) { qjob_bus_emit(q->caller, q->rid, "usb_meter.pd_chunk", s_emit_buf); }
    q->state = QJOB_IDLE;
    qjob_promote_next();
}

/* ---- Rollup (MROL) folder & async query helpers -------------------------- */
static uint16_t mrol_compute_max_out(uint16_t max_frame, uint8_t n_ch_total,
                                     uint8_t req_ch_mask, const char *serial,
                                     const char *session_id, uint16_t hard_cap) {
    uint8_t all_mask = (uint8_t)((1u << n_ch_total) - 1u);
    uint8_t cm = (req_ch_mask == 0u) ? all_mask : (uint8_t)((req_ch_mask | 0x03u) & all_mask);
    if (cm == 0u) { cm = all_mask; }
    uint8_t n_sel = 0u;
    for (uint8_t c = 0; c < n_ch_total; c++) { if (cm & (1u << c)) { n_sel++; } }
    if (n_sel == 0u) { n_sel = 1u; }
    uint8_t mm = (n_sel >= 2u && n_ch_total >= 2u) ? 2u : n_sel;
    uint32_t wire_rec_sz = 3u + 2u * (uint32_t)n_sel + 4u * (uint32_t)mm;
    size_t env = 448u + (serial ? strlen(serial) : 0u) + (session_id ? strlen(session_id) : 0u) +
                 (size_t)n_sel * 24u;
    size_t b64_budget = (max_frame > env) ? (max_frame - env) : 64u;
    uint32_t raw_budget = (uint32_t)((b64_budget / 4u) * 3u);
    if (raw_budget > 3u) { raw_budget -= 3u; }
    uint32_t recs = raw_budget / wire_rec_sz;
    if (recs == 0u) { recs = 1u; }
    if (recs > hard_cap) { recs = hard_cap; }
    return (uint16_t)recs;
}

static int qjob_mrol_flush_fold(um_qjob_t *q) {
    if (!q->mrol_have_fold) { return 1; }
    mrol_record_t *out = qbuf_recs();
    mrol_record_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.bucket_idx = q->mrol_fold_bidx;
    rec.count = (q->mrol_fold_cnt > 65535u) ? 65535u : (uint16_t)q->mrol_fold_cnt;
    uint8_t n_ch = q->hdr.mrol.n_channels;
    uint8_t mm = q->hdr.mrol.minmax_ch;
    for (uint8_t c = 0; c < n_ch; c++) {
        rec.mean[c] = (q->mrol_fold_cnt > 0u)
                          ? (int32_t)(q->bucket_sum[c] / (int64_t)q->mrol_fold_cnt)
                          : 0;
    }
    for (uint8_t c = 0; c < mm; c++) {
        rec.min[c] = q->mrol_fold_min[c];
        rec.max[c] = q->mrol_fold_max[c];
    }
    q->mrol_have_fold = 0u;

    if (q->mrol_n_out > 0u) {
        uint32_t prev = out[q->mrol_n_out - 1u].bucket_idx;
        if (rec.bucket_idx <= prev) { return 1; }
        if (rec.bucket_idx - prev > 255u) {
            if (q->desc_order) {
                /* Keep the NEWEST contiguous run in [eff_lo..eff_hi]; next page fetches < rec.bucket_idx */
                q->mrol_n_out = 0u;
                q->mrol_desc_gap = 1u;
            } else {
                q->mrol_stopped = 1u;
                q->mrol_stop_next = rec.bucket_idx;
                return 0;
            }
        }
    }
    if (q->mrol_n_out >= q->mrol_max_out) {
        q->mrol_stopped = 1u;
        q->mrol_stop_next = rec.bucket_idx;
        return 0;
    }
    out[q->mrol_n_out++] = rec;
    return 1;
}

static int qjob_mrol_feed_rec(um_qjob_t *q, const mrol_record_t *r) {
    if (q->mrol_stopped || q->mrol_hit_hi) { return 0; }
    if (r->bucket_idx < q->start_idx) { return 1; }
    if (q->want_hi_idx != 0xFFFFFFFFu && r->bucket_idx > q->want_hi_idx) {
        q->mrol_hit_hi = 1u;
        return 0;
    }
    mrol_record_t *out = qbuf_recs();
    if (q->stride <= 1u) {
        if (q->mrol_n_out > 0u) {
            uint32_t prev = out[q->mrol_n_out - 1u].bucket_idx;
            if (r->bucket_idx <= prev) { return 1; }
            if (r->bucket_idx - prev > 255u) {
                if (q->desc_order) {
                    /* Keep the NEWEST contiguous run in [eff_lo..eff_hi]; next page fetches < r->bucket_idx */
                    q->mrol_n_out = 0u;
                    q->mrol_desc_gap = 1u;
                } else {
                    q->mrol_stopped = 1u;
                    q->mrol_stop_next = r->bucket_idx;
                    return 0;
                }
            }
        }
        if (q->mrol_n_out >= q->mrol_max_out) {
            q->mrol_stopped = 1u;
            q->mrol_stop_next = r->bucket_idx;
            return 0;
        }
        out[q->mrol_n_out++] = *r;
        return 1;
    }

    uint32_t grp = r->bucket_idx / q->stride;
    if (q->mrol_have_fold && grp != q->mrol_fold_grp) {
        if (!qjob_mrol_flush_fold(q)) { return 0; }
    }
    uint8_t n_ch = q->hdr.mrol.n_channels;
    uint8_t mm = q->hdr.mrol.minmax_ch;
    uint32_t cnt = r->count ? (uint32_t)r->count : 1u;
    if (!q->mrol_have_fold) {
        q->mrol_have_fold = 1u;
        q->mrol_fold_grp = grp;
        q->mrol_fold_bidx = r->bucket_idx;
        q->mrol_fold_cnt = cnt;
        for (uint8_t c = 0; c < n_ch; c++) {
            q->bucket_sum[c] = (int64_t)r->mean[c] * (int64_t)cnt;
        }
        for (uint8_t c = 0; c < mm; c++) {
            q->mrol_fold_min[c] = r->min[c];
            q->mrol_fold_max[c] = r->max[c];
        }
    } else {
        q->mrol_fold_cnt += cnt;
        for (uint8_t c = 0; c < n_ch; c++) {
            q->bucket_sum[c] += (int64_t)r->mean[c] * (int64_t)cnt;
        }
        for (uint8_t c = 0; c < mm; c++) {
            if (r->min[c] < q->mrol_fold_min[c]) { q->mrol_fold_min[c] = r->min[c]; }
            if (r->max[c] > q->mrol_fold_max[c]) { q->mrol_fold_max[c] = r->max[c]; }
        }
    }
    return 1;
}

static void qjob_mrol_ram_cb(void *ctx, const mrol_record_t *rec) {
    (void)qjob_mrol_feed_rec((um_qjob_t *)ctx, rec);
}

static void qjob_emit_mrol_result(um_qjob_t *q, const char *source) {
    if (q->fd >= 0) { pex_fs_close(q->fd); q->fd = -1; }
    uint8_t done = q->mrol_stopped ? 0u : 1u;
    uint32_t cnext = q->mrol_stopped ? q->mrol_stop_next : 0u;
    if (q->desc_order) {
        if (q->mrol_desc_gap && q->mrol_n_out > 0u) {
            uint32_t first_b = qbuf_recs()[0].bucket_idx;
            done = 0u;
            cnext = (q->desc_orig_hi >= first_b)
                        ? (q->desc_orig_hi - first_b + 1u)
                        : (q->cursor + 1u);
        } else if (q->start_idx <= q->desc_orig_lo) {
            done = 1u;
            cnext = 0u;
        } else {
            done = 0u;
            cnext = (q->desc_orig_hi >= q->start_idx)
                        ? (q->desc_orig_hi - q->start_idx + 1u)
                        : (q->cursor + 1u);
        }
    }
    uint64_t file_t_start = q->hdr.mrol.t0_us;
    uint64_t sess_t0 = find_session_t_start_us(q->serial, q->session_id);
    if (sess_t0 > 0u && (file_t_start == 0u || sess_t0 < file_t_start)) {
        file_t_start = sess_t0;
    }
    char *ebuf = qbuf_emit();
    size_t ecap = qbuf_emit_cap();
    int jlen = encode_mrol_fmt4_json(
        ebuf, ecap, q->max_frame ? q->max_frame : UM_QUERY_FRAME_MAX,
        q->query_id, source, q->serial, q->session_id,
        q->tier, q->hdr.mrol.n_channels, q->ch_mask,
        q->hdr.mrol.t0_us, file_t_start, q->mrol_total_est, q->stride,
        qbuf_recs(), q->mrol_n_out, cnext, done, q->desc_order, q->desc_orig_hi,
        qbuf_wire(), qbuf_wire_cap(), qbuf_b64(), qbuf_b64_cap());
    if (jlen > 0) {
        qjob_bus_emit(q->caller, q->rid, "usb_meter.log_chunk", ebuf);
    } else {
        qjob_abort(jlen < 0 ? jlen : PEX_ENOSPC);
        return;
    }
    q->state = QJOB_IDLE;
    qjob_promote_next();
}

static void qjob_mrol_finish(um_qjob_t *q, const char *source) {
    /* Merge unflushed RAM tail + open accumulator for active streams so live-edge
     * viewport queries never have a blank tail! */
    if (!q->mrol_stopped && !q->mrol_hit_hi) {
        meter_log_stream_t *st = find_active_stream_by_sid(q->session_id);
        if (st && st->mrol && q->tier >= MLOG_TIER_100MS && q->tier <= MLOG_TIER_1M) {
            uint32_t tail_min = q->start_idx;
            if (q->mrol_have_disk_bidx && q->mrol_last_disk_bidx + 1u > tail_min) {
                tail_min = q->mrol_last_disk_bidx + 1u;
            }
            (void)meter_log_mrol_ram_tail(st, q->tier, tail_min, q->want_hi_idx,
                                          qjob_mrol_ram_cb, q);
        }
    }
    if (!q->mrol_stopped) {
        (void)qjob_mrol_flush_fold(q);
    }
    qjob_emit_mrol_result(q, source);
}

static void qjob_mrol_init_params(um_qjob_t *q, uint64_t t0_us, uint8_t n_ch, uint8_t mm) {
    uint32_t bus = meter_log_tier_bucket_us(q->tier);
    q->hdr.mrol.t0_us = t0_us;
    q->hdr.mrol.n_channels = n_ch;
    q->hdr.mrol.minmax_ch = mm;
    q->hdr.mrol.bucket_us = bus;
    q->mrol_n_out = 0u;
    q->mrol_have_fold = 0u;
    q->mrol_stopped = 0u;
    q->mrol_hit_hi = 0u;
    q->mrol_have_disk_bidx = 0u;
    q->mrol_last_disk_bidx = 0u;
    q->mrol_desc_gap = 0u;
    q->mrol_stop_next = 0u;
    q->mrol_max_out = mrol_compute_max_out(
        q->max_frame ? q->max_frame : UM_QUERY_FRAME_MAX,
        n_ch, q->ch_mask, q->serial, q->session_id, qbuf_recs_cap());

    q->want_lo_idx = (q->t_start_us > t0_us && bus > 0u)
                         ? (uint32_t)((q->t_start_us - t0_us) / (uint64_t)bus)
                         : 0u;
    if (q->t_end_us > 0u && bus > 0u) {
        if (q->t_end_us < t0_us) {
            q->want_hi_idx = 0u;
            q->mrol_hit_hi = 1u;
        } else {
            q->want_hi_idx = (uint32_t)((q->t_end_us - t0_us) / (uint64_t)bus);
        }
    } else {
        q->want_hi_idx = 0xFFFFFFFFu;
    }
    q->start_idx = (q->cursor > q->want_lo_idx) ? q->cursor : q->want_lo_idx;

    /* Estimate total buckets in range and compute fold stride in [1 .. 255] */
    uint32_t span_b = 0u;
    if (q->want_hi_idx != 0xFFFFFFFFu) {
        span_b = (q->want_hi_idx >= q->want_lo_idx) ? (q->want_hi_idx - q->want_lo_idx + 1u) : 0u;
    } else {
        meter_log_stream_t *st = find_active_stream_by_sid(q->session_id);
        if (st && st->last_ts_us >= t0_us && bus > 0u) {
            uint32_t live_hi = (uint32_t)((st->last_ts_us - t0_us) / (uint64_t)bus);
            span_b = (live_hi >= q->want_lo_idx) ? (live_hi - q->want_lo_idx + 1u) : 0u;
        } else if (q->mrol_have_file_hi) {
            span_b = (q->mrol_file_hi_bidx >= q->want_lo_idx)
                         ? (q->mrol_file_hi_bidx - q->want_lo_idx + 1u)
                         : 0u;
        } else {
            span_b = (q->total_recs > q->want_lo_idx) ? (q->total_recs - q->want_lo_idx) : q->total_recs;
        }
    }
    q->mrol_total_est = span_b;
    uint32_t mp = q->max_points ? q->max_points : 128u;
    q->stride = (span_b > mp) ? ((span_b + mp - 1u) / mp) : 1u;
    if (q->stride > 255u) { q->stride = 255u; }

    if (q->desc_order && !q->mrol_hit_hi) {
        uint32_t orig_lo = q->want_lo_idx;
        if (span_b == 0u || q->cursor >= span_b) {
            q->desc_orig_lo = orig_lo;
            q->desc_orig_hi = orig_lo;
            q->mrol_hit_hi = 1u;
            q->start_idx = orig_lo;
        } else {
            uint32_t orig_hi = orig_lo + span_b - 1u;
            q->desc_orig_lo = orig_lo;
            q->desc_orig_hi = orig_hi;
            uint32_t eff_hi = orig_hi - q->cursor;
            uint32_t max_g = q->mrol_max_out ? (uint32_t)q->mrol_max_out : 1u;
            uint32_t hi_grp = eff_hi / q->stride;
            uint32_t lo_grp = (hi_grp >= max_g - 1u) ? (hi_grp - (max_g - 1u)) : 0u;
            uint32_t aligned_lo = lo_grp * q->stride;
            uint32_t eff_lo = (aligned_lo > orig_lo) ? aligned_lo : orig_lo;
            q->start_idx = eff_lo;
            q->want_hi_idx = eff_hi;
        }
    }
}

static void qjob_mrol_next_seq_read(um_qjob_t *q) {
    uint32_t rsz = q->hdr.mrol.rec_size;
    uint32_t max_r = (uint32_t)(qbuf_io_cap() / rsz);
    if (max_r == 0u) { max_r = 1u; }
    uint32_t rem = (q->total_recs > q->pos) ? (q->total_recs - q->pos) : 0u;
    if (rem == 0u) {
        qjob_mrol_finish(q, "sd");
        return;
    }
    uint32_t want = rem < max_r ? rem : max_r;
    qjob_next_read(q, QJOB_MROL_READ, (size_t)want * rsz);
}

static void qjob_mrol_begin_scan(um_qjob_t *q) {
    qjob_mrol_init_params(q, q->hdr.mrol.t0_us, q->hdr.mrol.n_channels, q->hdr.mrol.minmax_ch);
    if (q->mrol_hit_hi || q->total_recs == 0u) {
        qjob_mrol_finish(q, "sd");
        return;
    }
    if (q->start_idx == 0u) {
        q->pos = 0u;
        if (q->mrol_have_file_hi) {
            /* File pointer moved to EOF during last-record peek; seek back to record 0 */
            qjob_next_seek(q, QJOB_MROL_SEEK, (uint32_t)q->hdr.mrol.hdr_size);
            return;
        }
        /* File pointer is already right at offset 64 after reading header! */
        qjob_mrol_next_seq_read(q);
        return;
    }
    /* O(1) direct probe at est = min(start_idx, total_recs - 1) */
    uint32_t est = (q->start_idx < q->total_recs) ? q->start_idx : (q->total_recs - 1u);
    q->bs_mid = est;
    uint32_t off = (uint32_t)q->hdr.mrol.hdr_size + est * (uint32_t)q->hdr.mrol.rec_size;
    qjob_next_seek(q, QJOB_MROL_PROBE_SEEK, off);
}

static int qjob_mrol_should_fallback_raw(const um_qjob_t *q, uint64_t mrol_t0_us) {
    if (q->tier != MLOG_TIER_100MS || mrol_t0_us == 0u) { return 0; }
    if (q->t_end_us > 0u && q->t_end_us < mrol_t0_us) { return 1; }
    if (q->t_start_us > 0u && q->t_start_us < mrol_t0_us) {
        uint64_t sess_t0 = find_session_t_start_us(q->serial, q->session_id);
        if (sess_t0 > 0u && mrol_t0_us > sess_t0 + 1000000ull) { return 1; }
    }
    return 0;
}

static int qjob_mrol_fallback_to_raw(um_qjob_t *q) {
    char fb[128];
    meter_log_build_tier_path(&s_um.logger, q->serial, q->session_id,
                              MLOG_TIER_RAW, fb, sizeof(fb));
    if (strcmp(fb, q->path) == 0) { return 0; }
    if (q->fd >= 0) {
        pex_fs_close(q->fd);
        q->fd = -1;
    }
    q->tier = MLOG_TIER_RAW;
    cpy_str(q->path, sizeof(q->path), fb);
    q->state = QJOB_MLOG_OPEN;
    qjob_dispatch(pex_fs_open(q->path, PEX_FS_READ, qjob_cb, NULL));
    return 1;
}

/* ---- Raw (.mlog) helpers including fmt:2 & SD-EOF -> RAM-tail merge ------ */
static uint32_t qjob_mlog_max_per_page(um_qjob_t *q) {
    uint8_t n_ch = (uint8_t)q->hdr.mlog.n_channels;
    uint8_t fmt = (q->raw_fmt_actual == 2u) ? 2u : 1u;
    return raw_max_points_for_frame(q->max_frame, n_ch, fmt, q->serial, q->session_id,
                                    qjob_raw_cap(q), qbuf_b64_cap(), q->max_points);
}

static int qjob_mlog_pack_sample(um_qjob_t *q, const meter_sample_t *s,
                                 uint32_t max_per_page) {
    uint8_t n_ch = (uint8_t)q->hdr.mlog.n_channels;
    uint8_t *rbuf = qjob_raw_buf(q);
    size_t rcap = qjob_raw_cap(q);
    uint32_t pt_bytes = (q->raw_fmt_actual == 2u)
                            ? (2u + 4u * (uint32_t)n_ch)
                            : (12u + 4u * (uint32_t)n_ch);
    uint32_t eff_max = qjob_mlog_max_per_page(q);
    if (max_per_page > 0u && eff_max > max_per_page) { eff_max = max_per_page; }
    if (q->out.res.n_points >= eff_max ||
        (size_t)q->out.res.raw_len + pt_bytes > rcap) {
        return 0;
    }
    if (q->raw_fmt_actual == 2u) {
        uint16_t dt = 0u;
        if (q->out.res.n_points == 0u) {
            q->out.res.t0_us = s->ts_us;
            q->out.res.t_start_us = s->ts_us;
            q->raw_seq0 = s->seq;
            dt = 0u;
        } else {
            if (s->ts_us < q->raw_last_ts ||
                (s->ts_us - q->raw_last_ts) > 65534ull ||
                s->seq != q->raw_last_seq + 1u) {
                /* Low-rate streams (e.g. 2/10 SPS where dt > 65.5 ms): upgrade the
                 * single buffered record in-place from fmt:2 to fmt:1 so we never
                 * degenerate to 1-point pages! */
                if (q->out.res.n_points == 1u) {
                    uint32_t f1_sz = 12u + 4u * (uint32_t)n_ch;
                    if ((size_t)f1_sz * 2u <= rcap) {
                        uint8_t vals_copy[4u * METER_MAX_CHANNELS];
                        memcpy(vals_copy, rbuf + 2u, 4u * (size_t)n_ch);
                        wr_u64_le(rbuf, q->raw_last_ts);
                        wr_u32_le(rbuf + 8u, q->raw_last_seq);
                        memcpy(rbuf + 12u, vals_copy, 4u * (size_t)n_ch);
                        q->out.res.raw_len = (uint16_t)f1_sz;
                        q->raw_fmt_actual = 1u;
                        pt_bytes = f1_sz;
                        goto pack_fmt1;
                    }
                }
                return 0; /* discontinuity: break page cleanly */
            }
            dt = (uint16_t)(s->ts_us - q->raw_last_ts);
        }
        uint8_t *p = rbuf + q->out.res.raw_len;
        wr_u16_le(p, dt);
        p += 2;
        for (uint8_t c = 0; c < n_ch; c++) {
            wr_u32_le(p, (uint32_t)s->values[c]);
            p += 4;
        }
        q->out.res.raw_len = (uint16_t)(q->out.res.raw_len + pt_bytes);
        q->out.res.n_points++;
        q->out.res.t_end_us = s->ts_us;
        q->raw_last_ts = s->ts_us;
        q->raw_last_seq = s->seq;
        return 1;
    }

pack_fmt1:
    eff_max = qjob_mlog_max_per_page(q);
    if (max_per_page > 0u && eff_max > max_per_page) { eff_max = max_per_page; }
    if (q->out.res.n_points >= eff_max ||
        (size_t)q->out.res.raw_len + pt_bytes > rcap) {
        return 0;
    }
    if (q->out.res.n_points == 0u) {
        q->out.res.t0_us = s->ts_us;
        q->out.res.t_start_us = s->ts_us;
    }
    q->out.res.t_end_us = s->ts_us;
    q->raw_last_ts = s->ts_us;
    q->raw_last_seq = s->seq;
    uint8_t *p = rbuf + q->out.res.raw_len;
    wr_u64_le(p, s->ts_us);
    wr_u32_le(p + 8, s->seq);
    p += 12;
    for (uint8_t c = 0; c < n_ch; c++) {
        wr_u32_le(p, (uint32_t)s->values[c]);
        p += 4;
    }
    q->out.res.raw_len = (uint16_t)(q->out.res.raw_len + pt_bytes);
    q->out.res.n_points++;
    return 1;
}

static void qjob_mlog_finish_with_ram_tail(um_qjob_t *q, uint32_t max_per_page) {
    /* When SD raw query hits SD EOF on an active session, seamlessly append any
     * newer unflushed samples sitting in st->ram_ring so there is ZERO 2 s seam gap! */
    meter_log_stream_t *st = (q->range_hi == q->total_recs)
                                 ? find_active_stream_by_sid(q->session_id)
                                 : NULL;
    if (!st || !st->ram_ring || st->ram_count == 0u) {
        if (q->desc_order) {
            uint32_t orig_lo = q->desc_orig_lo;
            uint32_t orig_hi = q->desc_orig_hi;
            q->out.res.total_records = (orig_hi > orig_lo) ? (orig_hi - orig_lo) : 0u;
            q->out.res.done = (q->range_lo <= orig_lo) ? 1u : 0u;
            q->out.res.cursor_next = q->out.res.done ? 0u : (orig_hi - q->range_lo);
        } else {
            q->out.res.done = (q->pos >= q->range_hi) ? 1u : 0u;
            q->out.res.cursor_next = q->out.res.done ? 0u : q->pos;
        }
        qjob_emit_mlog_result();
        return;
    }

    uint64_t sd_cutoff = q->raw_last_ts;
    uint32_t ram_skip = (q->pos > q->total_recs) ? (q->pos - q->total_recs) : 0u;
    uint32_t oldest = (st->ram_count < st->ram_cap) ? 0u : st->ram_head;
    uint8_t n_ch = (uint8_t)q->hdr.mlog.n_channels;
    uint32_t tail_seen = 0u;
    int has_more = 0;

    for (uint32_t i = 0; i < st->ram_count; i++) {
        const meter_sample_t *s = &st->ram_ring[(oldest + i) % st->ram_cap];
        if (s->ts_us <= sd_cutoff) { continue; }
        if (q->t_start_us && s->ts_us < q->t_start_us) { continue; }
        if (q->t_end_us && s->ts_us > q->t_end_us) { break; }
        uint32_t idx = tail_seen++;
        if (idx < ram_skip) { continue; }

        if (q->stride <= 1u) {
            if (!qjob_mlog_pack_sample(q, s, max_per_page)) {
                has_more = 1;
                q->pos = q->total_recs + idx;
                break;
            }
            q->pos = q->total_recs + idx + 1u;
        } else {
            if (q->out.res.n_points >= max_per_page) {
                has_more = 1;
                q->pos = q->total_recs + idx;
                break;
            }
            if (q->bucket_k == q->stride / 2u || q->bucket_k == 0u) { q->bucket_ts = s->ts_us; }
            for (uint8_t c = 0; c < n_ch; c++) { q->bucket_sum[c] += s->values[c]; }
            q->bucket_k++;
            q->pos = q->total_recs + idx + 1u;
            if (q->bucket_k >= q->stride) {
                meter_sample_t avg_s;
                memset(&avg_s, 0, sizeof(avg_s));
                avg_s.ts_us = q->bucket_ts;
                avg_s.seq = q->pos;
                for (uint8_t c = 0; c < n_ch; c++) {
                    avg_s.values[c] = (int32_t)(q->bucket_sum[c] / (int64_t)q->bucket_k);
                    q->bucket_sum[c] = 0;
                }
                q->bucket_k = 0u;
                (void)qjob_mlog_pack_sample(q, &avg_s, max_per_page);
            }
        }
    }
    if (!has_more && q->bucket_k > 0u && q->out.res.n_points < max_per_page) {
        meter_sample_t avg_s;
        memset(&avg_s, 0, sizeof(avg_s));
        avg_s.ts_us = q->bucket_ts;
        avg_s.seq = q->pos;
        for (uint8_t c = 0; c < n_ch; c++) {
            avg_s.values[c] = (int32_t)(q->bucket_sum[c] / (int64_t)q->bucket_k);
            q->bucket_sum[c] = 0;
        }
        q->bucket_k = 0u;
        (void)qjob_mlog_pack_sample(q, &avg_s, max_per_page);
    }

    q->out.res.total_records = (q->range_hi - q->range_lo) + tail_seen;
    if (q->desc_order) {
        uint32_t orig_lo = q->desc_orig_lo;
        uint32_t orig_hi = q->desc_orig_hi;
        q->out.res.total_records = (orig_hi > orig_lo ? (orig_hi - orig_lo) : 0u) + tail_seen;
        q->out.res.done = (q->range_lo <= orig_lo) ? 1u : 0u;
        q->out.res.cursor_next = q->out.res.done ? 0u : (orig_hi - q->range_lo);
    } else {
        q->out.res.done = has_more ? 0u : 1u;
        q->out.res.cursor_next = has_more ? q->pos : 0u;
    }
    qjob_emit_mlog_result();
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
    uint32_t mp = q->max_points ? q->max_points : 128u;
    q->stride = (range_n > mp) ? ((range_n + mp - 1u) / mp) : 1u;
    q->out.res.stride_records = q->stride;
    q->raw_fmt_actual = (q->req_fmt == 2u && q->stride == 1u) ? 2u : 1u;
    q->bucket_k = 0u;
    memset(q->bucket_sum, 0, sizeof(q->bucket_sum));

    if (q->desc_order) {
        q->raw_fmt_actual = 1u; /* exact newest-first slices with zero mid-page discontinuity breaks */
        q->desc_orig_lo = q->range_lo;
        q->desc_orig_hi = q->range_hi;
        if (range_n == 0u || q->cursor >= range_n) {
            /* If page 0 touches SD EOF on an active stream, fall through to the
             * RAM-tail fallback below so unflushed live samples still serve. */
            if (range_n == 0u && q->cursor == 0u && q->desc_orig_hi == q->total_recs) {
                q->pos = q->range_hi;
            } else {
                q->out.res.done = 1u;
                q->out.res.cursor_next = 0u;
                qjob_emit_mlog_result();
                return;
            }
        } else {
            uint32_t f1_cap = raw_max_points_for_frame(
                q->max_frame, (uint8_t)q->hdr.mlog.n_channels, 1u, q->serial, q->session_id,
                qjob_raw_cap(q), qbuf_b64_cap(), q->max_points);
            /* On page 0 touching SD EOF of an active stream, dynamically reserve enough
             * headroom for all unflushed live RAM tail samples so page 0 seals cleanly to now. */
            if (q->cursor == 0u && q->desc_orig_hi == q->total_recs && f1_cap > 8u) {
                meter_log_stream_t *st_act = find_active_stream_by_sid(q->session_id);
                if (st_act && st_act->ram_ring && st_act->ram_count > 0u) {
                    uint32_t unflushed = (st_act->total_samples > q->total_recs)
                                             ? (uint32_t)(st_act->total_samples - q->total_recs)
                                             : 0u;
                    uint32_t need = (unflushed > 0u)
                                        ? ((unflushed + q->stride - 1u) / q->stride + 2u)
                                        : 4u;
                    if (need < 8u) { need = 8u; }
                    uint32_t max_rsv = (f1_cap > 12u) ? (f1_cap - 8u) : (f1_cap / 2u);
                    if (need > max_rsv) { need = max_rsv; }
                    f1_cap -= need;
                }
            }
            uint32_t rem = range_n - q->cursor;
            uint32_t take = f1_cap * q->stride;
            if (take == 0u) { take = 1u; }
            uint32_t win_end = q->desc_orig_lo + rem;
            uint32_t win_start = (rem > take) ? (win_end - take) : q->desc_orig_lo;
            q->range_lo = win_start;
            q->range_hi = win_end;
            q->pos = win_start;
        }
    } else {
        q->pos = (q->cursor >= q->range_lo) ? q->cursor : q->range_lo;
    }

    if (range_n == 0u || q->pos >= q->range_hi) {
        /* If cursor is continuing into live RAM tail after SD EOF, read last disk ts first */
        meter_log_stream_t *st = (q->range_hi == q->total_recs)
                                     ? find_active_stream_by_sid(q->session_id)
                                     : NULL;
        if (st && st->ram_ring && st->ram_count > 0u && q->total_recs > 0u) {
            uint32_t last_off = (uint32_t)q->hdr.mlog.hdr_size +
                                (q->total_recs - 1u) * (uint32_t)q->hdr.mlog.rec_size;
            qjob_next_seek(q, QJOB_MLOG_TAIL_SEEK, last_off);
            return;
        }
        q->out.res.done = 1u;
        q->out.res.cursor_next = 0u;
        qjob_emit_mlog_result();
        return;
    }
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

    /* Handle pending supersede cancellation cleanly without leaking FDs */
    if (q->cancel_pending) {
        if ((q->state == QJOB_MLOG_OPEN || q->state == QJOB_MPD_OPEN ||
             q->state == QJOB_MROL_OPEN) && rc >= 0) {
            q->fd = rc;
        }
        uint32_t old_id = q->query_id;
        uint8_t was_mpd = q->is_mpd;
        uint64_t old_caller = q->caller;
        int32_t old_rid = q->rid;
        if (q->fd >= 0) {
            pex_fs_close(q->fd);
            q->fd = -1;
        }
        q->state = QJOB_IDLE;
        q->cancel_pending = 0u;
        qjob_emit_cancelled(old_id, was_mpd, old_caller, old_rid);
        qjob_promote_next();
        return;
    }

    switch (q->state) {
    /* ---- Raw .mlog query states ---- */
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
        backfill_session_t_start_us(q->serial, q->session_id, q->hdr.mlog.start_ts_us);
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
        meter_log_unpack_sample(qbuf_io(), (uint8_t)q->hdr.mlog.n_channels, &s);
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
        meter_log_unpack_sample(qbuf_io(), (uint8_t)q->hdr.mlog.n_channels, &s);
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

    case QJOB_MLOG_TAIL_SEEK:
        if (rc < 0) { q->out.res.done = 1u; qjob_emit_mlog_result(); return; }
        qjob_next_read(q, QJOB_MLOG_TAIL_READ, (size_t)q->hdr.mlog.rec_size);
        return;

    case QJOB_MLOG_TAIL_READ: {
        uint8_t n_ch = (uint8_t)q->hdr.mlog.n_channels;
        if (rc >= (int)q->hdr.mlog.rec_size) {
            meter_sample_t s;
            meter_log_unpack_sample(qbuf_io(), n_ch, &s);
            q->raw_last_ts = s.ts_us;
            q->raw_last_seq = s.seq;
        }
        uint32_t max_per_page = qjob_mlog_max_per_page(q);
        qjob_mlog_finish_with_ram_tail(q, max_per_page);
        return;
    }

    case QJOB_MLOG_STRIDE_SEEK:
        if (rc < 0) { qjob_abort(rc); return; }
        qjob_next_read(q, QJOB_MLOG_STRIDE_READ, (size_t)q->hdr.mlog.rec_size);
        return;

    case QJOB_MLOG_STRIDE_READ: {
        uint32_t rsz = q->hdr.mlog.rec_size;
        uint8_t n_ch = (uint8_t)q->hdr.mlog.n_channels;
        uint32_t max_per_page = qjob_mlog_max_per_page(q);
        if (rc < (int)rsz) {
            qjob_mlog_finish_with_ram_tail(q, max_per_page);
            return;
        }
        meter_sample_t s;
        meter_log_unpack_sample(qbuf_io(), n_ch, &s);
        (void)qjob_mlog_pack_sample(q, &s, max_per_page);
        q->pos += q->stride;

        if (q->pos >= q->range_hi) {
            qjob_mlog_finish_with_ram_tail(q, max_per_page);
            return;
        }
        if (q->out.res.n_points >= qjob_mlog_max_per_page(q)) {
            if (q->desc_order) {
                q->out.res.done = (q->range_lo <= q->desc_orig_lo) ? 1u : 0u;
                q->out.res.cursor_next = q->out.res.done ? 0u : (q->desc_orig_hi - q->range_lo);
            } else {
                q->out.res.done = 0u;
                q->out.res.cursor_next = q->pos;
            }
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
            uint32_t max_r = (uint32_t)(qbuf_io_cap() / rsz);
            if (max_r == 0u) { max_r = 1u; }
            uint32_t rem = q->range_hi - q->pos;
            uint32_t want = rem < max_r ? rem : max_r;
            qjob_next_read(q, QJOB_MLOG_READ, (size_t)want * rsz);
        }
        return;

    case QJOB_MLOG_READ: {
        uint32_t rsz = q->hdr.mlog.rec_size;
        uint8_t n_ch = (uint8_t)q->hdr.mlog.n_channels;
        uint32_t max_per_page = qjob_mlog_max_per_page(q);
        if (rc <= 0) {
            qjob_mlog_finish_with_ram_tail(q, max_per_page);
            return;
        }
        uint32_t got_recs = (uint32_t)rc / rsz;
        const uint8_t *buf = qbuf_io();
        int fmt2_break = 0;

        for (uint32_t i = 0; i < got_recs && q->out.res.n_points < max_per_page && q->pos < q->range_hi; i++) {
            meter_sample_t s;
            meter_log_unpack_sample(buf + (size_t)i * rsz, n_ch, &s);
            if (q->t_start_us && s.ts_us < q->t_start_us) { q->pos++; continue; }
            if (q->t_end_us && s.ts_us > q->t_end_us) { q->pos = q->range_hi; break; }
            if (q->stride <= 1u) {
                if (!qjob_mlog_pack_sample(q, &s, max_per_page)) {
                    fmt2_break = 1;
                    break;
                }
                max_per_page = qjob_mlog_max_per_page(q);
                q->pos++;
            } else {
                q->pos++;
                q->raw_last_ts = s.ts_us;
                q->raw_last_seq = s.seq;
                if (q->bucket_k == q->stride / 2u || q->bucket_k == 0u) { q->bucket_ts = s.ts_us; }
                for (uint8_t c = 0; c < n_ch; c++) { q->bucket_sum[c] += s.values[c]; }
                q->bucket_k++;
                if (q->bucket_k >= q->stride || q->pos >= q->range_hi) {
                    meter_sample_t avg_s;
                    memset(&avg_s, 0, sizeof(avg_s));
                    avg_s.ts_us = q->bucket_ts;
                    avg_s.seq = q->pos;
                    for (uint8_t c = 0; c < n_ch; c++) {
                        avg_s.values[c] = (int32_t)(q->bucket_sum[c] / (int64_t)q->bucket_k);
                        q->bucket_sum[c] = 0;
                    }
                    q->bucket_k = 0u;
                    (void)qjob_mlog_pack_sample(q, &avg_s, max_per_page);
                }
            }
        }
        if (fmt2_break) {
            q->out.res.done = 0u;
            q->out.res.cursor_next = q->pos;
            qjob_emit_mlog_result();
            return;
        }
        if (q->pos >= q->range_hi) {
            qjob_mlog_finish_with_ram_tail(q, max_per_page);
            return;
        }
        if (q->out.res.n_points >= max_per_page) {
            if (q->desc_order) {
                q->out.res.done = (q->range_lo <= q->desc_orig_lo) ? 1u : 0u;
                q->out.res.cursor_next = q->out.res.done ? 0u : (q->desc_orig_hi - q->range_lo);
            } else {
                q->out.res.done = 0u;
                q->out.res.cursor_next = q->pos;
            }
            qjob_emit_mlog_result();
            return;
        }
        /* If SD returned a partial non-record-aligned count (512 B fallback), re-seek */
        if (((uint32_t)rc % rsz) != 0u) {
            uint32_t off = (uint32_t)q->hdr.mlog.hdr_size + q->pos * rsz;
            qjob_next_seek(q, QJOB_MLOG_SEEK, off);
            return;
        }
        uint32_t max_r = (uint32_t)(qbuf_io_cap() / rsz);
        if (max_r == 0u) { max_r = 1u; }
        uint32_t rem = q->range_hi - q->pos;
        uint32_t want = rem < max_r ? rem : max_r;
        qjob_next_read(q, QJOB_MLOG_READ, (size_t)want * rsz);
        return;
    }

    /* ---- Multi-rate Rollup (MROL) query states ---- */
    case QJOB_MROL_OPEN:
        if (rc < 0) {
            /* If active stream has RAM rollup data (not flushed to disk yet), serve from RAM
             * unless lazy t100ms doesn't cover the requested pre-switch time window. */
            meter_log_stream_t *st = find_active_stream_by_sid(q->session_id);
            uint64_t t0 = 0u;
            if (st && meter_log_mrol_stream_info(st, q->tier, &t0, NULL) &&
                !qjob_mrol_should_fallback_raw(q, t0)) {
                uint8_t n_ch = st->desc.n_channels;
                uint8_t mm = (n_ch >= MROL_MINMAX_CH) ? MROL_MINMAX_CH : n_ch;
                q->total_recs = 0u;
                qjob_mrol_init_params(q, t0, n_ch, mm);
                qjob_mrol_finish(q, "ram");
                return;
            }
            /* Legacy raw-only / lazy t100ms pre-switch fallback: open .mlog transparently */
            if (qjob_mrol_fallback_to_raw(q)) { return; }
            qjob_abort(rc);
            return;
        }
        q->fd = rc;
        {
            int32_t sz = pex_fs_size(q->fd);
            if (sz < (int32_t)sizeof(mrol_file_hdr_t)) {
                meter_log_stream_t *st = find_active_stream_by_sid(q->session_id);
                uint64_t t0 = 0u;
                if (st && meter_log_mrol_stream_info(st, q->tier, &t0, NULL) &&
                    !qjob_mrol_should_fallback_raw(q, t0)) {
                    uint8_t n_ch = st->desc.n_channels;
                    uint8_t mm = (n_ch >= MROL_MINMAX_CH) ? MROL_MINMAX_CH : n_ch;
                    q->total_recs = 0u;
                    qjob_mrol_init_params(q, t0, n_ch, mm);
                    qjob_mrol_finish(q, "ram");
                    return;
                }
                if (q->tier == MLOG_TIER_100MS && qjob_mrol_fallback_to_raw(q)) { return; }
                qjob_abort(PEX_EFORMAT);
                return;
            }
            q->file_size = (uint32_t)sz;
        }
        q->state = QJOB_MROL_HDR;
        qjob_dispatch(pex_fs_read(q->fd, &q->hdr.mrol, sizeof(q->hdr.mrol), qjob_cb, NULL));
        return;

    case QJOB_MROL_HDR:
        if (rc < (int)sizeof(mrol_file_hdr_t) || q->hdr.mrol.magic != MROL_MAGIC ||
            q->hdr.mrol.version != MROL_VERSION || q->hdr.mrol.hdr_size != sizeof(mrol_file_hdr_t) ||
            q->hdr.mrol.n_channels == 0u || q->hdr.mrol.n_channels > METER_MAX_CHANNELS ||
            q->hdr.mrol.minmax_ch > MROL_MINMAX_CH || q->hdr.mrol.bucket_us == 0u ||
            q->hdr.mrol.rec_size != meter_log_mrol_rec_size(q->hdr.mrol.n_channels, q->hdr.mrol.minmax_ch)) {
            qjob_abort(PEX_EFORMAT);
            return;
        }
        if (q->tier != MLOG_TIER_100MS) {
            backfill_session_t_start_us(q->serial, q->session_id, q->hdr.mrol.t0_us);
        }
        /* Lazy t100ms pre-switch query fallback: serve pre-switch window from .mlog */
        if (qjob_mrol_should_fallback_raw(q, q->hdr.mrol.t0_us)) {
            if (qjob_mrol_fallback_to_raw(q)) { return; }
        }
        q->total_recs = (q->file_size - (uint32_t)q->hdr.mrol.hdr_size) / (uint32_t)q->hdr.mrol.rec_size;
        q->mrol_have_file_hi = 0u;
        q->mrol_file_hi_bidx = 0u;
        /* For closed SD sessions queried in desc_order without t_end_us, peek the last
         * record's bucket_idx so pause gaps don't truncate the post-gap tail. */
        {
            meter_log_stream_t *st_act = find_active_stream_by_sid(q->session_id);
            int have_live_hi = (st_act && st_act->last_ts_us >= q->hdr.mrol.t0_us &&
                                q->hdr.mrol.bucket_us > 0u);
            if (q->desc_order && q->t_end_us == 0u && q->total_recs > 0u && !have_live_hi) {
                uint32_t last_off = (uint32_t)q->hdr.mrol.hdr_size +
                                    (q->total_recs - 1u) * (uint32_t)q->hdr.mrol.rec_size;
                qjob_next_seek(q, QJOB_MROL_LAST_SEEK, last_off);
                return;
            }
        }
        qjob_mrol_begin_scan(q);
        return;

    case QJOB_MROL_LAST_SEEK:
        if (rc < 0) { qjob_mrol_begin_scan(q); return; }
        qjob_next_read(q, QJOB_MROL_LAST_READ, (size_t)q->hdr.mrol.rec_size);
        return;

    case QJOB_MROL_LAST_READ:
        if (rc >= (int)q->hdr.mrol.rec_size) {
            mrol_record_t pr;
            meter_log_unpack_mrol(qbuf_io(), q->hdr.mrol.n_channels, q->hdr.mrol.minmax_ch, &pr);
            q->mrol_file_hi_bidx = pr.bucket_idx;
            q->mrol_have_file_hi = 1u;
        }
        qjob_mrol_begin_scan(q);
        return;

    case QJOB_MROL_PROBE_SEEK:
        if (rc < 0) { qjob_abort(rc); return; }
        qjob_next_read(q, QJOB_MROL_PROBE_READ, (size_t)q->hdr.mrol.rec_size);
        return;

    case QJOB_MROL_PROBE_READ: {
        if (rc < (int)q->hdr.mrol.rec_size) { qjob_mrol_finish(q, "sd"); return; }
        mrol_record_t pr;
        meter_log_unpack_mrol(qbuf_io(), q->hdr.mrol.n_channels, q->hdr.mrol.minmax_ch, &pr);
        uint32_t est = q->bs_mid;
        if (pr.bucket_idx == q->start_idx) {
            /* O(1) direct hit! Consume record and stream sequentially from est + 1 */
            q->mrol_last_disk_bidx = pr.bucket_idx;
            q->mrol_have_disk_bidx = 1u;
            (void)qjob_mrol_feed_rec(q, &pr);
            q->pos = est + 1u;
            if (q->mrol_stopped || q->mrol_hit_hi || q->pos >= q->total_recs) {
                qjob_mrol_finish(q, "sd");
                return;
            }
            qjob_mrol_next_seq_read(q);
            return;
        }
        if (pr.bucket_idx < q->start_idx) {
            if (est + 1u >= q->total_recs) {
                q->mrol_last_disk_bidx = pr.bucket_idx;
                q->mrol_have_disk_bidx = 1u;
                qjob_mrol_finish(q, "sd");
                return;
            }
            q->bs_lo = est + 1u;
            q->bs_hi = q->total_recs;
        } else {
            /* Pause gap shifted index: bounded binary search on [0, est) */
            if (est == 0u) {
                q->mrol_last_disk_bidx = pr.bucket_idx;
                q->mrol_have_disk_bidx = 1u;
                (void)qjob_mrol_feed_rec(q, &pr);
                q->pos = 1u;
                if (q->mrol_stopped || q->mrol_hit_hi || q->pos >= q->total_recs) {
                    qjob_mrol_finish(q, "sd");
                    return;
                }
                qjob_mrol_next_seq_read(q);
                return;
            }
            q->bs_lo = 0u;
            q->bs_hi = est;
        }
        q->bs_mid = q->bs_lo + ((q->bs_hi - q->bs_lo) >> 1);
        uint32_t off = (uint32_t)q->hdr.mrol.hdr_size + q->bs_mid * (uint32_t)q->hdr.mrol.rec_size;
        qjob_next_seek(q, QJOB_MROL_BS_SEEK, off);
        return;
    }

    case QJOB_MROL_BS_SEEK:
        if (rc < 0) { qjob_abort(rc); return; }
        qjob_next_read(q, QJOB_MROL_BS_READ, (size_t)q->hdr.mrol.rec_size);
        return;

    case QJOB_MROL_BS_READ: {
        if (rc < (int)q->hdr.mrol.rec_size) { qjob_abort(PEX_EIO); return; }
        mrol_record_t pr;
        meter_log_unpack_mrol(qbuf_io(), q->hdr.mrol.n_channels, q->hdr.mrol.minmax_ch, &pr);
        if (pr.bucket_idx < q->start_idx) {
            q->bs_lo = q->bs_mid + 1u;
        } else {
            q->bs_hi = q->bs_mid;
        }
        if (q->bs_lo < q->bs_hi) {
            q->bs_mid = q->bs_lo + ((q->bs_hi - q->bs_lo) >> 1);
            uint32_t off = (uint32_t)q->hdr.mrol.hdr_size + q->bs_mid * (uint32_t)q->hdr.mrol.rec_size;
            qjob_next_seek(q, QJOB_MROL_BS_SEEK, off);
            return;
        }
        q->pos = q->bs_lo;
        if (q->pos >= q->total_recs) {
            qjob_mrol_finish(q, "sd");
            return;
        }
        uint32_t off = (uint32_t)q->hdr.mrol.hdr_size + q->pos * (uint32_t)q->hdr.mrol.rec_size;
        qjob_next_seek(q, QJOB_MROL_SEEK, off);
        return;
    }

    case QJOB_MROL_SEEK:
        if (rc < 0) { qjob_abort(rc); return; }
        qjob_mrol_next_seq_read(q);
        return;

    case QJOB_MROL_READ: {
        uint32_t rsz = q->hdr.mrol.rec_size;
        if (rc <= 0) {
            qjob_mrol_finish(q, "sd");
            return;
        }
        uint32_t got_recs = (uint32_t)rc / rsz;
        const uint8_t *buf = qbuf_io();
        for (uint32_t i = 0; i < got_recs && q->pos < q->total_recs; i++) {
            mrol_record_t rec;
            meter_log_unpack_mrol(buf + (size_t)i * rsz,
                                  q->hdr.mrol.n_channels, q->hdr.mrol.minmax_ch, &rec);
            q->pos++;
            q->mrol_last_disk_bidx = rec.bucket_idx;
            q->mrol_have_disk_bidx = 1u;
            if (!qjob_mrol_feed_rec(q, &rec)) { break; }
        }
        if (q->mrol_stopped || q->mrol_hit_hi || q->pos >= q->total_recs) {
            qjob_mrol_finish(q, "sd");
            return;
        }
        /* Realign file pointer if SD returned a partial non-record-aligned read */
        if (((uint32_t)rc % rsz) != 0u) {
            uint32_t off = (uint32_t)q->hdr.mrol.hdr_size + q->pos * rsz;
            qjob_next_seek(q, QJOB_MROL_SEEK, off);
            return;
        }
        qjob_mrol_next_seq_read(q);
        return;
    }

    /* ---- PD (.mpd) query states ---- */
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
            memcpy(&ev, qbuf_io(), sizeof(ev));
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
        qjob_promote_next();
        return;
    }
}

static void reset_meter_energy(um_meter_t *m) {
    if (!m) { return; }
    if (m->ctrl) {
        char tmp[64];
        tmp[0] = '\0';
        (void)m->ctrl(m->ctrl_ctx, m->dev_id, METER_CMD_ENERGY_RESET, 0u, "{}", tmp, sizeof(tmp));
    }
    m->energy_nwh = 0;
    m->charge_nah = 0;
    meter_live_batch_reset(&m->batch);
    s_um.roster_dirty = 1u;
    if (sub_matches_meter(m) && m->have_sample) {
        emit_readout(m);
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
                          !qjob_is_swappable(s_um.qjob.state));
    if (!qjob_in_flight) {
        meter_log_poll(&s_um.logger);
    }
    /* Detect any deferred stop->start session rotation completing after async SD drain */
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        um_meter_t *m = &s_um.meters[i];
        if (!m->in_use) { continue; }
        if (meter_log_take_restart_completed(&s_um.logger, m->dev_id)) {
            reset_meter_energy(m);
        }
    }
    if (s_um.logger.io_state == MLOG_IO_IDLE &&
        !meter_log_has_urgent_write(&s_um.logger)) {
        if (s_um.qjob.state == QJOB_YIELDED) {
            qjob_resume(&s_um.qjob);
        } else if (s_um.qjob.state == QJOB_MLOG_QUEUED) {
            s_um.qjob.step_budget = 0u;
            s_um.qjob.state = QJOB_MLOG_OPEN;
            qjob_dispatch(pex_fs_open(s_um.qjob.path, PEX_FS_READ, qjob_cb, NULL));
        } else if (s_um.qjob.state == QJOB_MROL_QUEUED) {
            s_um.qjob.step_budget = 0u;
            s_um.qjob.state = QJOB_MROL_OPEN;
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

    /* 3. Subscription lease expiry (per-client) */
    if (s_um.sub.active) {
        recompute_effective_sub(now);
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
            if (!m->batch.ext_raw && m->batch.pts == 0u && s_um.qbuf) {
                m->batch.ext_raw = s_um.qbuf->live_raw[i];
                m->batch.ext_cap = METER_LIVE_PSRAM_RAW_CAP;
            }
            uint16_t pt_sz = meter_live_batch_stride(m->batch.fmt, m->desc.n_channels);
            uint16_t raw_cap = meter_live_batch_cap(&m->batch);
            if (m->batch.pts > 0u &&
                ((now - m->last_adc_emit_ms) >= batch_ms ||
                 m->batch.len + pt_sz > raw_cap)) {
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
static int status_build_json(char *reply, size_t cap,
                             const pex_usb_host_info_t *hinfo,
                             const pex_fs_media_t *med,
                             int filter_dev_id, uint32_t want_dev_id,
                             int meter_mode) {
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);

    if (meter_mode == 0) {
        pex_jw_bool(&w, "compact", 1);
    }

    /* Connected meters */
    pex_jw_arr(&w, "meters");
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (!s_um.meters[i].in_use) { continue; }
        if (filter_dev_id && s_um.meters[i].dev_id != want_dev_id) { continue; }
        write_meter_schema(&w, &s_um.meters[i], meter_mode);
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
    pex_jw_str(&w, "state", med->sd_state[0] ? med->sd_state : "none");
    pex_jw_bool(&w, "auto_log", s_um.logger.cfg.auto_log);
    pex_jw_bool(&w, "ram_only", s_um.logger.cfg.ram_only);
    pex_jw_int(&w, "quota_mb", (int64_t)s_um.logger.cfg.quota_mb);
    pex_jw_int(&w, "min_free_pct", (int64_t)s_um.logger.cfg.min_free_pct);
    pex_jw_int(&w, "used_bytes", (int64_t)s_um.logger.total_sd_bytes);
    pex_jw_int(&w, "free_bytes", (int64_t)med->sd_free);
    pex_jw_int(&w, "total_bytes", (int64_t)med->sd_total);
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
            bytes_written += (uint64_t)st->sd_bytes_written + (uint64_t)st->pd_bytes_written +
                             (uint64_t)meter_log_stream_rollup_bytes(st);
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
    pex_jw_int(&w, "backend", (int64_t)hinfo->backend);
    pex_jw_int(&w, "max_devices", (int64_t)hinfo->max_devices);
    pex_jw_int(&w, "max_hubs", (int64_t)hinfo->max_hubs);
    pex_jw_bool(&w, "vbus_ctrl", hinfo->vbus_ctrl);
    pex_jw_bool(&w, "vbus_on", hinfo->vbus_on);
    pex_jw_bool(&w, "dual_role", hinfo->dual_role);
    pex_jw_end(&w);

    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int op_status(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    int filter_dev_id = 0;
    uint32_t want_dev_id = 0u;
    if (params && params[0]) {
        int64_t iv = 0;
        if (pex_json_int(params, "dev_id", &iv) && iv > 0) {
            filter_dev_id = 1;
            want_dev_id = (uint32_t)iv;
        }
    }

    pex_usb_host_info_t hinfo;
    memset(&hinfo, 0, sizeof(hinfo));
    (void)pex_usb_host_info(&hinfo);

    pex_fs_media_t med;
    memset(&med, 0, sizeof(med));
    (void)pex_fs_media(&med);

    int n = status_build_json(reply, cap, &hinfo, &med, filter_dev_id, want_dev_id, 2);
    if (n < 0) {
        n = status_build_json(reply, cap, &hinfo, &med, filter_dev_id, want_dev_id, 1);
    }
    if (n < 0) {
        n = status_build_json(reply, cap, &hinfo, &med, filter_dev_id, want_dev_id, 0);
    }
    return n < 0 ? PEX_ENOSPC : n;
}

/* 2. usb_meter.subscribe */
static int op_subscribe(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "";
    char client_id[16] = "";
    int64_t max_sps = 1000, batch_hz = 15, ttl_ms = 30000;
    int want_pd = 1;

    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_str(params, "client_id", client_id, sizeof(client_id));
        pex_json_int(params, "max_sps", &max_sps);
        pex_json_int(params, "batch_hz", &batch_hz);
        pex_json_int(params, "ttl_ms", &ttl_ms);
        pex_json_bool(params, "pd", &want_pd);
    }
    if (!client_id[0]) {
        cpy_str(client_id, sizeof(client_id), "legacy");
    }
    if (max_sps < 1) { max_sps = 1; }
    if (max_sps > 1000) { max_sps = 1000; }
    if (batch_hz < 1) { batch_hz = 1; }
    if (batch_hz > 50) { batch_hz = 50; }
    if (ttl_ms < 0) { ttl_ms = 0; }
    if (ttl_ms > 300000) { ttl_ms = 300000; }

    uint32_t now = pex_ms();
    int match = -1, free_idx = -1, oldest_idx = 0;
    for (uint32_t i = 0; i < UM_MAX_SUBS; i++) {
        um_sub_slot_t *sl = &s_um.subs[i];
        if (sl->active && (int32_t)(now - sl->expires_ms) >= 0) {
            sl->active = 0u;
        }
        if (sl->active && strcmp(sl->client_id, client_id) == 0) {
            match = (int)i;
            break;
        }
        if (!sl->active && free_idx < 0) {
            free_idx = (int)i;
        }
        if (sl->active && (int32_t)(sl->expires_ms - s_um.subs[oldest_idx].expires_ms) < 0) {
            oldest_idx = (int)i;
        }
    }

    if (ttl_ms == 0) {
        /* Deactivate ONLY this client's lease; other connected browsers stay active! */
        if (match >= 0) {
            s_um.subs[match].active = 0u;
        }
    } else {
        (void)ensure_qbuf();
        int idx = (match >= 0) ? match : (free_idx >= 0 ? free_idx : oldest_idx);
        um_sub_slot_t *sl = &s_um.subs[idx];
        sl->active = 1u;
        cpy_str(sl->client_id, sizeof(sl->client_id), client_id);
        cpy_str(sl->serial, sizeof(sl->serial), serial);
        sl->max_sps = (uint16_t)max_sps;
        sl->batch_hz = (uint16_t)batch_hz;
        sl->want_pd = want_pd ? 1u : 0u;
        sl->expires_ms = now + (uint32_t)ttl_ms;
    }
    recompute_effective_sub(now);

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
    int64_t offset = 0;
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_bool(params, "refresh", &refresh);
        pex_json_int(params, "offset", &offset);
    }
    if (offset < 0) { offset = 0; }
    if (refresh) {
        meter_log_request_scan(&s_um.logger);
    }

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);

    /* SD & RAM sessions: emit active sessions first with offset pagination */
    int truncated = 0;
    uint32_t total_matching = 0u;
    uint32_t emitted = 0u;
    pex_jw_arr(&w, "sessions");
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < s_um.logger.n_sessions; i++) {
            const meter_log_session_t *se = &s_um.logger.sessions[i];
            if ((pass == 0) ? !se->active : se->active) { continue; }
            if (serial[0] && strcmp(se->serial, serial) != 0) { continue; }
            uint32_t match_idx = total_matching++;
            if ((int64_t)match_idx < offset) { continue; }
            if (truncated) { continue; }
            /* Reserve headroom for the next session object + meter_recordings + closing envelope */
            if (w.len + 448u >= cap) {
                truncated = 1;
                continue;
            }
            int64_t energy_nwh = se->energy_nwh;
            int has_energy = se->has_energy ? 1 : 0;
            uint64_t t_start_us = se->t_start_us;
            uint64_t t_end_us = se->t_end_us;
            uint32_t samples = se->sample_count;
            if (se->active) {
                const meter_log_stream_t *ast = find_active_stream_by_sid(se->session_id);
                if (ast) {
                    energy_nwh = ast->energy_nwh;
                    has_energy = 1;
                    if (ast->first_ts_us > 0u) { t_start_us = ast->first_ts_us; }
                    if (ast->last_ts_us > 0u)  { t_end_us = ast->last_ts_us; }
                    samples = (uint32_t)ast->total_samples;
                }
            }
            pex_jw_obj(&w, NULL);
            pex_jw_str(&w, "session_id", se->session_id);
            pex_jw_str(&w, "serial", se->serial);
            if (se->model[0]) { pex_jw_str(&w, "model", se->model); }
            pex_jw_str(&w, "source", se->on_sd ? "sd" : "ram");
            pex_jw_bool(&w, "active", se->active);
            pex_jw_bool(&w, "has_pd", se->has_pd);
            pex_jw_int(&w, "mlog_bytes", (int64_t)se->mlog_bytes);
            pex_jw_int(&w, "mpd_bytes", (int64_t)se->mpd_bytes);
            pex_jw_int(&w, "rollup_bytes", (int64_t)se->rollup_bytes);
            pex_jw_int(&w, "tiers_mask", (int64_t)(se->tiers_mask ? se->tiers_mask : MLOG_TIER_BIT_RAW));
            pex_jw_int(&w, "samples", (int64_t)samples);
            pex_jw_int(&w, "t_start_us", (int64_t)t_start_us);
            pex_jw_int(&w, "t_end_us", (int64_t)t_end_us);
            pex_jw_int(&w, "energy_nwh", energy_nwh);
            pex_jw_bool(&w, "has_energy", has_energy);
            pex_jw_end(&w);
            emitted++;
        }
    }
    pex_jw_end(&w);

    /* On-meter flash recordings via METER_CMD_OFFLINE_LIST (only on first page) */
    pex_jw_arr(&w, "meter_recordings");
    for (uint32_t i = 0; offset == 0 && i < METER_MAX_DEVICES; i++) {
        um_meter_t *m = &s_um.meters[i];
        if (!m->in_use || !m->ctrl || !(m->desc.caps & METER_CAP_OFFLINE)) { continue; }
        if (serial[0] && strcmp(m->desc.serial, serial) != 0) { continue; }
        if (w.len + 600u >= cap) { truncated = 1; break; }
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

    pex_jw_bool(&w, "scanning", s_um.logger.scan_active || s_um.logger.meta_scan_active);
    pex_jw_int(&w, "total", (int64_t)total_matching);
    pex_jw_int(&w, "offset", offset);
    if (truncated) {
        pex_jw_bool(&w, "truncated", 1);
        pex_jw_int(&w, "next_offset", offset + (int64_t)emitted);
    }
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

/* 7. usb_meter.log_query (raw fmt 1/2 + multi-rate LOD rollup fmt 4) */
static uint8_t select_query_tier(uint8_t req_tier, uint8_t avail_mask,
                                 uint64_t span_us, uint32_t target_points,
                                 uint16_t est_sps, uint32_t mlog_bytes) {
    if (avail_mask == 0u) { avail_mask = MLOG_TIER_BIT_RAW; }
    if (target_points == 0u) { target_points = 128u; }

    if (req_tier != MLOG_TIER_AUTO) {
        if (req_tier == MLOG_TIER_RAW || req_tier == MLOG_TIER_INVALID) {
            return MLOG_TIER_RAW;
        }
        if (avail_mask & (uint8_t)(1u << req_tier)) { return req_tier; }
        /* Legacy raw-only session fallback */
        if ((avail_mask & (uint8_t)~MLOG_TIER_BIT_RAW) == 0u) { return MLOG_TIER_RAW; }
        /* Requested rollup unavailable (e.g. t100ms at 10 SPS) */
        if (req_tier == MLOG_TIER_100MS && span_us > 0u && span_us <= 10000000ull) {
            return MLOG_TIER_RAW;
        }
        for (uint8_t t = (uint8_t)(req_tier + 1u); t <= MLOG_TIER_1M; t++) {
            if (avail_mask & (uint8_t)(1u << t)) { return t; }
        }
        return MLOG_TIER_RAW;
    }

    /* tier == "auto" */
    if ((avail_mask & (uint8_t)~MLOG_TIER_BIT_RAW) == 0u) {
        return MLOG_TIER_RAW;
    }
    uint64_t limit = (uint64_t)target_points * 2ull;
    if (span_us == 0u) {
        if (mlog_bytes > 0u && mlog_bytes <= 64u * 1024u) {
            if (avail_mask & MLOG_TIER_BIT_100MS) { return MLOG_TIER_100MS; }
            if (avail_mask & MLOG_TIER_BIT_1S)    { return MLOG_TIER_1S; }
        } else if (mlog_bytes > 0u && mlog_bytes <= 1024u * 1024u) {
            if (avail_mask & MLOG_TIER_BIT_1S)    { return MLOG_TIER_1S; }
            if (avail_mask & MLOG_TIER_BIT_10S)   { return MLOG_TIER_10S; }
        } else {
            if (avail_mask & MLOG_TIER_BIT_10S)   { return MLOG_TIER_10S; }
            if (avail_mask & MLOG_TIER_BIT_1M)    { return MLOG_TIER_1M; }
        }
        return MLOG_TIER_RAW;
    }

    uint64_t sps = est_sps ? (uint64_t)est_sps : 100ull;
    uint64_t raw_pts = (span_us * sps + 999999ull) / 1000000ull;
    if (raw_pts <= limit) {
        return MLOG_TIER_RAW;
    }

    uint8_t coarsest = MLOG_TIER_RAW;
    for (uint8_t t = MLOG_TIER_100MS; t <= MLOG_TIER_1M; t++) {
        if (!(avail_mask & (uint8_t)(1u << t))) { continue; }
        coarsest = t;
        uint32_t bus = meter_log_tier_bucket_us(t);
        uint64_t buckets = (span_us + (uint64_t)bus - 1ull) / (uint64_t)bus;
        if (buckets <= limit) {
            return t;
        }
    }
    return coarsest;
}

typedef struct {
    mrol_record_t *out;
    uint16_t       n_out;
    uint16_t       max_out;
    uint8_t        n_ch;
    uint8_t        minmax_ch;
    uint8_t        have_fold;
    uint8_t        stopped;
    uint8_t        desc_order;
    uint8_t        desc_gap;
    uint32_t       stride;
    uint32_t       start_idx;
    uint32_t       hi_idx;
    uint32_t       stop_next;
    uint32_t       fold_grp;
    uint32_t       fold_bidx;
    uint32_t       fold_cnt;
    int64_t        fold_sum[METER_MAX_CHANNELS];
    int32_t        fold_min[MROL_MINMAX_CH];
    int32_t        fold_max[MROL_MINMAX_CH];
} sync_mrol_fold_t;

static int sync_mrol_flush_fold(sync_mrol_fold_t *f) {
    if (!f->have_fold) { return 1; }
    mrol_record_t rec;
    memset(&rec, 0, sizeof(rec));
    rec.bucket_idx = f->fold_bidx;
    rec.count = (f->fold_cnt > 65535u) ? 65535u : (uint16_t)f->fold_cnt;
    for (uint8_t c = 0; c < f->n_ch; c++) {
        rec.mean[c] = (f->fold_cnt > 0u) ? (int32_t)(f->fold_sum[c] / (int64_t)f->fold_cnt) : 0;
    }
    for (uint8_t c = 0; c < f->minmax_ch; c++) {
        rec.min[c] = f->fold_min[c];
        rec.max[c] = f->fold_max[c];
    }
    f->have_fold = 0u;
    if (f->n_out > 0u) {
        uint32_t prev = f->out[f->n_out - 1u].bucket_idx;
        if (rec.bucket_idx <= prev) { return 1; }
        if (rec.bucket_idx - prev > 255u) {
            if (f->desc_order) {
                f->n_out = 0u;
                f->desc_gap = 1u;
            } else {
                f->stopped = 1u;
                f->stop_next = rec.bucket_idx;
                return 0;
            }
        }
    }
    if (f->n_out >= f->max_out) {
        f->stopped = 1u;
        f->stop_next = rec.bucket_idx;
        return 0;
    }
    f->out[f->n_out++] = rec;
    return 1;
}

static void sync_mrol_feed_cb(void *ctx, const mrol_record_t *r) {
    sync_mrol_fold_t *f = (sync_mrol_fold_t *)ctx;
    if (f->stopped || r->bucket_idx < f->start_idx) { return; }
    if (f->hi_idx != 0xFFFFFFFFu && r->bucket_idx > f->hi_idx) { return; }
    if (f->stride <= 1u) {
        if (f->n_out > 0u) {
            uint32_t prev = f->out[f->n_out - 1u].bucket_idx;
            if (r->bucket_idx <= prev) { return; }
            if (r->bucket_idx - prev > 255u) {
                if (f->desc_order) {
                    f->n_out = 0u;
                    f->desc_gap = 1u;
                } else {
                    f->stopped = 1u;
                    f->stop_next = r->bucket_idx;
                    return;
                }
            }
        }
        if (f->n_out >= f->max_out) {
            f->stopped = 1u;
            f->stop_next = r->bucket_idx;
            return;
        }
        f->out[f->n_out++] = *r;
        return;
    }
    uint32_t grp = r->bucket_idx / f->stride;
    if (f->have_fold && grp != f->fold_grp) {
        if (!sync_mrol_flush_fold(f)) { return; }
    }
    uint32_t cnt = r->count ? (uint32_t)r->count : 1u;
    if (!f->have_fold) {
        f->have_fold = 1u;
        f->fold_grp = grp;
        f->fold_bidx = r->bucket_idx;
        f->fold_cnt = cnt;
        for (uint8_t c = 0; c < f->n_ch; c++) {
            f->fold_sum[c] = (int64_t)r->mean[c] * (int64_t)cnt;
        }
        for (uint8_t c = 0; c < f->minmax_ch; c++) {
            f->fold_min[c] = r->min[c];
            f->fold_max[c] = r->max[c];
        }
    } else {
        f->fold_cnt += cnt;
        for (uint8_t c = 0; c < f->n_ch; c++) {
            f->fold_sum[c] += (int64_t)r->mean[c] * (int64_t)cnt;
        }
        for (uint8_t c = 0; c < f->minmax_ch; c++) {
            if (r->min[c] < f->fold_min[c]) { f->fold_min[c] = r->min[c]; }
            if (r->max[c] > f->fold_max[c]) { f->fold_max[c] = r->max[c]; }
        }
    }
}

static int query_ram_to_buf(const meter_log_stream_t *st,
                            uint64_t t_start_us, uint64_t t_end_us,
                            uint32_t max_points, uint32_t cursor,
                            uint8_t req_fmt, uint8_t desc_order, uint16_t max_frame,
                            uint8_t *wbuf, size_t wcap, size_t b64_cap,
                            meter_log_query_res_t *meta,
                            uint8_t *fmt_out, uint32_t *seq0_out) {
    memset(meta, 0, sizeof(*meta));
    if (seq0_out) { *seq0_out = 0u; }
    if (fmt_out) { *fmt_out = 1u; }
    uint8_t n_ch = st->desc.n_channels;
    if (n_ch == 0u || n_ch > METER_MAX_CHANNELS) { n_ch = 2u; }
    meta->n_channels = n_ch;
    meta->stride_records = 1u;
    if (!st->ram_ring || st->ram_count == 0u) { meta->done = 1u; return 0; }

    uint32_t oldest = (st->ram_count < st->ram_cap) ? 0u : st->ram_head;
    uint32_t first_idx = st->ram_count, match_count = 0u;
    for (uint32_t i = 0; i < st->ram_count; i++) {
        const meter_sample_t *s = &st->ram_ring[(oldest + i) % st->ram_cap];
        if (t_start_us && s->ts_us < t_start_us) { continue; }
        if (t_end_us && s->ts_us > t_end_us) { break; }
        if (match_count == 0u) { first_idx = i; meta->t_start_us = s->ts_us; }
        meta->t_end_us = s->ts_us;
        match_count++;
    }
    meta->total_records = match_count;
    if (match_count == 0u || cursor >= match_count) { meta->done = 1u; return 0; }
    if (max_points == 0u) { max_points = 128u; }

    uint32_t stride = (match_count > max_points)
                          ? ((match_count + max_points - 1u) / max_points)
                          : 1u;
    meta->stride_records = stride;

    uint32_t win_start = cursor;
    uint32_t win_end = match_count;

    /* Use compact fmt:2 only when stride == 1 AND adjacent timestamps fit in uint16_t dt_us */
    uint8_t use_fmt = 1u;
    if (req_fmt == 2u && stride == 1u) {
        use_fmt = 2u;
        uint32_t probe = desc_order
                             ? ((match_count > cursor + 1u) ? (match_count - cursor - 2u) : 0u)
                             : cursor;
        if (probe + 1u < match_count) {
            const meter_sample_t *s0 = &st->ram_ring[(oldest + first_idx + probe) % st->ram_cap];
            const meter_sample_t *s1 = &st->ram_ring[(oldest + first_idx + probe + 1u) % st->ram_cap];
            if (s1->ts_us < s0->ts_us || (s1->ts_us - s0->ts_us) > 65534ull || s1->seq != s0->seq + 1u) {
                use_fmt = 1u;
            }
        }
    }

    uint32_t max_per_page = raw_max_points_for_frame(max_frame, n_ch, use_fmt,
                                                     st->desc.serial, st->session_id,
                                                     wcap, b64_cap, max_points);
    if (desc_order) {
        uint32_t rem = match_count - cursor;
        uint32_t take = max_per_page * stride;
        if (take == 0u) { take = 1u; }
        win_end = rem;
        win_start = (rem > take) ? (rem - take) : 0u;
        /* Verify entire desc window is fmt:2 contiguous; else use fmt:1 for exact bounds */
        if (use_fmt == 2u) {
            for (uint32_t k = win_start + 1u; k < win_end; k++) {
                const meter_sample_t *sp = &st->ram_ring[(oldest + first_idx + k - 1u) % st->ram_cap];
                const meter_sample_t *sc = &st->ram_ring[(oldest + first_idx + k) % st->ram_cap];
                if (sc->ts_us < sp->ts_us || (sc->ts_us - sp->ts_us) > 65534ull || sc->seq != sp->seq + 1u) {
                    use_fmt = 1u;
                    max_per_page = raw_max_points_for_frame(max_frame, n_ch, 1u,
                                                            st->desc.serial, st->session_id,
                                                            wcap, b64_cap, max_points);
                    take = max_per_page * stride;
                    if (take == 0u) { take = 1u; }
                    win_start = (rem > take) ? (rem - take) : 0u;
                    break;
                }
            }
        }
    }
    if (fmt_out) { *fmt_out = use_fmt; }

    uint32_t pt_bytes = (use_fmt == 2u) ? (2u + 4u * (uint32_t)n_ch) : (12u + 4u * (uint32_t)n_ch);
    uint32_t pos = win_start;
    uint64_t last_ts = 0u;
    uint32_t last_seq = 0u;

    if (use_fmt == 2u) {
        while (pos < win_end && meta->n_points < max_per_page) {
            const meter_sample_t *s = &st->ram_ring[(oldest + first_idx + pos) % st->ram_cap];
            uint16_t dt = 0u;
            if (meta->n_points == 0u) {
                meta->t0_us = s->ts_us;
                if (seq0_out) { *seq0_out = s->seq; }
            } else {
                if (s->ts_us < last_ts || (s->ts_us - last_ts) > 65534ull || s->seq != last_seq + 1u) {
                    break;
                }
                dt = (uint16_t)(s->ts_us - last_ts);
            }
            uint8_t *p = wbuf + meta->raw_len;
            wr_u16_le(p, dt);
            p += 2;
            for (uint8_t c = 0; c < n_ch; c++) {
                wr_u32_le(p, (uint32_t)s->values[c]);
                p += 4;
            }
            meta->raw_len = (uint16_t)(meta->raw_len + pt_bytes);
            meta->n_points++;
            last_ts = s->ts_us;
            last_seq = s->seq;
            pos++;
        }
    } else {
        while (pos < win_end && meta->n_points < max_per_page) {
            uint32_t end = pos + stride;
            if (end > win_end) { end = win_end; }
            uint32_t cnt = end - pos;
            int64_t sum[METER_MAX_CHANNELS];
            memset(sum, 0, sizeof(sum));
            uint64_t ts_mid = 0u;
            uint32_t seq_mid = 0u;
            for (uint32_t k = 0; k < cnt; k++) {
                const meter_sample_t *s = &st->ram_ring[(oldest + first_idx + pos + k) % st->ram_cap];
                if (k == cnt / 2u) { ts_mid = s->ts_us; seq_mid = s->seq; }
                for (uint8_t c = 0; c < n_ch; c++) { sum[c] += s->values[c]; }
            }
            if (meta->n_points == 0u) { meta->t0_us = ts_mid; }
            uint8_t *p = wbuf + meta->raw_len;
            wr_u64_le(p, ts_mid);
            wr_u32_le(p + 8, seq_mid);
            p += 12;
            for (uint8_t c = 0; c < n_ch; c++) {
                wr_u32_le(p, (uint32_t)(int32_t)(sum[c] / (int64_t)cnt));
                p += 4;
            }
            meta->raw_len = (uint16_t)(meta->raw_len + pt_bytes);
            meta->n_points++;
            pos = end;
        }
    }

    if (desc_order) {
        meta->done = (win_start == 0u) ? 1u : 0u;
        meta->cursor_next = meta->done ? 0u : (match_count - win_start);
    } else {
        meta->done = (pos >= match_count) ? 1u : 0u;
        meta->cursor_next = meta->done ? 0u : pos;
    }
    return 0;
}

static int format_query_reply_buf(char *reply, size_t cap, uint16_t max_frame,
                                  const char *serial, const char *session_id,
                                  const char *source, uint8_t fmt, uint32_t seq0,
                                  uint8_t desc_order, uint64_t file_t_start_us,
                                  const meter_log_query_res_t *res,
                                  const uint8_t *raw_buf,
                                  char *b64_buf, size_t b64_cap) {
    size_t use_cap = (max_frame > 0u && (size_t)max_frame + 1u < cap) ? ((size_t)max_frame + 1u) : cap;
    if (use_cap > cap) { use_cap = cap; }
    uint32_t pt_stride = (fmt == 2u)
                             ? (2u + 4u * (uint32_t)res->n_channels)
                             : (12u + 4u * (uint32_t)res->n_channels);
    size_t b64_len = meter_log_b64_encode(raw_buf, res->raw_len, b64_buf, b64_cap);
    pex_jw_t w;
    pex_jw_init(&w, reply, use_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "source", source);
    if (serial && serial[0]) { pex_jw_str(&w, "serial", serial); }
    if (session_id && session_id[0]) { pex_jw_str(&w, "session_id", session_id); }
    pex_jw_str(&w, "tier", "raw");
    pex_jw_int(&w, "fmt", (int64_t)(fmt == 2u ? 2 : 1));
    pex_jw_int(&w, "n_ch", (int64_t)res->n_channels);
    pex_jw_int(&w, "stride", (int64_t)pt_stride);
    pex_jw_int(&w, "t0_us", (int64_t)res->t0_us);
    if (file_t_start_us > 0u) { pex_jw_int(&w, "file_t_start_us", (int64_t)file_t_start_us); }
    if (fmt == 2u) { pex_jw_int(&w, "seq0", (int64_t)seq0); }
    pex_jw_int(&w, "t_start_us", (int64_t)res->t_start_us);
    pex_jw_int(&w, "t_end_us", (int64_t)res->t_end_us);
    pex_jw_int(&w, "n", (int64_t)res->n_points);
    pex_jw_int(&w, "total", (int64_t)res->total_records);
    pex_jw_int(&w, "decimate", (int64_t)res->stride_records);
    if (desc_order) { pex_jw_str(&w, "order", "desc"); }
    pex_jw_int(&w, "cursor_next", (int64_t)res->cursor_next);
    pex_jw_bool(&w, "done", res->done);
    pex_jw_str(&w, "b64", b64_len ? b64_buf : "");
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

static int format_query_reply(char *reply, size_t cap, uint16_t max_frame,
                              const char *serial, const char *session_id,
                              const char *source, uint8_t fmt, uint32_t seq0,
                              uint64_t file_t_start_us,
                              const meter_log_query_res_t *res) {
    return format_query_reply_buf(reply, cap, max_frame, serial, session_id,
                                  source, fmt, seq0, 0u, file_t_start_us, res, res->raw,
                                  s_b64_buf, sizeof(s_b64_buf));
}

static int op_log_query(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "", session_id[32] = "", source[16] = "";
    char tier_s[16] = "", client_id[16] = "", order_s[8] = "";
    int64_t t_start = 0, t_end = 0, max_pts = 128, target_pts = 0, cursor = 0;
    int64_t ch_mask_i = 0, max_frame_i = UM_QUERY_FRAME_MAX, fmt_i = 1;
    int supersede = 0;

    (void)ensure_qbuf();

    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_str(params, "session_id", session_id, sizeof(session_id));
        pex_json_str(params, "source", source, sizeof(source));
        pex_json_str(params, "tier", tier_s, sizeof(tier_s));
        pex_json_str(params, "client_id", client_id, sizeof(client_id));
        pex_json_str(params, "order", order_s, sizeof(order_s));
        pex_json_int(params, "t_start_us", &t_start);
        pex_json_int(params, "t_end_us", &t_end);
        pex_json_int(params, "max_points", &max_pts);
        if (pex_json_int(params, "target_points", &target_pts) && target_pts > 0) {
            max_pts = target_pts;
        }
        pex_json_int(params, "cursor", &cursor);
        pex_json_int(params, "ch_mask", &ch_mask_i);
        pex_json_int(params, "max_frame", &max_frame_i);
        pex_json_int(params, "fmt", &fmt_i);
        pex_json_bool(params, "supersede", &supersede);
    }
    if (max_pts < 1) { max_pts = 1; }
    if (cursor < 0) { cursor = 0; }
    if (ch_mask_i < 0) { ch_mask_i = 0; }
    uint8_t req_ch_mask = (uint8_t)(ch_mask_i & 0xFF);
    uint8_t req_fmt = (fmt_i == 2) ? 2u : 1u;
    uint8_t desc_order = (strcmp(order_s, "desc") == 0) ? 1u : 0u;
    uint16_t max_frame = clamp_max_frame(max_frame_i, 1);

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

    /* Locate active stream & cached session metadata */
    meter_log_stream_t *st = serial[0] ? meter_log_stream_find_serial(&s_um.logger, serial) : NULL;
    if (!st && session_id[0]) {
        st = find_active_stream_by_sid(session_id);
    }
    if (!st && !session_id[0]) {
        um_meter_t *m = meter_by_serial(serial);
        if (m) { st = meter_log_stream_find(&s_um.logger, m->dev_id); }
    }
    int active_match = st && (!session_id[0] || strcmp(session_id, st->session_id) == 0);

    if (!session_id[0] && st) {
        cpy_str(session_id, sizeof(session_id), st->session_id);
        if (!serial[0]) { cpy_str(serial, sizeof(serial), st->desc.serial); }
    }

    const meter_log_session_t *se = NULL;
    for (uint32_t i = 0; i < s_um.logger.n_sessions; i++) {
        const meter_log_session_t *cand = &s_um.logger.sessions[i];
        if (session_id[0] && strcmp(cand->session_id, session_id) == 0 &&
            (!serial[0] || strcmp(cand->serial, serial) == 0)) {
            se = cand;
            if (!serial[0]) { cpy_str(serial, sizeof(serial), se->serial); }
            break;
        }
    }

    /* Determine available tiers & effective tier */
    uint8_t req_tier = tier_s[0] ? meter_log_tier_from_name(tier_s) : MLOG_TIER_RAW;
    uint8_t avail_mask = 0u;
    if (active_match && st) { avail_mask |= st->tiers_mask; }
    if (se) { avail_mask |= se->tiers_mask; }
    if (avail_mask == 0u) { avail_mask = MLOG_TIER_BIT_RAW; }

    uint64_t s_lo = t_start ? (uint64_t)t_start
                            : (active_match && st ? st->first_ts_us : (se ? se->t_start_us : 0ull));
    uint64_t s_hi = t_end ? (uint64_t)t_end
                          : (active_match && st ? st->last_ts_us : (se ? se->t_end_us : 0ull));
    uint64_t span_us = (s_hi > s_lo) ? (s_hi - s_lo) : 0ull;
    uint16_t est_sps = 0u;
    if (active_match && st) {
        um_meter_t *m = meter_by_id(st->dev_id);
        if (m && m->sps > 0u) { est_sps = m->sps; }
        else if (st->cur_sps > 0u) { est_sps = st->cur_sps; }
    }
    uint8_t tier = select_query_tier(req_tier, avail_mask, span_us, (uint32_t)max_pts,
                                     est_sps, se ? se->mlog_bytes : 0u);

    /* Lazy t100ms pre-switch fallback for active streams (before t100ms activated) */
    if (tier == MLOG_TIER_100MS && active_match && st) {
        uint64_t t100_t0 = 0u;
        if (meter_log_mrol_stream_info(st, MLOG_TIER_100MS, &t100_t0, NULL) && t100_t0 > 0u) {
            if ((t_end > 0 && (uint64_t)t_end < t100_t0) ||
                (t_start > 0 && (uint64_t)t_start < t100_t0 &&
                 st->first_ts_us > 0u && t100_t0 > st->first_ts_us + 1000000ull)) {
                tier = MLOG_TIER_RAW;
            }
        }
    }

    /* Case B: Multi-rate Rollup query (t100ms / t1s / t10s / t1m) -> fmt: 4 */
    if (tier >= MLOG_TIER_100MS && tier <= MLOG_TIER_1M) {
        uint64_t t0_us = 0u;
        uint32_t disk_recs = 0u;
        int has_ram_mrol = active_match && st &&
                           meter_log_mrol_stream_info(st, tier, &t0_us, &disk_recs);

        /* Serve directly from RAM if requested or nothing flushed to SD yet for this tier */
        if (has_ram_mrol &&
            (strcmp(source, "ram") == 0 || (strcmp(source, "sd") != 0 && disk_recs == 0u))) {
            uint8_t n_ch = st->desc.n_channels;
            uint8_t mm = (n_ch >= MROL_MINMAX_CH) ? MROL_MINMAX_CH : n_ch;
            uint32_t bus = meter_log_tier_bucket_us(tier);
            uint16_t sync_mf = (cap > 1u && (size_t)max_frame > cap - 1u) ? (uint16_t)(cap - 1u) : max_frame;
            if (!s_um.qbuf && sync_mf > UM_QUERY_FRAME_MAX) { sync_mf = UM_QUERY_FRAME_MAX; }

            sync_mrol_fold_t f;
            memset(&f, 0, sizeof(f));
            int use_psram_recs = (s_um.qbuf != NULL && s_um.qjob.state == QJOB_IDLE);
            f.out = use_psram_recs ? s_um.qbuf->recs : s_sync_q.mrol_recs;
            f.max_out = mrol_compute_max_out(sync_mf, n_ch, req_ch_mask, st->desc.serial,
                                             st->session_id,
                                             use_psram_recs ? UM_MROL_PSRAM_RECS : UM_MROL_SRAM_RECS);
            f.n_ch = n_ch;
            f.minmax_ch = mm;
            f.desc_order = desc_order;
            uint32_t want_lo = (t_start > 0 && (uint64_t)t_start > t0_us && bus > 0u)
                                   ? (uint32_t)(((uint64_t)t_start - t0_us) / (uint64_t)bus)
                                   : 0u;
            uint32_t want_hi = 0xFFFFFFFFu;
            int empty_range = 0;
            if (t_end > 0 && bus > 0u) {
                if ((uint64_t)t_end < t0_us) { empty_range = 1; want_hi = 0u; }
                else { want_hi = (uint32_t)(((uint64_t)t_end - t0_us) / (uint64_t)bus); }
            }
            f.start_idx = ((uint32_t)cursor > want_lo) ? (uint32_t)cursor : want_lo;
            f.hi_idx = want_hi;

            uint32_t est_b = 0u;
            if (!empty_range && bus > 0u) {
                uint32_t hi_ref = (want_hi != 0xFFFFFFFFu)
                                      ? want_hi
                                      : ((st->last_ts_us >= t0_us) ? (uint32_t)((st->last_ts_us - t0_us) / (uint64_t)bus) : 0u);
                est_b = (hi_ref >= want_lo) ? (hi_ref - want_lo + 1u) : 0u;
            }
            f.stride = (est_b > (uint32_t)max_pts) ? ((est_b + (uint32_t)max_pts - 1u) / (uint32_t)max_pts) : 1u;
            if (f.stride > 255u) { f.stride = 255u; }

            uint32_t orig_lo = want_lo;
            uint32_t orig_hi = (est_b > 0u) ? (orig_lo + est_b - 1u) : orig_lo;
            uint8_t sync_done = f.stopped ? 0u : 1u;
            uint32_t sync_cnext = f.stopped ? f.stop_next : 0u;
            if (desc_order && !empty_range) {
                if (est_b == 0u || (uint32_t)cursor >= est_b) {
                    empty_range = 1;
                } else {
                    uint32_t eff_hi = orig_hi - (uint32_t)cursor;
                    uint32_t max_g = f.max_out ? (uint32_t)f.max_out : 1u;
                    uint32_t hi_grp = eff_hi / f.stride;
                    uint32_t lo_grp = (hi_grp >= max_g - 1u) ? (hi_grp - (max_g - 1u)) : 0u;
                    uint32_t aligned_lo = lo_grp * f.stride;
                    uint32_t eff_lo = (aligned_lo > orig_lo) ? aligned_lo : orig_lo;
                    f.start_idx = eff_lo;
                    f.hi_idx = eff_hi;
                }
            }

            if (!empty_range) {
                (void)meter_log_mrol_ram_tail(st, tier, f.start_idx, f.hi_idx, sync_mrol_feed_cb, &f);
                if (!f.stopped) { (void)sync_mrol_flush_fold(&f); }
            }
            if (desc_order) {
                if (f.desc_gap && f.n_out > 0u) {
                    uint32_t first_b = f.out[0].bucket_idx;
                    sync_done = 0u;
                    sync_cnext = (orig_hi >= first_b) ? (orig_hi - first_b + 1u) : ((uint32_t)cursor + 1u);
                } else {
                    sync_done = (empty_range || f.start_idx <= orig_lo) ? 1u : 0u;
                    sync_cnext = sync_done ? 0u : (orig_hi - f.start_idx + 1u);
                }
            } else {
                sync_done = f.stopped ? 0u : 1u;
                sync_cnext = f.stopped ? f.stop_next : 0u;
            }
            uint64_t file_t_start = t0_us;
            if (st->first_ts_us > 0u && (file_t_start == 0u || st->first_ts_us < file_t_start)) {
                file_t_start = st->first_ts_us;
            }
            uint8_t *wbuf = s_um.qbuf ? s_um.qbuf->wire : (uint8_t *)s_emit_buf;
            size_t   wcap = s_um.qbuf ? sizeof(s_um.qbuf->wire) : sizeof(s_emit_buf);
            char    *bbuf = s_um.qbuf ? s_um.qbuf->b64 : s_b64_buf;
            size_t   bcap = s_um.qbuf ? sizeof(s_um.qbuf->b64) : sizeof(s_b64_buf);
            return encode_mrol_fmt4_json(
                reply, cap, sync_mf, 0u, "ram", st->desc.serial, st->session_id,
                tier, n_ch, req_ch_mask, t0_us, file_t_start, est_b, f.stride,
                f.out, f.n_out, sync_cnext, sync_done, desc_order, orig_hi,
                wbuf, wcap, bbuf, bcap);
        }

        if (!session_id[0] || !serial[0]) {
            return reply_err(reply, cap, "not_found", "session not found");
        }
        char mrol_path[128] = "";
        meter_log_build_tier_path(&s_um.logger, serial, session_id, tier,
                                  mrol_path, sizeof(mrol_path));

        /* Non-SD sync FS path */
        if (strncmp(mrol_path, "sd:/", 4) != 0) {
            mrol_file_hdr_t hdr;
            memset(&hdr, 0, sizeof(hdr));
            if (meter_log_mrol_read_file_sync(&s_pex_fs_ops, mrol_path, 0u, 0u, &hdr, NULL, NULL) == 0) {
                int fb_raw = 0;
                if (tier == MLOG_TIER_100MS && hdr.t0_us > 0u) {
                    if (t_end > 0 && (uint64_t)t_end < hdr.t0_us) {
                        fb_raw = 1;
                    } else if (t_start > 0 && (uint64_t)t_start < hdr.t0_us) {
                        uint64_t st0 = find_session_t_start_us(serial, session_id);
                        if (st0 > 0u && hdr.t0_us > st0 + 1000000ull) { fb_raw = 1; }
                    }
                }
                if (fb_raw) {
                    tier = MLOG_TIER_RAW;
                    goto raw_query_fallback;
                }
                uint16_t sync_mf = (cap > 1u && (size_t)max_frame > cap - 1u) ? (uint16_t)(cap - 1u) : max_frame;
                if (!s_um.qbuf && sync_mf > UM_QUERY_FRAME_MAX) { sync_mf = UM_QUERY_FRAME_MAX; }
                sync_mrol_fold_t f;
                memset(&f, 0, sizeof(f));
                f.out = s_sync_q.mrol_recs;
                f.max_out = mrol_compute_max_out(sync_mf, hdr.n_channels, req_ch_mask, serial,
                                                 session_id, UM_MROL_SRAM_RECS);
                f.n_ch = hdr.n_channels;
                f.minmax_ch = hdr.minmax_ch;
                uint32_t want_lo = (t_start > 0 && (uint64_t)t_start > hdr.t0_us && hdr.bucket_us > 0u)
                                       ? (uint32_t)(((uint64_t)t_start - hdr.t0_us) / (uint64_t)hdr.bucket_us)
                                       : 0u;
                uint32_t want_hi = (t_end > 0 && (uint64_t)t_end >= hdr.t0_us && hdr.bucket_us > 0u)
                                       ? (uint32_t)(((uint64_t)t_end - hdr.t0_us) / (uint64_t)hdr.bucket_us)
                                       : 0xFFFFFFFFu;
                f.start_idx = ((uint32_t)cursor > want_lo) ? (uint32_t)cursor : want_lo;
                f.hi_idx = want_hi;
                uint32_t est_b = (want_hi != 0xFFFFFFFFu && want_hi >= want_lo) ? (want_hi - want_lo + 1u) : 0u;
                f.stride = (est_b > (uint32_t)max_pts) ? ((est_b + (uint32_t)max_pts - 1u) / (uint32_t)max_pts) : 1u;
                if (f.stride > 255u) { f.stride = 255u; }
                int cnt = meter_log_mrol_read_file_sync(&s_pex_fs_ops, mrol_path, f.start_idx, f.hi_idx,
                                                        &hdr, sync_mrol_feed_cb, &f);
                if (cnt >= 0) {
                    if (!f.stopped) { (void)sync_mrol_flush_fold(&f); }
                    uint64_t file_t_start = hdr.t0_us;
                    uint64_t st0 = find_session_t_start_us(serial, session_id);
                    if (st0 > 0u && (file_t_start == 0u || st0 < file_t_start)) {
                        file_t_start = st0;
                    }
                    uint8_t *wbuf = s_um.qbuf ? s_um.qbuf->wire : (uint8_t *)s_emit_buf;
                    size_t   wcap = s_um.qbuf ? sizeof(s_um.qbuf->wire) : sizeof(s_emit_buf);
                    char    *bbuf = s_um.qbuf ? s_um.qbuf->b64 : s_b64_buf;
                    size_t   bcap = s_um.qbuf ? sizeof(s_um.qbuf->b64) : sizeof(s_b64_buf);
                    return encode_mrol_fmt4_json(
                        reply, cap, sync_mf, 0u, "sd", serial, session_id,
                        tier, hdr.n_channels, req_ch_mask, hdr.t0_us, file_t_start,
                        est_b ? est_b : (uint32_t)cnt, f.stride,
                        f.out, f.n_out, f.stopped ? f.stop_next : 0u, f.stopped ? 0u : 1u, 0u, 0u,
                        wbuf, wcap, bbuf, bcap);
                }
            }
        }

        /* Async SD rollup query */
        um_qjob_req_t req;
        memset(&req, 0, sizeof(req));
        req.valid = 1u;
        req.is_mpd = 0u;
        req.tier = tier;
        req.ch_mask = req_ch_mask;
        req.req_fmt = 4u;
        req.desc_order = desc_order;
        req.max_frame = max_frame;
        req.query_id = ++s_um.next_query_id;
        req.max_points = (uint32_t)max_pts;
        req.cursor = (uint32_t)cursor;
        req.t_start_us = (uint64_t)t_start;
        req.t_end_us = (uint64_t)t_end;
        cpy_str(req.path, sizeof(req.path), mrol_path);
        cpy_str(req.serial, sizeof(req.serial), serial);
        cpy_str(req.session_id, sizeof(req.session_id), session_id);
        cpy_str(req.client_id, sizeof(req.client_id), client_id);
        return qjob_submit_req(&req, supersede, reply, cap);
    }

raw_query_fallback:
    /* Case C: Raw Live RAM ring query */
    int ram_covers_window = 0;
    if (active_match && st && st->ram_ring && st->ram_count > 0u) {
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
        int use_psram = (s_um.qbuf != NULL && s_um.qjob.state == QJOB_IDLE);
        uint16_t sync_mf = (cap > 1u && (size_t)max_frame > cap - 1u) ? (uint16_t)(cap - 1u) : max_frame;
        if (!use_psram && sync_mf > UM_QUERY_FRAME_MAX) { sync_mf = UM_QUERY_FRAME_MAX; }
        uint8_t *wbuf = use_psram ? s_um.qbuf->wire : s_sync_q.qres.raw;
        size_t   wcap = use_psram ? sizeof(s_um.qbuf->wire) : sizeof(s_sync_q.qres.raw);
        char    *bbuf = use_psram ? s_um.qbuf->b64 : s_b64_buf;
        size_t   bcap = use_psram ? sizeof(s_um.qbuf->b64) : sizeof(s_b64_buf);
        uint8_t used_fmt = 1u;
        uint32_t seq0 = 0u;
        if (query_ram_to_buf(st, (uint64_t)t_start, (uint64_t)t_end,
                             (uint32_t)max_pts, (uint32_t)cursor,
                             req_fmt, desc_order, sync_mf, wbuf, wcap, bcap,
                             &s_sync_q.qres, &used_fmt, &seq0) != 0) {
            return reply_err(reply, cap, "query_failed", "RAM ring query failed");
        }
        return format_query_reply_buf(reply, cap, sync_mf, st->desc.serial, st->session_id,
                                      "ram", used_fmt, seq0, desc_order, st->first_ts_us,
                                      &s_sync_q.qres, wbuf, bbuf, bcap);
    }

    /* Case D: SD card .mlog query */
    char mlog_path[128] = "";
    if (se && se->path[0]) {
        cpy_str(mlog_path, sizeof(mlog_path), se->path);
    } else if (active_match && st && st->mlog_path[0]) {
        cpy_str(mlog_path, sizeof(mlog_path), st->mlog_path);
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
            uint64_t fts = find_session_t_start_us(serial, session_id);
            return format_query_reply(reply, cap, max_frame, serial, session_id,
                                      "sd", 1u, 0u, fts, &s_sync_q.qres);
        }
    }

    /* Async SD card raw query job */
    um_qjob_req_t req;
    memset(&req, 0, sizeof(req));
    req.valid = 1u;
    req.is_mpd = 0u;
    req.tier = MLOG_TIER_RAW;
    req.ch_mask = req_ch_mask;
    req.req_fmt = req_fmt;
    req.desc_order = desc_order;
    req.max_frame = max_frame;
    req.query_id = ++s_um.next_query_id;
    req.max_points = (uint32_t)max_pts;
    req.cursor = (uint32_t)cursor;
    req.t_start_us = (uint64_t)t_start;
    req.t_end_us = (uint64_t)t_end;
    cpy_str(req.path, sizeof(req.path), mlog_path);
    cpy_str(req.serial, sizeof(req.serial), serial);
    cpy_str(req.session_id, sizeof(req.session_id), session_id);
    cpy_str(req.client_id, sizeof(req.client_id), client_id);
    return qjob_submit_req(&req, supersede, reply, cap);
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
    int supersede = 0;
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_str(params, "session_id", session_id, sizeof(session_id));
        pex_json_str(params, "source", source, sizeof(source));
        pex_json_int(params, "t_start_us", &t_start);
        pex_json_int(params, "t_end_us", &t_end);
        pex_json_int(params, "max_events", &max_ev);
        pex_json_int(params, "cursor", &cursor);
        pex_json_bool(params, "supersede", &supersede);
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
    um_qjob_req_t req;
    memset(&req, 0, sizeof(req));
    req.valid = 1u;
    req.is_mpd = 1u;
    req.tier = MLOG_TIER_RAW;
    req.max_frame = UM_QUERY_FRAME_MAX;
    req.query_id = ++s_um.next_query_id;
    req.max_points = (uint32_t)max_ev;
    req.cursor = (uint32_t)cursor;
    req.t_start_us = (uint64_t)t_start;
    req.t_end_us = (uint64_t)t_end;
    cpy_str(req.path, sizeof(req.path), mpd_path);
    cpy_str(req.serial, sizeof(req.serial), serial);
    cpy_str(req.session_id, sizeof(req.session_id), session_id);
    return qjob_submit_req(&req, supersede, reply, cap);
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

/* 9b. usb_meter.log_control (start / pause / resume / stop / restart SD recording) */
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
    if (strcmp(action_s, "start") == 0)         { act = MLOG_ACT_START; }
    else if (strcmp(action_s, "pause") == 0)    { act = MLOG_ACT_PAUSE; }
    else if (strcmp(action_s, "resume") == 0)   { act = MLOG_ACT_RESUME; }
    else if (strcmp(action_s, "stop") == 0)     { act = MLOG_ACT_STOP; }
    else if (strcmp(action_s, "restart") == 0)  { act = MLOG_ACT_RESTART; }
    if (act == 0xFFu) {
        return reply_err(reply, cap, "bad_action", "expected start/pause/resume/stop/restart");
    }

    um_meter_t *m = (dev_id > 0) ? meter_by_id((uint32_t)dev_id) : meter_by_serial(serial);
    if (!m) {
        return reply_err(reply, cap, "no_meter", "matching meter not found");
    }

    meter_log_stream_t *st_before = meter_log_stream_find(&s_um.logger, m->dev_id);
    char prev_sid[32] = "";
    if (st_before) {
        cpy_str(prev_sid, sizeof(prev_sid), st_before->session_id);
    }

    int rc = meter_log_rec_control(&s_um.logger, m->dev_id, act);
    if (rc == -10) {
        return reply_err(reply, cap, "busy", "flushing previous session; retry shortly");
    }
    if (rc < 0) {
        return reply_err(reply, cap, "log_ctrl_failed", "failed to update recording state");
    }
    if (s_um.qjob.state == QJOB_IDLE || qjob_is_swappable(s_um.qjob.state)) {
        meter_log_poll(&s_um.logger);
    }
    s_um.roster_dirty = 1u;

    meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, m->dev_id);
    int new_session = meter_log_take_restart_completed(&s_um.logger, m->dev_id);
    if (!new_session && st && st->rec_state == MLOG_REC_RECORDING &&
        prev_sid[0] && strcmp(prev_sid, st->session_id) != 0) {
        new_session = 1;
    }
    int pending_restart = (st && st->pending_restart) ? 1 : 0;
    if (new_session || pending_restart) {
        reset_meter_energy(m);
    }

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_int(&w, "dev_id", (int64_t)m->dev_id);
    pex_jw_str(&w, "serial", m->desc.serial);
    pex_jw_str(&w, "rec_state", st ? rec_state_str(st->rec_state) : "stopped");
    pex_jw_str(&w, "session_id", st ? st->session_id : "");
    pex_jw_bool(&w, "new_session", new_session);
    pex_jw_bool(&w, "pending_restart", pending_restart);
    pex_jw_int(&w, "energy_nwh", m->energy_nwh);
    pex_jw_int(&w, "charge_nah", m->charge_nah);
    pex_jw_int(&w, "samples", st ? (int64_t)st->total_samples : 0);
    pex_jw_int(&w, "bytes_written", st ? (int64_t)((uint64_t)st->sd_bytes_written +
                                                   (uint64_t)st->pd_bytes_written +
                                                   (uint64_t)meter_log_stream_rollup_bytes(st)) : 0);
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

/* 10b. usb_meter.log_rename */
static int op_log_rename(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char serial[32] = "", session_id[32] = "", new_name[32] = "";
    if (params) {
        pex_json_str(params, "serial", serial, sizeof(serial));
        pex_json_str(params, "session_id", session_id, sizeof(session_id));
        if (!pex_json_str(params, "new_name", new_name, sizeof(new_name)) || !new_name[0]) {
            pex_json_str(params, "new_session_id", new_name, sizeof(new_name));
        }
    }
    if (!serial[0] || !session_id[0] || !new_name[0]) {
        return reply_err(reply, cap, "bad_request", "serial, session_id and new_name required");
    }
    char sanitized[32] = "";
    int rc = meter_log_rename_session(&s_um.logger, serial, session_id, new_name,
                                      sanitized, sizeof(sanitized));
    if (rc == -10) {
        return reply_err(reply, cap, "busy", "session is active or rename in progress");
    }
    if (rc == -17) {
        return reply_err(reply, cap, "exists", "a session with that name already exists");
    }
    if (rc < 0) {
        return reply_err(reply, cap, "rename_failed", "invalid name or rename unsupported");
    }
    if (s_um.qjob.state == QJOB_IDLE || qjob_is_swappable(s_um.qjob.state)) {
        meter_log_poll(&s_um.logger);
    }
    s_um.roster_dirty = 1u;

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_str(&w, "serial", serial);
    pex_jw_str(&w, "old_session_id", session_id);
    pex_jw_str(&w, "session_id", sanitized);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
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

/* ---- Native Lua bindings: require("usb_meter") --------------------------- */
#define UM_LUA_SAMPLES_DEF  16u
#define UM_LUA_SAMPLES_MAX  64u

static int ci_eq_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (!ca || !cb) { return 0; }
        if (ca >= 'A' && ca <= 'Z') { ca = (char)(ca + ('a' - 'A')); }
        if (cb >= 'A' && cb <= 'Z') { cb = (char)(cb + ('a' - 'A')); }
        if (ca != cb) { return 0; }
    }
    return 1;
}

static um_meter_t *lua_first_meter(void) {
    um_meter_t *fallback = NULL;
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (!s_um.meters[i].in_use) { continue; }
        if (!s_um.meters[i].desc.is_bootloader) { return &s_um.meters[i]; }
        if (!fallback) { fallback = &s_um.meters[i]; }
    }
    return fallback;
}

static um_meter_t *lua_find_meter(lua_State *L, int arg) {
    int t = pexlua_type(L, arg);
    if (t == PEXLUA_TNONE || t == PEXLUA_TNIL) {
        return lua_first_meter();
    }
    if (t == PEXLUA_TNUMBER) {
        int64_t id = pexlua_checkint(L, arg);
        return (id > 0) ? meter_by_id((uint32_t)id) : NULL;
    }
    if (t == PEXLUA_TSTRING) {
        size_t len = 0;
        const char *s = pexlua_checkstr(L, arg, &len);
        if (!s || len == 0u) { return lua_first_meter(); }
        /* 1. Exact serial match */
        for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
            if (s_um.meters[i].in_use && strcmp(s_um.meters[i].desc.serial, s) == 0) {
                return &s_um.meters[i];
            }
        }
        /* 2. Exact case-insensitive model match */
        for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
            if (s_um.meters[i].in_use &&
                strlen(s_um.meters[i].desc.model) == len &&
                ci_eq_n(s_um.meters[i].desc.model, s, len)) {
                return &s_um.meters[i];
            }
        }
        /* 3. Serial prefix match */
        for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
            if (s_um.meters[i].in_use && strncmp(s_um.meters[i].desc.serial, s, len) == 0) {
                return &s_um.meters[i];
            }
        }
        /* 4. Case-insensitive model prefix match */
        for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
            if (s_um.meters[i].in_use && ci_eq_n(s_um.meters[i].desc.model, s, len)) {
                return &s_um.meters[i];
            }
        }
    }
    return NULL;
}

static double lua_ch_scale(const meter_channel_t *ch, int32_t raw) {
    int32_t num = ch->scale_num ? ch->scale_num : 1;
    int32_t den = ch->scale_den ? ch->scale_den : 1;
    return ((double)raw * (double)num) / (double)den;
}

static int lua_find_channel(const meter_desc_t *desc, const char *id) {
    if (!desc || !id || !id[0]) { return -1; }
    uint8_t n = desc->n_channels;
    if (n > METER_MAX_CHANNELS) { n = METER_MAX_CHANNELS; }
    for (uint8_t c = 0; c < n; c++) {
        if (desc->channels[c].id[0] && strcmp(desc->channels[c].id, id) == 0) {
            return (int)c;
        }
    }
    return -1;
}

static int lua_vbus_idx(const meter_desc_t *desc) {
    int c = lua_find_channel(desc, "vbus");
    if (c >= 0) { return c; }
    if (desc->n_channels >= 1u && desc->channels[0].id[0] == '\0') { return 0; }
    return -1;
}

static int lua_ibus_idx(const meter_desc_t *desc) {
    int c = lua_find_channel(desc, "ibus");
    if (c >= 0) { return c; }
    if (desc->n_channels >= 2u && desc->channels[1].id[0] == '\0') { return 1; }
    return -1;
}

static uint8_t lua_sample_vip(const meter_desc_t *desc, const meter_sample_t *s,
                              double *vbus, double *ibus, double *power) {
    int vi = lua_vbus_idx(desc);
    int ii = lua_ibus_idx(desc);
    uint8_t mask = 0u;
    double v = 0.0, i = 0.0;
    if (vi >= 0) { v = lua_ch_scale(&desc->channels[vi], s->values[vi]); mask |= 1u; }
    if (ii >= 0) { i = lua_ch_scale(&desc->channels[ii], s->values[ii]); mask |= 2u; }
    if (vbus)  { *vbus  = v; }
    if (ibus)  { *ibus  = i; }
    if (power) { *power = v * i; }
    return mask;
}

/* um.meters() -> { { dev_id, serial, model, driver, streaming, sps,
 *                    energy_wh, charge_ah, n_channels, channels = { ... } }, ... } */
static int l_um_meters(lua_State *L) {
    int cnt = 0;
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        if (s_um.meters[i].in_use) { cnt++; }
    }
    pexlua_newtable(L, cnt, 0);
    int64_t idx = 0;
    for (uint32_t i = 0; i < METER_MAX_DEVICES; i++) {
        const um_meter_t *m = &s_um.meters[i];
        if (!m->in_use) { continue; }
        idx++;
        uint8_t nch = m->desc.n_channels;
        if (nch > METER_MAX_CHANNELS) { nch = METER_MAX_CHANNELS; }

        pexlua_newtable(L, 0, 10);
        pexlua_pushint(L, (int64_t)m->dev_id);             pexlua_setfield(L, -2, "dev_id");
        pexlua_pushstr(L, m->desc.serial);                 pexlua_setfield(L, -2, "serial");
        pexlua_pushstr(L, m->desc.model);                  pexlua_setfield(L, -2, "model");
        pexlua_pushstr(L, m->desc.driver_name);            pexlua_setfield(L, -2, "driver");
        pexlua_pushbool(L, m->streaming ? 1 : 0);          pexlua_setfield(L, -2, "streaming");
        pexlua_pushint(L, (int64_t)m->sps);                pexlua_setfield(L, -2, "sps");
        pexlua_pushnum(L, (double)m->energy_nwh * 1e-9);   pexlua_setfield(L, -2, "energy_wh");
        pexlua_pushnum(L, (double)m->charge_nah * 1e-9);   pexlua_setfield(L, -2, "charge_ah");
        pexlua_pushint(L, (int64_t)nch);                   pexlua_setfield(L, -2, "n_channels");

        pexlua_newtable(L, (int)nch, 0);
        for (uint8_t c = 0; c < nch; c++) {
            const meter_channel_t *ch = &m->desc.channels[c];
            pexlua_newtable(L, 0, 5);
            pexlua_pushstr(L, ch->id);                     pexlua_setfield(L, -2, "id");
            pexlua_pushstr(L, ch->label);                  pexlua_setfield(L, -2, "label");
            pexlua_pushstr(L, ch->unit);                   pexlua_setfield(L, -2, "unit");
            pexlua_pushint(L, (int64_t)ch->scale_num);     pexlua_setfield(L, -2, "scale_num");
            pexlua_pushint(L, (int64_t)ch->scale_den);     pexlua_setfield(L, -2, "scale_den");
            pexlua_seti(L, -2, (int64_t)(c + 1u));
        }
        pexlua_setfield(L, -2, "channels");
        pexlua_seti(L, -2, idx);
    }
    return 1;
}

/* um.get(target, field) -> zero-allocation scalar getter */
static int l_um_get(lua_State *L) {
    const um_meter_t *m = lua_find_meter(L, 1);
    if (!m) { pexlua_pushnil(L); return 1; }

    int ft = pexlua_type(L, 2);
    if (ft == PEXLUA_TNUMBER) {
        int64_t ch = pexlua_checkint(L, 2);
        uint8_t nch = m->desc.n_channels;
        if (nch > METER_MAX_CHANNELS) { nch = METER_MAX_CHANNELS; }
        if (!m->have_sample || ch < 1 || ch > (int64_t)nch) {
            pexlua_pushnil(L);
            return 1;
        }
        pexlua_pushint(L, (int64_t)m->latest.values[(uint32_t)(ch - 1)]);
        return 1;
    }
    if (ft != PEXLUA_TSTRING) {
        pexlua_pushnil(L);
        return 1;
    }

    size_t flen = 0;
    const char *field = pexlua_checkstr(L, 2, &flen);
    if (!field || flen == 0u) { pexlua_pushnil(L); return 1; }

    /* Live meter state fields (available even before first sample) */
    if (strcmp(field, "streaming") == 0) {
        pexlua_pushbool(L, m->streaming ? 1 : 0);
        return 1;
    }
    if (strcmp(field, "sps") == 0) {
        pexlua_pushint(L, (int64_t)m->sps);
        return 1;
    }
    if (strcmp(field, "energy_wh") == 0) {
        pexlua_pushnum(L, (double)m->energy_nwh * 1e-9);
        return 1;
    }
    if (strcmp(field, "charge_ah") == 0) {
        pexlua_pushnum(L, (double)m->charge_nah * 1e-9);
        return 1;
    }

    /* Sample-derived fields require at least one ingested sample */
    if (!m->have_sample) { pexlua_pushnil(L); return 1; }

    if (strcmp(field, "ts_us") == 0) {
        pexlua_pushnum(L, (double)m->latest.ts_us);
        return 1;
    }
    if (strcmp(field, "seq") == 0) {
        pexlua_pushint(L, (int64_t)m->latest.seq);
        return 1;
    }
    if (strcmp(field, "age_ms") == 0) {
        pexlua_pushnum(L, (double)(pex_ms() - m->last_sample_ms));
        return 1;
    }
    if (strcmp(field, "power") == 0 || strcmp(field, "watts") == 0) {
        double p = 0.0;
        if (lua_sample_vip(&m->desc, &m->latest, NULL, NULL, &p) == 3u) {
            pexlua_pushnum(L, p);
        } else {
            pexlua_pushnil(L);
        }
        return 1;
    }
    if (strncmp(field, "raw.", 4) == 0) {
        const char *cid = field + 4;
        int c = lua_find_channel(&m->desc, cid);
        if (c < 0 && strcmp(cid, "vbus") == 0) { c = lua_vbus_idx(&m->desc); }
        if (c < 0 && strcmp(cid, "ibus") == 0) { c = lua_ibus_idx(&m->desc); }
        if (c >= 0) {
            pexlua_pushint(L, (int64_t)m->latest.values[c]);
        } else {
            pexlua_pushnil(L);
        }
        return 1;
    }

    int c = lua_find_channel(&m->desc, field);
    if (c < 0 && strcmp(field, "vbus") == 0) { c = lua_vbus_idx(&m->desc); }
    if (c < 0 && strcmp(field, "ibus") == 0) { c = lua_ibus_idx(&m->desc); }
    if (c >= 0) {
        pexlua_pushnum(L, lua_ch_scale(&m->desc.channels[c], m->latest.values[c]));
        return 1;
    }

    pexlua_pushnil(L);
    return 1;
}

/* um.latest([target]) -> full latest sample table or nil */
static int l_um_latest(lua_State *L) {
    const um_meter_t *m = lua_find_meter(L, 1);
    if (!m || !m->have_sample) { pexlua_pushnil(L); return 1; }

    uint8_t nch = m->desc.n_channels;
    if (nch > METER_MAX_CHANNELS) { nch = METER_MAX_CHANNELS; }
    double vbus = 0.0, ibus = 0.0, power = 0.0;
    uint8_t mask = lua_sample_vip(&m->desc, &m->latest, &vbus, &ibus, &power);

    pexlua_newtable(L, 0, 14 + (int)nch);
    pexlua_pushint(L, (int64_t)m->dev_id);                     pexlua_setfield(L, -2, "dev_id");
    pexlua_pushstr(L, m->desc.serial);                         pexlua_setfield(L, -2, "serial");
    pexlua_pushstr(L, m->desc.model);                          pexlua_setfield(L, -2, "model");
    pexlua_pushnum(L, (double)m->latest.ts_us);                pexlua_setfield(L, -2, "ts_us");
    pexlua_pushint(L, (int64_t)m->latest.seq);                 pexlua_setfield(L, -2, "seq");
    pexlua_pushnum(L, (double)(pex_ms() - m->last_sample_ms)); pexlua_setfield(L, -2, "age_ms");
    pexlua_pushint(L, (int64_t)m->sps);                        pexlua_setfield(L, -2, "sps");
    pexlua_pushbool(L, m->streaming ? 1 : 0);                  pexlua_setfield(L, -2, "streaming");
    if (mask & 1u) { pexlua_pushnum(L, vbus);  pexlua_setfield(L, -2, "vbus"); }
    if (mask & 2u) { pexlua_pushnum(L, ibus);  pexlua_setfield(L, -2, "ibus"); }
    if (mask == 3u){ pexlua_pushnum(L, power); pexlua_setfield(L, -2, "power"); }
    pexlua_pushnum(L, (double)m->energy_nwh * 1e-9);           pexlua_setfield(L, -2, "energy_wh");
    pexlua_pushnum(L, (double)m->charge_nah * 1e-9);           pexlua_setfield(L, -2, "charge_ah");

    for (uint8_t c = 0; c < nch; c++) {
        if (m->desc.channels[c].id[0]) {
            pexlua_pushnum(L, lua_ch_scale(&m->desc.channels[c], m->latest.values[c]));
            pexlua_setfield(L, -2, m->desc.channels[c].id);
        }
    }

    pexlua_newtable(L, (int)nch, 0);
    for (uint8_t c = 0; c < nch; c++) {
        pexlua_pushint(L, (int64_t)m->latest.values[c]);
        pexlua_seti(L, -2, (int64_t)(c + 1u));
    }
    pexlua_setfield(L, -2, "raw");
    return 1;
}

/* um.samples([target], [since_seq], [max_n]) -> { { ts_us, seq, vbus, ibus, power, raw = {...} }, ... }, last_seq */
static int l_um_samples(lua_State *L) {
    const um_meter_t *m = lua_find_meter(L, 1);
    if (!m) {
        pexlua_pushnil(L);
        pexlua_pushnil(L);
        return 2;
    }

    int has_since = 0;
    uint32_t since_seq = 0u;
    if (pexlua_type(L, 2) == PEXLUA_TNUMBER) {
        int64_t v = pexlua_checkint(L, 2);
        has_since = 1;
        since_seq = (v > 0) ? (uint32_t)v : 0u;
    }

    uint32_t max_n = UM_LUA_SAMPLES_DEF;
    if (pexlua_type(L, 3) == PEXLUA_TNUMBER) {
        int64_t v = pexlua_checkint(L, 3);
        if (v <= 0) { max_n = 0u; }
        else if (v > (int64_t)UM_LUA_SAMPLES_MAX) { max_n = UM_LUA_SAMPLES_MAX; }
        else { max_n = (uint32_t)v; }
    }

    const meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, m->dev_id);
    if (!st || !st->ram_ring || st->ram_cap == 0u || st->ram_count == 0u || max_n == 0u) {
        pexlua_newtable(L, 0, 0);
        uint32_t lseq = has_since ? since_seq : (m->have_sample ? m->latest.seq : 0u);
        pexlua_pushint(L, (int64_t)lseq);
        return 2;
    }

    uint32_t oldest = (st->ram_count < st->ram_cap) ? 0u : st->ram_head;
    uint32_t first_off = 0u;
    uint32_t take = 0u;

    if (!has_since) {
        take = (st->ram_count < max_n) ? st->ram_count : max_n;
        first_off = st->ram_count - take;
    } else {
        uint32_t found_first = 0u;
        for (uint32_t i = 0; i < st->ram_count; i++) {
            const meter_sample_t *s = &st->ram_ring[(oldest + i) % st->ram_cap];
            if (s->seq > since_seq) {
                if (!found_first) { first_off = i; found_first = 1u; }
                take++;
                if (take >= max_n) { break; }
            }
        }
    }

    uint8_t nch = m->desc.n_channels;
    if (nch > METER_MAX_CHANNELS) { nch = METER_MAX_CHANNELS; }

    pexlua_newtable(L, (int)take, 0);
    uint32_t last_seq = has_since ? since_seq : (m->have_sample ? m->latest.seq : 0u);
    int64_t out_i = 0;

    for (uint32_t i = first_off; i < st->ram_count && (uint32_t)out_i < take; i++) {
        const meter_sample_t *s = &st->ram_ring[(oldest + i) % st->ram_cap];
        if (has_since && s->seq <= since_seq) { continue; }
        double vbus = 0.0, ibus = 0.0, power = 0.0;
        (void)lua_sample_vip(&m->desc, s, &vbus, &ibus, &power);

        pexlua_newtable(L, 0, 6);
        pexlua_pushnum(L, (double)s->ts_us); pexlua_setfield(L, -2, "ts_us");
        pexlua_pushint(L, (int64_t)s->seq);  pexlua_setfield(L, -2, "seq");
        pexlua_pushnum(L, vbus);             pexlua_setfield(L, -2, "vbus");
        pexlua_pushnum(L, ibus);             pexlua_setfield(L, -2, "ibus");
        pexlua_pushnum(L, power);            pexlua_setfield(L, -2, "power");

        pexlua_newtable(L, (int)nch, 0);
        for (uint8_t c = 0; c < nch; c++) {
            pexlua_pushint(L, (int64_t)s->values[c]);
            pexlua_seti(L, -2, (int64_t)(c + 1u));
        }
        pexlua_setfield(L, -2, "raw");

        out_i++;
        pexlua_seti(L, -2, out_i);
        last_seq = s->seq;
    }

    pexlua_pushint(L, (int64_t)last_seq);
    return 2;
}

static int lua_tbl_int(lua_State *L, int idx, const char *k, int64_t *out) {
    pexlua_getfield(L, idx, k);
    int t = pexlua_type(L, -1);
    int ok = 0;
    if (t == PEXLUA_TNUMBER) {
        *out = pexlua_checkint(L, -1);
        ok = 1;
    } else if (t == PEXLUA_TBOOLEAN) {
        *out = pexlua_toboolean(L, -1) ? 1 : 0;
        ok = 1;
    }
    pexlua_settop(L, idx);
    return ok;
}

/* um.control(target, cmd [, params_json_or_table_or_num]) -> true | nil, err */
static int l_um_control(lua_State *L) {
    um_meter_t *m = lua_find_meter(L, 1);
    if (!m) {
        pexlua_pushnil(L);
        pexlua_pushstr(L, "no_meter");
        return 2;
    }
    if (!m->ctrl) {
        pexlua_pushnil(L);
        pexlua_pushstr(L, "not_supported");
        return 2;
    }
    if (pexlua_type(L, 2) != PEXLUA_TSTRING) {
        pexlua_pushnil(L);
        pexlua_pushstr(L, "bad_cmd");
        return 2;
    }
    size_t clen = 0;
    const char *cmd_s = pexlua_checkstr(L, 2, &clen);
    uint32_t cmd = 0u;
    if (strcmp(cmd_s, "start") == 0)               { cmd = METER_CMD_START; }
    else if (strcmp(cmd_s, "stop") == 0)           { cmd = METER_CMD_STOP; }
    else if (strcmp(cmd_s, "rate") == 0)           { cmd = METER_CMD_SET_RATE; }
    else if (strcmp(cmd_s, "reset_counters") == 0 ||
             strcmp(cmd_s, "energy_reset") == 0)   { cmd = METER_CMD_ENERGY_RESET; }
    else if (strcmp(cmd_s, "pd") == 0)             { cmd = METER_CMD_PD_ENABLE; }
    if (cmd == 0u) {
        pexlua_pushnil(L);
        pexlua_pushstr(L, "bad_cmd");
        return 2;
    }

    int64_t arg0 = 0;
    const char *pjson = "{}";
    int pt = pexlua_type(L, 3);
    if (pt == PEXLUA_TNUMBER) {
        arg0 = pexlua_checkint(L, 3);
    } else if (pt == PEXLUA_TBOOLEAN) {
        arg0 = pexlua_toboolean(L, 3) ? 1 : 0;
    } else if (pt == PEXLUA_TSTRING) {
        size_t plen = 0;
        pjson = pexlua_checkstr(L, 3, &plen);
        int bval = 0;
        if (pex_json_int(pjson, "sps", &arg0)) { /* ok */ }
        else if (pex_json_int(pjson, "arg0", &arg0)) { /* ok */ }
        else if (pex_json_bool(pjson, "enable", &bval)) { arg0 = bval ? 1 : 0; }
        else if (pex_json_bool(pjson, "on", &bval)) { arg0 = bval ? 1 : 0; }
    } else if (pt == PEXLUA_TTABLE) {
        if (lua_tbl_int(L, 3, "sps", &arg0)) { /* ok */ }
        else if (lua_tbl_int(L, 3, "arg0", &arg0)) { /* ok */ }
        else if (lua_tbl_int(L, 3, "enable", &arg0)) { /* ok */ }
        else if (lua_tbl_int(L, 3, "on", &arg0)) { /* ok */ }
    }

    if (cmd == METER_CMD_STOP) {
        m->user_stopped = 1u;
        m->auto_start_pending = 0u;
    } else if (cmd == METER_CMD_START) {
        m->user_stopped = 0u;
        m->auto_start_pending = 0u;
    }

    char out[128];
    out[0] = '\0';
    int rc = m->ctrl(m->ctrl_ctx, m->dev_id, cmd, (uint32_t)arg0, pjson, out, sizeof(out));
    if (rc < 0) {
        pexlua_pushnil(L);
        pexlua_pushstr(L, out[0] ? out : "ctrl_failed");
        return 2;
    }
    pexlua_pushbool(L, 1);
    return 1;
}

static PEX_PTR_TABLE pexlua_reg_t s_lua_regs[] = {
    { "meters",  l_um_meters  },
    { "get",     l_um_get     },
    { "latest",  l_um_latest  },
    { "samples", l_um_samples },
    { "control", l_um_control },
};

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
    s_um.qjob_next.valid = 0u;
    if (s_um.qbuf) {
        pexfs_psram_free_cb(s_um.qbuf);
        s_um.qbuf = NULL;
    }
    meter_log_finalize_all(&s_um.logger);
    meter_log_flush_all(&s_um.logger);
    meter_log_deinit(&s_um.logger);
    um_dev_ui_unregister_all();
    if (s_um.hub_ui_id[0]) {
        if (pex_has(PEX_GROUP_UI) >= 0x00010000u && pex_avail(pex_ui_unregister)) {
            (void)pex_ui_unregister(s_um.hub_ui_id);
        }
        s_um.hub_ui_id[0] = '\0';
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
        pex_bus_op("usb_meter.log_rename",   op_log_rename,   NULL);
        pex_bus_op("usb_meter.log_delete",   op_log_delete,   NULL);
        pex_bus_op("usb_meter.dfu_status",   op_dfu_status,   NULL);
        if (pex_avail(pex_bus_declare_events)) {
            static const pex_ev_desc_t k_evs[] = {
                { "usb_meter.readout", PEX_EV_HIGH,  0u },
                { "usb_meter.adc",     PEX_EV_BURST, 0u },
                { "usb_meter.pd",      PEX_EV_BURST, 0u },
                { "usb_meter.roster",  PEX_EV_STATE, 0u },
                { "usb_meter.warn",    PEX_EV_STATE, 0u },
            };
            (void)pex_bus_declare_events(k_evs, (uint32_t)(sizeof(k_evs) / sizeof(k_evs[0])));
        }
        return PEX_OK;

    case PEX_LUA_OPEN:
        if (!pex_avail(pexlua_newtable) || !pex_avail(pexlua_register)) {
            return PEX_ENOTSUP;
        }
        pexlua_newtable(arg, 0, (int)(sizeof(s_lua_regs) / sizeof(s_lua_regs[0])));
        pexlua_register(arg, s_lua_regs,
                        (uint32_t)(sizeof(s_lua_regs) / sizeof(s_lua_regs[0])));
        return 1;

    case PEX_APP_RUN:
        manifest_load_defaults();
        manifest_try_load_file("lfs:/cfg/usb_drivers.json");
        manifest_try_load_file("lfs:/pex/usb_drivers.json");
        meter_log_init(&s_um.logger, &s_pex_fs_ops);
        cfg_load_file();
        s_um.running = 1u;

        if (pex_has(PEX_GROUP_UI) >= 0x00010000u && pex_avail(pex_ui_register)) {
            const char *hub_id    = UM_UI_ID;
            const char *hub_title = UM_UI_TITLE;
            const char *hub_entry = UM_UI_ENTRY;
            if (um_ui_file_exists(UM_UI_ADV_ENTRY)) {
                hub_id    = UM_UI_ADV_ID;
                hub_title = UM_UI_ADV_TITLE;
                hub_entry = UM_UI_ADV_ENTRY;
            }
            if (pex_ui_register(hub_id, hub_title, hub_entry) == PEX_OK) {
                cpy_str(s_um.hub_ui_id, sizeof(s_um.hub_ui_id), hub_id);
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

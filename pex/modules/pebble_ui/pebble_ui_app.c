/*
 * BTGW Dynamic Pebble UI Protocol (PUI v1) PEX Module (pebble_ui)
 *
 * - Registers the dedicated 128-bit BTGW-PUI GATT Service:
 *     Service:      b7600001-5055-4900-8000-00805f9b34fb
 *     PUI_TO_GW:    b7600002-5055-4900-8000-00805f9b34fb (Write / Write-No-Rsp)
 *     PUI_TO_WATCH: b7600003-5055-4900-8000-00805f9b34fb (Indicate / Notify)
 *     PUI_CAPS:     b7600004-5055-4900-8000-00805f9b34fb (Read)
 *   Matching OrlovSA/PebbleOS wristla/ble-central's native ble_central_channel_open()
 *   wire framing (uint16_be length + 1..1024 B payload).
 * - Exposes pui.* bus ops over /ws, BLE NUS, Serial, and sibling pex_bus_call() so
 *   any PEX module or Lua script can mount into the Pebble Root Tree "/", register
 *   screens, relocatable Main-Page widgets, 24x24 icons, and stream live patches.
 * - Integrates real USB meter live telemetry, RAM raw history, multi-hour SD card
 *   MROL rollups, and archived SD capture browsing via sibling usb_meter.* ops and
 *   non-blocking read-only pex_fs_* I/O.
 * - Registers the standardized PEX UI web app at js/pexui/pebble_ui/index.js.
 */
#include "pex.h"
#include "pui_chan.h"
#include "pui_core.h"
#include "pui_meter.h"

#define snprintf pex_snprintf

PEX_META_STR("description", "Generic Dynamic Pebble UI Server & Dual-Role BLE Channel (PUI v1)");

PEX_WEAK_IMPORT(pex_bus_declare_events);
PEX_WEAK_IMPORT(pex_bus_has_subs);
PEX_WEAK_IMPORT(pex_bus_call);
PEX_WEAK_IMPORT(pex_psram_info);
PEX_WEAK_IMPORT(pex_psram_alloc);
PEX_WEAK_IMPORT(pex_psram_free);
PEX_WEAK_IMPORT(pex_ui_register);
PEX_WEAK_IMPORT(pex_ui_unregister);
PEX_WEAK_IMPORT(pex_bt_listen);
PEX_WEAK_IMPORT(pex_bt_unlisten);
PEX_WEAK_IMPORT(pex_bt_role);
PEX_WEAK_IMPORT(pex_bt_periph_state);
PEX_WEAK_IMPORT(pex_bt_mtu);
PEX_WEAK_IMPORT(pex_gatt_begin);
PEX_WEAK_IMPORT(pex_gatt_service);
PEX_WEAK_IMPORT(pex_gatt_characteristic);
PEX_WEAK_IMPORT(pex_gatt_commit);
PEX_WEAK_IMPORT(pex_gatt_on_read);
PEX_WEAK_IMPORT(pex_gatt_indicate);
PEX_WEAK_IMPORT(pex_gatt_notify);
PEX_WEAK_IMPORT(pex_gatt_subs);
PEX_WEAK_IMPORT(pex_gatt_advertise_service);
PEX_WEAK_IMPORT(pex_gatt_reset);
PEX_WEAK_IMPORT(pex_fs_open);
PEX_WEAK_IMPORT(pex_fs_read);
PEX_WEAK_IMPORT(pex_fs_write);
PEX_WEAK_IMPORT(pex_fs_seek);
PEX_WEAK_IMPORT(pex_fs_size);
PEX_WEAK_IMPORT(pex_fs_close);

#define PUI_MAX_SESS_ROWS  24u
#define PUI_SESS_PAGE_CAP  6u   /* <= 6 archived rows/page (+ Live + More <= 8 rows < 740 B schema) */
#define PUI_SESS_MAX_PAGES 4u

typedef struct {
    bool               attached;
    pui_meter_status_t live_st;
    char               live_serial[32];
    char               live_sid[32];
    pui_meter_chmap_t  chmap;
    bool               viewing_archive;
    pui_meter_sess_t   active_sess;
    pui_meter_sess_t   arch_sessions[PUI_MAX_SESS_ROWS];
    uint8_t            n_arch_sessions;
    uint32_t           arch_last_mv[5];
    bool               arch_have_last;
    bool               sess_scan_retry;
    uint32_t           sd_gen;
} pui_meter_slot_ws_t;

/* Core + BLE framing slab allocated as one block (PSRAM full mode or compact heap mode). */
typedef struct {
    pui_core_t core;
    char       tx_frame[PUI_CHAN_MAX_MSG + 1u];
    char       rx_reply[PUI_CHAN_MAX_MSG + 1u];
} pui_app_core_t;

/* Lazily allocated USB meter + SD MROL workspace (PSRAM when available, 0 B without meters) */
typedef struct {
    char               rpc_buf[8192];
    uint8_t            sd_buf[4096];

    /* Backfill / archive tail staging (up to 1024 samples x 5 channels, full-precision raw: mV/mA/10mW) */
    uint16_t           bf_ch[PUI_DEMO_CHANS][PUI_DEMO_HIST_MAX];
    uint16_t           bf_count;

    /* On-demand multi-hour SD window accumulator (up to 80 pts x 5 channels, engineering sums) */
    uint8_t            win_ch[PUI_DEMO_CHANS][80];
    uint64_t           win_sum[PUI_DEMO_CHANS][80];
    uint16_t           win_cnt[80];

    /* Scratch buffers for RPC parsing & session sorting (PSRAM, keeps PEX stack tiny) */
    pui_meter_sess_t   sessions[PUI_METER_MAX_SESS];
    pui_meter_sess_t   sort_tmp[PUI_METER_MAX_SESS];
    pui_meter_sess_t   prev_arch[PUI_MAX_SESS_ROWS];
    uint32_t           prev_dur_s[PUI_MAX_SESS_ROWS];
    uint8_t            prev_probed[PUI_MAX_SESS_ROWS];
    pui_sess_row_t     menu_rows[10u];
    pui_meter_status_t poll_st[PUI_MAX_METERS];
    char               log_dir[48];

    /* Cached async-probed closed SD session durations (seconds) */
    uint32_t           sess_dur_s[PUI_MAX_METERS][PUI_MAX_SESS_ROWS];
    uint8_t            sess_probed[PUI_MAX_METERS][PUI_MAX_SESS_ROWS];

    /* Per-meter independent slots (up to PUI_MAX_METERS = 4) */
    pui_meter_slot_ws_t slots[PUI_MAX_METERS];
} pui_meter_ws_t;

typedef enum {
    SD_JOB_NONE = 0,
    SD_JOB_BACKFILL_LIVE,
    SD_JOB_LOAD_ARCHIVE,
    SD_JOB_FETCH_WINDOW,
    SD_JOB_PROBE_SESS,
} sd_job_kind_t;

typedef enum {
    SD_ST_IDLE = 0,
    SD_ST_OPEN,
    SD_ST_HDR,
    SD_ST_SEEK,
    SD_ST_READ,
} sd_io_state_t;

typedef struct {
    uint8_t        slot;
    sd_job_kind_t  kind;
    sd_io_state_t  state;
    int            fd;
    char           path[128];
    uint32_t       file_size;
    pui_mrol_hdr_t hdr;
    uint32_t       total_recs;
    uint32_t       rec_lo;
    uint32_t       rec_hi;
    uint32_t       rec_cur;
    uint32_t       req_end_age_s;
    uint16_t       req_stride_s;
    uint8_t        req_n_pts;
    uint8_t        req_mask;
    uint32_t       bucket_s;
    uint8_t        win_n_out;
    uint8_t        probe_idx;
    uint32_t       probe_dur_s;
    char           probe_sid[32];
    uint32_t       gen;
    int            in_step;
    int            has_sync_rc;
    int            sync_rc;
} sd_reader_t;

typedef struct {
    bool          valid;
    sd_job_kind_t kind;
    uint32_t      end_age_s;
    uint16_t      stride_s;
    uint8_t       n_pts;
    uint8_t       mask;
} sd_pending_t;

static pui_app_core_t *s_slab;
static pui_core_t     *s_core;
static pui_core_bufs_t s_core_bufs;
static int             s_core_psram;
static int             s_compact;
static pui_meter_ws_t *s_mws;
static int             s_mws_psram;
static pui_chan_t      s_chan;
static sd_reader_t     s_sd;
static sd_pending_t    s_sd_pending[PUI_MAX_METERS];

static int      s_running;
static int      s_listen_id;
static int      s_ble_reg;
static int      s_chr_rx   = -1;
static int      s_chr_tx   = -1;
static int      s_chr_caps = -1;
static uint8_t  s_peer_addr[6];
static int      s_have_peer;
static int      s_sub_mode;
static int      s_tx_retry_armed;
static uint32_t s_tx_inflight_ms;

static PEX_PTR_TABLE pex_ev_desc_t K_PUI_EVENTS[] = {
    { "pui.patch",   PEX_EV_HIGH,  0u },
    { "pui.tree",    PEX_EV_STATE, 0u },
    { "pui.replace", PEX_EV_STATE, 0u },
    { "pui.modal",   PEX_EV_STATE, 0u },
    { "pui.toast",   PEX_EV_STATE, 0u },
    { "pui.vibe",    PEX_EV_STATE, 0u },
    { "pui.status",  PEX_EV_STATE, 0u },
};

static const char K_PUI_OPS[][16] = {
    /* Top 11 core ops ordered first so all sibling drivers fit even on BUS_OPS=32 firmware */
    "pui.status",
    "pui.mount",
    "pui.unmount",
    "pui.screen",
    "pui.widget",
    "pui.home",
    "pui.open",
    "pui.act",
    "pui.home_set",
    "pui.widgets",
    "pui.toast",
    /* Extended ops (registered when BUS_OPS >= 40, e.g. BUS_OPS=64) */
    "pui.replace",
    "pui.icons",
    "pui.icon",
    "pui.close",
    "pui.patch",
    "pui.vibe",
};

static void fmt_mac(const uint8_t a[6], char out[20]) {
    snprintf(out, 20u, "%02X:%02X:%02X:%02X:%02X:%02X",
             a[0], a[1], a[2], a[3], a[4], a[5]);
}

static size_t align8(size_t n) {
    return (n + 7u) & ~(size_t)7u;
}

static size_t calc_core_slab(uint8_t max_s, uint8_t max_w, uint8_t max_m,
                             size_t *off_s, size_t *off_w, size_t *off_m) {
    size_t o_s = align8(sizeof(pui_app_core_t));
    size_t o_w = align8(o_s + (size_t)max_s * sizeof(pui_screen_t));
    size_t o_m = align8(o_w + (size_t)max_w * sizeof(pui_widget_t));
    size_t tot = align8(o_m + (size_t)max_m * sizeof(pui_meter_slot_t));
    if (off_s) *off_s = o_s;
    if (off_w) *off_w = o_w;
    if (off_m) *off_m = o_m;
    return tot;
}

static void *alloc_psram_only(size_t sz) {
    if (pex_has(PEX_GROUP_PSRAM) >= 0x00010000u &&
        pex_avail(pex_psram_info) && pex_avail(pex_psram_alloc)) {
        pex_psram_info_t pi;
        if (pex_psram_info(&pi) == PEX_OK && pi.present && pi.largest_free >= sz) {
            return pex_psram_alloc(sz);
        }
    }
    return NULL;
}

static void *alloc_prefer_psram(size_t sz, int *in_psram_out) {
    *in_psram_out = 0;
    void *p = alloc_psram_only(sz);
    if (p) {
        *in_psram_out = 1;
        return p;
    }
    return pex_alloc_long(sz);
}

static void free_prefer_psram(void *p, int in_psram) {
    if (!p) return;
    if (in_psram && pex_avail(pex_psram_free)) pex_psram_free(p);
    else pex_free(p);
}

static bool ensure_mws(void) {
    if (s_mws) return true;
    if (!s_core || !s_core->meters || s_core->max_meters == 0u) return false;
    s_mws = (pui_meter_ws_t *)alloc_prefer_psram(sizeof(*s_mws), &s_mws_psram);
    if (!s_mws) return false;
    memset(s_mws, 0, sizeof(*s_mws));
    snprintf(s_mws->log_dir, sizeof s_mws->log_dir, "sd:/meter_logs");
    return true;
}

static void *pui_psram_alloc_cb(size_t sz, void *ctx) {
    (void)ctx;
    return alloc_psram_only(sz);
}

static void pui_psram_free_cb(void *p, void *ctx) {
    (void)ctx;
    if (p && pex_avail(pex_psram_free)) pex_psram_free(p);
}

static void *pui_heap_alloc_cb(size_t sz, void *ctx) {
    (void)ctx;
    return pex_alloc_long(sz);
}

static void pui_heap_free_cb(void *p, void *ctx) {
    (void)ctx;
    if (p) pex_free(p);
}

static int alloc_state(void) {
    if (s_slab) return PEX_OK;

    uint8_t max_s = PUI_MAX_SCREENS;
    uint8_t max_w = PUI_MAX_WIDGETS;
    uint8_t max_m = PUI_MAX_METERS;
    size_t off_s = 0u, off_w = 0u, off_m = 0u;
    size_t full_sz = calc_core_slab(max_s, max_w, max_m, &off_s, &off_w, &off_m);

    uint8_t *raw = (uint8_t *)alloc_psram_only(full_sz);
    if (raw) {
        s_core_psram = 1;
        s_compact = 0;
    } else {
        /* PSRAM absent (or insufficient for full mode): compact low-RAM mode */
        max_s = PUI_COMPACT_SCREENS;
        max_w = PUI_COMPACT_WIDGETS;
        max_m = PUI_COMPACT_METERS;
        size_t compact_sz = calc_core_slab(max_s, max_w, max_m, &off_s, &off_w, &off_m);
        raw = (uint8_t *)pex_alloc_long(compact_sz);
        if (!raw) return PEX_ENOMEM;
        s_core_psram = 0;
        s_compact = 1;
    }

    s_slab = (pui_app_core_t *)raw;
    s_core = &s_slab->core;
    memset(&s_core_bufs, 0, sizeof s_core_bufs);
    s_core_bufs.screens     = (max_s > 0u) ? (pui_screen_t *)(raw + off_s) : NULL;
    s_core_bufs.max_screens = max_s;
    s_core_bufs.widgets     = (max_w > 0u) ? (pui_widget_t *)(raw + off_w) : NULL;
    s_core_bufs.max_widgets = max_w;
    s_core_bufs.meters      = (max_m > 0u) ? (pui_meter_slot_t *)(raw + off_m) : NULL;
    s_core_bufs.max_meters  = max_m;
    s_core_bufs.alloc_fn    = s_core_psram ? pui_psram_alloc_cb : pui_heap_alloc_cb;
    s_core_bufs.free_fn     = s_core_psram ? pui_psram_free_cb  : pui_heap_free_cb;
    s_core_bufs.alloc_ctx   = NULL;
    return PEX_OK;
}

static void sd_abort(void);

static void free_state(void) {
    sd_abort();
    if (s_core) {
        pui_core_deinit(s_core);
    }
    free_prefer_psram(s_mws, s_mws_psram);
    s_mws = NULL;
    s_mws_psram = 0;
    free_prefer_psram(s_slab, s_core_psram);
    s_slab = NULL;
    s_core = NULL;
    memset(&s_core_bufs, 0, sizeof s_core_bufs);
    s_core_psram = 0;
    s_compact = 0;
}

/* ---- Formatting helpers for sessions menu & labels ---- */

static void fmt_bytes_short(uint32_t bytes, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    if (bytes >= 1048576u) {
        uint32_t tenths = (uint32_t)(((uint64_t)bytes * 10ull + 524288ull) / 1048576ull);
        if (tenths >= 1000u) {
            snprintf(out, cap, "%luMB", (unsigned long)(tenths / 10u));
        } else {
            snprintf(out, cap, "%lu.%luMB", (unsigned long)(tenths / 10u),
                     (unsigned long)(tenths % 10u));
        }
    } else if (bytes >= 1024u) {
        uint32_t kb = (bytes + 512u) / 1024u;
        snprintf(out, cap, "%luKB", (unsigned long)kb);
    } else if (bytes > 0u) {
        snprintf(out, cap, "%luB", (unsigned long)bytes);
    } else {
        out[0] = '\0';
    }
}

static void fmt_sess_sub(const pui_meter_sess_t *se, uint32_t dur_s, char *out, size_t cap) {
    if (!out || cap == 0u) return;
    char bstr[12] = {0};
    uint32_t total_b = se ? (se->mlog_bytes + se->rollup_bytes) : 0u;
    fmt_bytes_short(total_b, bstr, sizeof bstr);

    if (dur_s > 0u) {
        char dstr[20];
        pui_core_fmt_elapsed_dhms(dur_s, dstr, sizeof dstr);
        if (bstr[0]) {
            snprintf(out, cap, "%s \xC2\xB7 %s", dstr, bstr);
        } else if (se && se->samples >= 1000u) {
            snprintf(out, cap, "%s \xC2\xB7 %luk", dstr, (unsigned long)(se->samples / 1000u));
        } else if (se && se->samples > 0u) {
            snprintf(out, cap, "%s \xC2\xB7 %lu", dstr, (unsigned long)se->samples);
        } else {
            snprintf(out, cap, "%s \xC2\xB7 SD", dstr);
        }
    } else if (bstr[0]) {
        snprintf(out, cap, "%s \xC2\xB7 SD", bstr);
    } else if (se && se->samples >= 1000u) {
        snprintf(out, cap, "%luk pts \xC2\xB7 SD", (unsigned long)(se->samples / 1000u));
    } else {
        snprintf(out, cap, "SD capture");
    }
}

static void fmt_short_sid(const char *sid, char *out, size_t cap) {
    if (!sid || !sid[0]) { snprintf(out, cap, "capture"); return; }
    /* Format YYYYMMDD_HHMMSS -> MM-DD HH:MM if standard UTC session ID */
    size_t len = strlen(sid);
    if (len >= 13u && sid[8] == '_') {
        snprintf(out, cap, "%c%c-%c%c %c%c:%c%c",
                 sid[4], sid[5], sid[6], sid[7], sid[9], sid[10], sid[11], sid[12]);
    } else {
        snprintf(out, cap, "%.14s", sid);
    }
}

static uint32_t sess_span_s(const pui_meter_sess_t *se) {
    return pui_meter_est_dur_s(se);
}

/* ---- Async Read-Only SD MROL Reader (Backfill + Archive Load + Multi-Hour Windows) ---- */

static bool fs_async_ready(void) {
    return pex_avail(pex_fs_open) && pex_avail(pex_fs_read) &&
           pex_avail(pex_fs_seek) && pex_avail(pex_fs_size) &&
           pex_avail(pex_fs_close);
}

static void sd_build_path(const char *serial, const char *sid, const char *ext,
                          char *out, size_t cap) {
    char safe_ser[32];
    pui_meter_sanitize_id(serial, safe_ser, sizeof safe_ser);
    const char *dir = (s_mws && s_mws->log_dir[0]) ? s_mws->log_dir : "sd:/meter_logs";
    snprintf(out, cap, "%s/%s/%s%s", dir, safe_ser, sid, ext);
}

static void sd_io_cb(void *arg, int rc);
static bool sd_launch_job(uint8_t slot, sd_job_kind_t kind, uint32_t end_age_s, uint16_t stride_s,
                          uint8_t n_pts, uint8_t mask);
static void sd_kick_probe_next(void);
static void populate_sessions_menu_slot(pui_core_t *st, uint8_t slot, bool fetch_rpc);
static void on_core_emit(const char *topic, const char *json, void *ctx);

static void sd_issue(int rc) {
    if (rc == PEX_EPENDING) return;
    if (s_sd.in_step) {
        s_sd.has_sync_rc = 1;
        s_sd.sync_rc = rc;
    } else {
        sd_io_cb(NULL, rc);
    }
}

static void sd_start_read_chunk(void) {
    uint32_t rsz = s_sd.hdr.rec_size;
    uint32_t rem = (s_sd.rec_hi > s_sd.rec_cur) ? (s_sd.rec_hi - s_sd.rec_cur) : 0u;
    uint32_t max_r = (uint32_t)(sizeof(s_mws->sd_buf) / rsz);
    if (max_r == 0u) max_r = 1u;
    uint32_t want = (rem < max_r) ? rem : max_r;
    s_sd.state = SD_ST_READ;
    sd_issue(pex_fs_read(s_sd.fd, s_mws->sd_buf, (size_t)want * rsz, sd_io_cb, NULL));
}

static void sd_kick_probe_next(void) {
    if (!s_running || !s_mws || s_sd.kind != SD_JOB_NONE || !fs_async_ready()) return;
    for (uint8_t k = 0; k < PUI_MAX_METERS; k++) {
        pui_meter_slot_ws_t *sw = &s_mws->slots[k];
        if (!sw->attached) continue;
        for (uint8_t i = 0; i < sw->n_arch_sessions && i < PUI_MAX_SESS_ROWS; i++) {
            if (s_mws->sess_probed[k][i] != 0u) continue;
            const pui_meter_sess_t *se = &sw->arch_sessions[i];
            if (!se->serial[0] || !se->session_id[0]) {
                s_mws->sess_probed[k][i] = 2u;
                continue;
            }
            const char *ext = NULL;
            uint32_t bucket_s = 1u;
            if (!pui_meter_pick_tier(1u, se->tiers_mask, &ext, &bucket_s) || !ext) {
                s_mws->sess_probed[k][i] = 2u;
                continue;
            }
            memset(&s_sd, 0, sizeof s_sd);
            s_sd.slot = k;
            s_sd.fd = -1;
            s_sd.kind = SD_JOB_PROBE_SESS;
            s_sd.state = SD_ST_OPEN;
            s_sd.bucket_s = bucket_s;
            s_sd.probe_idx = i;
            snprintf(s_sd.probe_sid, sizeof s_sd.probe_sid, "%s", se->session_id);
            sd_build_path(se->serial, se->session_id, ext, s_sd.path, sizeof s_sd.path);
            sd_issue(pex_fs_open(s_sd.path, PEX_FS_READ, sd_io_cb, NULL));
            return;
        }
    }
}

static void sd_kick_next_pending(uint8_t start_after) {
    if (!s_running || s_sd.kind != SD_JOB_NONE) return;
    for (uint8_t i = 0; i < PUI_MAX_METERS; i++) {
        uint8_t k = (uint8_t)((start_after + 1u + i) % PUI_MAX_METERS);
        if (s_sd_pending[k].valid) {
            sd_pending_t next = s_sd_pending[k];
            s_sd_pending[k].valid = false;
            if (sd_launch_job(k, next.kind, next.end_age_s, next.stride_s, next.n_pts, next.mask)) {
                return;
            }
        }
    }
    sd_kick_probe_next();
}

static void sd_finish(bool ok) {
    if (s_sd.fd >= 0 && pex_avail(pex_fs_close)) {
        (void)pex_fs_close(s_sd.fd);
    }
    s_sd.fd = -1;

    uint8_t slot = s_sd.slot;
    sd_job_kind_t kind = s_sd.kind;
    uint32_t gen = s_sd.gen;
    uint32_t total_recs = s_sd.total_recs;
    uint32_t bucket_s = s_sd.bucket_s ? s_sd.bucket_s : 1u;
    uint32_t end_age = s_sd.req_end_age_s;
    uint16_t stride = s_sd.req_stride_s;
    uint8_t  mask = s_sd.req_mask;
    uint8_t  n_out = s_sd.win_n_out;
    uint8_t  probe_idx = s_sd.probe_idx;
    uint32_t probe_dur_s = s_sd.probe_dur_s;
    char     probe_sid[32];
    memcpy(probe_sid, s_sd.probe_sid, sizeof probe_sid);

    s_sd.kind = SD_JOB_NONE;
    s_sd.state = SD_ST_IDLE;

    if (kind == SD_JOB_PROBE_SESS) {
        if (s_core && s_mws && slot < PUI_MAX_METERS && probe_idx < PUI_MAX_SESS_ROWS) {
            pui_meter_slot_ws_t *sw = &s_mws->slots[slot];
            if (probe_idx < sw->n_arch_sessions &&
                strcmp(sw->arch_sessions[probe_idx].session_id, probe_sid) == 0) {
                if (ok && probe_dur_s > 0u) {
                    s_mws->sess_dur_s[slot][probe_idx] = probe_dur_s;
                    s_mws->sess_probed[slot][probe_idx] = 1u;
                    populate_sessions_menu_slot(s_core, slot, false);
                    uint8_t p_page = (uint8_t)(probe_idx / PUI_SESS_PAGE_CAP);
                    uint8_t p_row  = (p_page == 0u) ? (uint8_t)(1u + probe_idx)
                                                    : (uint8_t)(probe_idx % PUI_SESS_PAGE_CAP);
                    char spath[40];
                    if (p_page == 0u) {
                        snprintf(spath, sizeof spath, "/meter/m_%u/sessions", (unsigned)slot);
                    } else {
                        snprintf(spath, sizeof spath, "/meter/m_%u/sessions/p%u",
                                 (unsigned)slot, (unsigned)p_page);
                    }
                    if (strcmp(s_core->active_path, spath) == 0) {
                        const pui_meter_sess_t *se = &sw->arch_sessions[probe_idx];
                        char sub[28], patch[128];
                        fmt_sess_sub(se, probe_dur_s, sub, sizeof sub);
                        bool is_sel = sw->viewing_archive &&
                                      strcmp(sw->active_sess.session_id, se->session_id) == 0;
                        snprintf(patch, sizeof patch,
                                 "{\"p\":\"%s\",\"r\":[[%u,\"%s\",\"%s\",%u]]}",
                                 spath, (unsigned)p_row, sub,
                                 is_sel ? "ON" : "SD", (unsigned)(is_sel ? 204u : 207u));
                        s_core->patches_sent++;
                        on_core_emit("pui.patch", patch, NULL);
                    }
                } else {
                    s_mws->sess_probed[slot][probe_idx] = 2u;
                }
            }
        }
        sd_kick_next_pending(slot);
        return;
    }

    if (ok && s_core && s_core->meters && s_mws && slot < s_core->max_meters &&
        gen == s_mws->slots[slot].sd_gen) {
        pui_meter_slot_ws_t *sw = &s_mws->slots[slot];
        if (kind == SD_JOB_BACKFILL_LIVE && !sw->viewing_archive && s_mws->bf_count > 0u) {
            pui_core_prepend_meter_hist_raw_slot(s_core, slot,
                s_mws->bf_ch[0], s_mws->bf_ch[1], s_mws->bf_ch[2],
                s_mws->bf_ch[3], s_mws->bf_ch[4], s_mws->bf_count);
            char gpath[32];
            snprintf(gpath, sizeof gpath, "/meter/m_%u", (unsigned)slot);
            if (strcmp(s_core->active_path, gpath) == 0) {
                pui_core_refresh_graph_slot(s_core, slot, true);
            }
        } else if (kind == SD_JOB_LOAD_ARCHIVE && sw->viewing_archive) {
            pui_core_reset_meter_hist_slot(s_core, slot);
            if (s_mws->bf_count > 0u) {
                pui_core_prepend_meter_hist_raw_slot(s_core, slot,
                    s_mws->bf_ch[0], s_mws->bf_ch[1], s_mws->bf_ch[2],
                    s_mws->bf_ch[3], s_mws->bf_ch[4], s_mws->bf_count);
            }
            if (sw->arch_have_last) {
                pui_core_feed_meter_slot(s_core, slot,
                    sw->arch_last_mv[0], sw->arch_last_mv[1],
                    sw->arch_last_mv[2], sw->arch_last_mv[3],
                    sw->arch_last_mv[4]);
            }
            if (s_core->meters[slot].total_hist_s == 0u && total_recs > 0u) {
                s_core->meters[slot].total_hist_s = total_recs * bucket_s;
            }
            pui_core_refresh_graph_slot(s_core, slot, true);
        } else if (kind == SD_JOB_FETCH_WINDOW && n_out > 0u) {
            uint8_t last_q[PUI_DEMO_CHANS] = {0, 0, 0, 0, 0};
            bool have_any = false;
            for (uint8_t pt = 0; pt < n_out; pt++) {
                if (s_mws->win_cnt[pt] > 0u) {
                    for (uint8_t ch = 0; ch < PUI_DEMO_CHANS; ch++) {
                        uint32_t avg = (uint32_t)(s_mws->win_sum[ch][pt] / (uint64_t)s_mws->win_cnt[pt]);
                        uint8_t q = pui_core_quant_meter_slot_raw(&s_core->meters[slot], ch, avg);
                        s_mws->win_ch[ch][pt] = q;
                        last_q[ch] = q;
                    }
                    have_any = true;
                } else {
                    for (uint8_t ch = 0; ch < PUI_DEMO_CHANS; ch++) {
                        s_mws->win_ch[ch][pt] = last_q[ch];
                    }
                }
            }
            if (have_any) {
                pui_core_deliver_hist_window_slot(s_core, slot, end_age, stride, mask, n_out,
                    s_mws->win_ch[0], s_mws->win_ch[1], s_mws->win_ch[2],
                    s_mws->win_ch[3], s_mws->win_ch[4]);
            }
        }
    }

    /* Immediately start any queued pending SD request across slots (or next probe) */
    sd_kick_next_pending(slot);
}

static void sd_step_once(int rc) {
    if (!s_running || !s_mws || s_sd.kind == SD_JOB_NONE || s_sd.slot >= PUI_MAX_METERS) {
        sd_finish(false);
        return;
    }
    pui_meter_slot_ws_t *sw = &s_mws->slots[s_sd.slot];

    switch (s_sd.state) {
    case SD_ST_OPEN:
        if (rc < 0) { sd_finish(false); return; }
        s_sd.fd = rc;
        {
            int32_t fsz = pex_fs_size(s_sd.fd);
            if (fsz < (int32_t)PUI_MROL_HDR_SIZE) { sd_finish(false); return; }
            s_sd.file_size = (uint32_t)fsz;
        }
        s_sd.state = SD_ST_HDR;
        sd_issue(pex_fs_read(s_sd.fd, s_mws->sd_buf, PUI_MROL_HDR_SIZE, sd_io_cb, NULL));
        return;

    case SD_ST_HDR:
        if (rc < (int)PUI_MROL_HDR_SIZE ||
            !pui_meter_parse_mrol_hdr(s_mws->sd_buf, &s_sd.hdr)) {
            sd_finish(false);
            return;
        }
        if (s_sd.kind == SD_JOB_PROBE_SESS) {
            s_sd.probe_dur_s = pui_meter_calc_mrol_dur_s(&s_sd.hdr, s_sd.file_size);
            sd_finish(s_sd.probe_dur_s > 0u);
            return;
        }
        s_sd.total_recs = (s_sd.file_size - (uint32_t)s_sd.hdr.hdr_size) / (uint32_t)s_sd.hdr.rec_size;
        if (s_sd.total_recs == 0u) { sd_finish(false); return; }
        {
            uint32_t bs = s_sd.hdr.bucket_us / 1000000u;
            if (bs == 0u) bs = 1u;
            s_sd.bucket_s = bs;
        }
        if (s_sd.kind == SD_JOB_LOAD_ARCHIVE && sw->viewing_archive &&
            s_core && s_core->meters && s_sd.slot < s_core->max_meters) {
            uint32_t dur_s = pui_meter_calc_mrol_dur_s(&s_sd.hdr, s_sd.file_size);
            if (dur_s > 0u) {
                for (uint8_t i = 0; i < sw->n_arch_sessions && i < PUI_MAX_SESS_ROWS; i++) {
                    if (strcmp(sw->arch_sessions[i].session_id, sw->active_sess.session_id) == 0) {
                        s_mws->sess_dur_s[s_sd.slot][i] = dur_s;
                        s_mws->sess_probed[s_sd.slot][i] = 1u;
                        break;
                    }
                }
                if (s_core->meters[s_sd.slot].total_hist_s == 0u) {
                    char short_id[16], hdr_lbl[28];
                    fmt_short_sid(sw->active_sess.session_id, short_id, sizeof short_id);
                    snprintf(hdr_lbl, sizeof hdr_lbl, "ARCHIVE %s", short_id);
                    pui_core_set_archive_mode_slot(s_core, s_sd.slot, true, hdr_lbl, dur_s);
                }
            }
        }

        if (s_sd.kind == SD_JOB_BACKFILL_LIVE || s_sd.kind == SD_JOB_LOAD_ARCHIVE) {
            s_sd.rec_hi = s_sd.total_recs;
            s_sd.rec_lo = (s_sd.total_recs > PUI_DEMO_HIST_MAX)
                        ? (s_sd.total_recs - PUI_DEMO_HIST_MAX) : 0u;
            s_mws->bf_count = 0u;
            sw->arch_have_last = false;
        } else {
            uint32_t bs = s_sd.bucket_s;
            uint32_t end_recs = s_sd.req_end_age_s / bs;
            s_sd.rec_hi = (s_sd.total_recs > end_recs) ? (s_sd.total_recs - end_recs) : 1u;
            uint32_t span_s = (uint32_t)s_sd.req_n_pts * (uint32_t)s_sd.req_stride_s;
            uint32_t span_recs = (span_s + bs - 1u) / bs;
            if (span_recs == 0u) span_recs = 1u;
            s_sd.rec_lo = (s_sd.rec_hi > span_recs) ? (s_sd.rec_hi - span_recs) : 0u;
            uint32_t avail_recs = s_sd.rec_hi - s_sd.rec_lo;
            uint32_t avail_s = avail_recs * bs;
            uint32_t n_out = (s_sd.req_stride_s > 0u)
                           ? ((avail_s + (uint32_t)s_sd.req_stride_s - 1u) / (uint32_t)s_sd.req_stride_s)
                           : avail_recs;
            if (n_out == 0u) n_out = 1u;
            if (n_out > s_sd.req_n_pts) n_out = s_sd.req_n_pts;
            if (n_out > 80u) n_out = 80u;
            s_sd.win_n_out = (uint8_t)n_out;
            memset(s_mws->win_sum, 0, sizeof s_mws->win_sum);
            memset(s_mws->win_cnt, 0, sizeof s_mws->win_cnt);
            memset(s_mws->win_ch, 0, sizeof s_mws->win_ch);
        }

        s_sd.rec_cur = s_sd.rec_lo;
        if (s_sd.rec_lo == 0u) {
            sd_start_read_chunk();
        } else {
            s_sd.state = SD_ST_SEEK;
            uint32_t off = (uint32_t)s_sd.hdr.hdr_size + s_sd.rec_lo * (uint32_t)s_sd.hdr.rec_size;
            sd_issue(pex_fs_seek(s_sd.fd, off, sd_io_cb, NULL));
        }
        return;

    case SD_ST_SEEK:
        if (rc < 0) { sd_finish(false); return; }
        sd_start_read_chunk();
        return;

    case SD_ST_READ: {
        if (rc <= 0) { sd_finish(true); return; }
        uint32_t rsz = s_sd.hdr.rec_size;
        uint32_t got_recs = (uint32_t)rc / rsz;
        const pui_meter_chmap_t *cm = (sw->chmap.n_ch > 0u) ? &sw->chmap : NULL;

        for (uint32_t i = 0; i < got_recs && s_sd.rec_cur < s_sd.rec_hi; i++) {
            const uint8_t *rp = s_mws->sd_buf + (size_t)i * rsz;
            if (s_sd.kind == SD_JOB_BACKFILL_LIVE || s_sd.kind == SD_JOB_LOAD_ARCHIVE) {
                if (s_mws->bf_count < PUI_DEMO_HIST_MAX) {
                    uint32_t mv5[5] = { 0u, 0u, 0u, 0u, 0u };
                    if (pui_meter_unpack_mrol_mv(rp, s_sd.hdr.n_channels, cm, NULL, mv5)) {
                        if (s_sd.kind == SD_JOB_LOAD_ARCHIVE) {
                            for (uint8_t ch = 0; ch < 5u; ch++) sw->arch_last_mv[ch] = mv5[ch];
                            sw->arch_have_last = true;
                        }
                    }
                    uint16_t dst = s_mws->bf_count++;
                    for (uint8_t ch = 0; ch < 4u; ch++) {
                        s_mws->bf_ch[ch][dst] = (mv5[ch] > 65535u) ? 65535u : (uint16_t)mv5[ch];
                    }
                    uint32_t p10 = mv5[4] / 10u;
                    s_mws->bf_ch[4][dst] = (p10 > 65535u) ? 65535u : (uint16_t)p10;
                }
            } else {
                uint32_t mv5[5];
                if (pui_meter_unpack_mrol_mv(rp, s_sd.hdr.n_channels, cm, NULL, mv5)) {
                    uint32_t rel = s_sd.rec_cur - s_sd.rec_lo;
                    uint32_t span = s_sd.rec_hi - s_sd.rec_lo;
                    uint32_t pt = (span > 0u)
                                ? (uint32_t)(((uint64_t)rel * (uint64_t)s_sd.win_n_out) / (uint64_t)span)
                                : 0u;
                    if (pt >= s_sd.win_n_out) pt = (uint32_t)(s_sd.win_n_out - 1u);
                    for (uint8_t ch = 0; ch < PUI_DEMO_CHANS; ch++) {
                        s_mws->win_sum[ch][pt] += (uint64_t)mv5[ch];
                    }
                    s_mws->win_cnt[pt]++;
                }
            }
            s_sd.rec_cur++;
        }

        if (s_sd.rec_cur >= s_sd.rec_hi || got_recs == 0u) {
            sd_finish(true);
            return;
        }
        if (((uint32_t)rc % rsz) != 0u) {
            s_sd.state = SD_ST_SEEK;
            uint32_t off = (uint32_t)s_sd.hdr.hdr_size + s_sd.rec_cur * rsz;
            sd_issue(pex_fs_seek(s_sd.fd, off, sd_io_cb, NULL));
            return;
        }
        sd_start_read_chunk();
        return;
    }

    default:
        sd_finish(false);
        return;
    }
}

static void sd_io_cb(void *arg, int rc) {
    (void)arg;
    if (s_sd.in_step) {
        s_sd.has_sync_rc = 1;
        s_sd.sync_rc = rc;
        return;
    }
    s_sd.in_step = 1;
    int cur = rc;
    for (;;) {
        s_sd.has_sync_rc = 0;
        sd_step_once(cur);
        if (!s_sd.has_sync_rc) break;
        cur = s_sd.sync_rc;
    }
    s_sd.in_step = 0;
}

static bool sd_launch_job(uint8_t slot, sd_job_kind_t kind, uint32_t end_age_s, uint16_t stride_s,
                          uint8_t n_pts, uint8_t mask) {
    if (!s_running || !s_mws || slot >= PUI_MAX_METERS || !fs_async_ready()) return false;
    pui_meter_slot_ws_t *sw = &s_mws->slots[slot];
    if (!sw->active_sess.serial[0] || !sw->active_sess.session_id[0]) return false;

    if (s_sd.kind != SD_JOB_NONE) {
        /* Queue/coalesce per-slot so concurrent multi-meter backfills never clobber each other */
        s_sd_pending[slot].valid = true;
        s_sd_pending[slot].kind = kind;
        s_sd_pending[slot].end_age_s = end_age_s;
        s_sd_pending[slot].stride_s = stride_s;
        s_sd_pending[slot].n_pts = n_pts;
        s_sd_pending[slot].mask = mask;
        return true;
    }

    const char *ext = ".m1s";
    uint32_t bucket_s = 1u;
    uint16_t pick_stride = (kind == SD_JOB_FETCH_WINDOW) ? stride_s : 1u;
    uint8_t tmask = sw->active_sess.tiers_mask;
    if (!pui_meter_pick_tier(pick_stride, tmask, &ext, &bucket_s)) {
        ext = ".m1s";
        bucket_s = 1u;
    }

    memset(&s_sd, 0, sizeof s_sd);
    s_sd.slot = slot;
    s_sd.fd = -1;
    s_sd.kind = kind;
    s_sd.state = SD_ST_OPEN;
    s_sd.req_end_age_s = end_age_s;
    s_sd.req_stride_s = stride_s ? stride_s : 1u;
    s_sd.req_n_pts = n_pts ? n_pts : 64u;
    s_sd.req_mask = mask;
    s_sd.bucket_s = bucket_s;
    s_sd.gen = sw->sd_gen;
    sd_build_path(sw->active_sess.serial, sw->active_sess.session_id, ext,
                  s_sd.path, sizeof s_sd.path);

    sd_issue(pex_fs_open(s_sd.path, PEX_FS_READ, sd_io_cb, NULL));
    return true;
}

static void sd_abort_slot(uint8_t slot) {
    if (slot >= PUI_MAX_METERS) return;
    if (s_mws) s_mws->slots[slot].sd_gen++;
    s_sd_pending[slot].valid = false;
    if (s_sd.kind != SD_JOB_NONE && s_sd.slot == slot) {
        if (s_sd.fd >= 0 && pex_avail(pex_fs_close)) {
            (void)pex_fs_close(s_sd.fd);
        }
        s_sd.fd = -1;
        s_sd.kind = SD_JOB_NONE;
        s_sd.state = SD_ST_IDLE;
        sd_kick_next_pending(slot);
    }
}

static void sd_abort(void) {
    for (uint8_t k = 0; k < PUI_MAX_METERS; k++) {
        if (s_mws) s_mws->slots[k].sd_gen++;
        s_sd_pending[k].valid = false;
    }
    if (s_sd.fd >= 0 && pex_avail(pex_fs_close)) {
        (void)pex_fs_close(s_sd.fd);
    }
    s_sd.fd = -1;
    s_sd.kind = SD_JOB_NONE;
    s_sd.state = SD_ST_IDLE;
}

/* ---- Live RAM raw history loader & per-slot pui_core hooks ---- */

typedef struct {
    pui_core_t *core;
    uint8_t     slot;
} ram_bucket_ctx_t;

static void on_ram_sec_bucket(uint32_t vbus_mv, uint32_t ibus_ma,
                              uint32_t cc1_mv, uint32_t cc2_mv,
                              uint32_t pwr_mw, void *ctx) {
    ram_bucket_ctx_t *rc = (ram_bucket_ctx_t *)ctx;
    pui_core_push_meter_hist_slot(rc->core, rc->slot, vbus_mv, ibus_ma, cc1_mv, cc2_mv, pwr_mw);
}

static void load_live_ram_and_sd_backfill_slot(uint8_t slot) {
    if (!s_core || !s_core->meters || !s_mws || slot >= s_core->max_meters) return;
    pui_meter_slot_ws_t *sw = &s_mws->slots[slot];
    if (!sw->attached) return;

    pui_core_reset_meter_hist_slot(s_core, slot);

    if (pex_avail(pex_bus_call) && sw->live_serial[0]) {
        char qparams[192];
        snprintf(qparams, sizeof qparams,
                 "{\"serial\":\"%s\",\"source\":\"ram\",\"tier\":\"raw\","
                 "\"fmt\":1,\"max_points\":256,\"order\":\"desc\",\"max_frame\":5500}",
                 sw->live_serial);
        int qn = pex_bus_call("usb_meter.log_query", qparams,
                              s_mws->rpc_buf, sizeof(s_mws->rpc_buf) - 1u);
        if (qn > 0) {
            s_mws->rpc_buf[qn] = '\0';
            ram_bucket_ctx_t rctx = { s_core, slot };
            (void)pui_meter_parse_ram_raw(s_mws->rpc_buf, &sw->chmap,
                                          on_ram_sec_bucket, &rctx);
        }
    }
    pui_core_refresh_graph_slot(s_core, slot, false);

    /* Kick off async SD backfill for up to 1024s behind RAM tail */
    if (sw->live_sid[0]) {
        sw->sd_gen++;
        (void)sd_launch_job(slot, SD_JOB_BACKFILL_LIVE, 0u, 1u, 64u, s_core->meters[slot].gmask);
    }
}

static int on_core_hist_req_slot(uint8_t slot, uint32_t end_age_s, uint16_t stride_s,
                                 uint8_t n_pts, uint8_t mask, void *ctx) {
    (void)ctx;
    if (!s_core || !s_core->meters || slot >= s_core->max_meters || !fs_async_ready()) return 0;
    if (!ensure_mws()) return 0;
    const pui_meter_slot_ws_t *sw = &s_mws->slots[slot];
    if (!sw->active_sess.serial[0] || !sw->active_sess.session_id[0]) return 0;
    return sd_launch_job(slot, SD_JOB_FETCH_WINDOW, end_age_s, stride_s, n_pts, mask) ? 1 : 0;
}

static bool json_has_scanning_true(const char *s) {
    static const char pat[] = "\"scanning\":true";
    if (!s) return false;
    for (const char *p = s; *p; p++) {
        size_t i = 0;
        while (pat[i] && p[i] == pat[i]) i++;
        if (!pat[i]) return true;
    }
    return false;
}

static uint64_t parse_s_unix_ts(const char *sid) {
    if (!sid || sid[0] != 's') return 0ull;
    uint64_t v = 0ull;
    const char *p = sid + 1;
    if (*p < '0' || *p > '9') return 0ull;
    while (*p >= '0' && *p <= '9') {
        v = v * 10ull + (uint64_t)(*p - '0');
        p++;
    }
    return v;
}

/* Rank sessions so substantial no-NTP boot captures (e.g. b5068_1, b2065_1)
 * are never buried behind older s<unix> captures, and s<unix> captures sort
 * numerically newest-first. Returns true if `a` should appear BEFORE `b`. */
static bool sess_comes_before(const pui_meter_sess_t *a, const pui_meter_sess_t *b) {
    if (a->t_end_us != b->t_end_us) return a->t_end_us > b->t_end_us;
    uint64_t ua = parse_s_unix_ts(a->session_id);
    uint64_t ub = parse_s_unix_ts(b->session_id);
    /* Priority buckets:
     *   2 = substantial boot capture (no NTP clock at start, >= 256 KiB)
     *   1 = wall-clock timestamped capture (s<unix_ts>_<seq>)
     *   0 = short boot capture (< 256 KiB) */
    uint8_t ga = (ua > 0ull) ? 1u : (a->mlog_bytes >= 262144u ? 2u : 0u);
    uint8_t gb = (ub > 0ull) ? 1u : (b->mlog_bytes >= 262144u ? 2u : 0u);
    if (ga != gb) return ga > gb;
    if (ga == 1u) {
        if (ua != ub) return ua > ub;
    } else {
        if (a->mlog_bytes != b->mlog_bytes) return a->mlog_bytes > b->mlog_bytes;
    }
    return strcmp(a->session_id, b->session_id) > 0;
}

static void populate_sessions_menu_slot(pui_core_t *st, uint8_t slot, bool fetch_rpc) {
    if (!st || !st->meters || slot >= st->max_meters || !ensure_mws()) return;
    pui_meter_slot_ws_t *sw = &s_mws->slots[slot];

    if (fetch_rpc && pex_avail(pex_bus_call)) {
        char req[96];
        if (sw->live_serial[0]) {
            snprintf(req, sizeof req, "{\"serial\":\"%s\"}", sw->live_serial);
        } else {
            snprintf(req, sizeof req, "{}");
        }
        int n = pex_bus_call("usb_meter.log_sessions", req,
                             s_mws->rpc_buf, sizeof(s_mws->rpc_buf) - 1u);
        if (n > 0) {
            s_mws->rpc_buf[n] = '\0';
            int cnt = pui_meter_parse_sessions(s_mws->rpc_buf,
                                               s_mws->sessions, PUI_METER_MAX_SESS);
            bool scanning = json_has_scanning_true(s_mws->rpc_buf);
            if (cnt == 0 && scanning) {
                /* SD scan still running in usb_meter: preserve cached rows and retry next tick */
                sw->sess_scan_retry = true;
            } else {
                sw->sess_scan_retry = scanning;
                /* Snapshot previously probed durations for this slot so cache survives refresh */
                uint8_t prev_n = sw->n_arch_sessions;
                if (prev_n > PUI_MAX_SESS_ROWS) prev_n = PUI_MAX_SESS_ROWS;
                for (uint8_t i = 0; i < prev_n; i++) {
                    s_mws->prev_arch[i] = sw->arch_sessions[i];
                    s_mws->prev_dur_s[i] = s_mws->sess_dur_s[slot][i];
                    s_mws->prev_probed[i] = s_mws->sess_probed[slot][i];
                }

                /* Collect non-active SD captures strictly matching THIS meter's serial */
                uint8_t nt = 0u;
                for (int i = 0; i < cnt; i++) {
                    const pui_meter_sess_t *se = &s_mws->sessions[i];
                    if (!se->on_sd || se->active) continue;
                    if (sw->live_serial[0] && strcmp(se->serial, sw->live_serial) != 0) continue;
                    if (sw->live_sid[0] && strcmp(se->session_id, sw->live_sid) == 0) continue;
                    s_mws->sort_tmp[nt++] = *se;
                }
                /* Insertion sort newest/most-relevant first */
                for (uint8_t i = 1u; i < nt; i++) {
                    pui_meter_sess_t key = s_mws->sort_tmp[i];
                    int j = (int)i - 1;
                    while (j >= 0 && sess_comes_before(&key, &s_mws->sort_tmp[j])) {
                        s_mws->sort_tmp[j + 1] = s_mws->sort_tmp[j];
                        j--;
                    }
                    s_mws->sort_tmp[j + 1] = key;
                }
                sw->n_arch_sessions = (nt > PUI_MAX_SESS_ROWS) ? PUI_MAX_SESS_ROWS : nt;
                memset(s_mws->sess_dur_s[slot], 0, sizeof s_mws->sess_dur_s[slot]);
                memset(s_mws->sess_probed[slot], 0, sizeof s_mws->sess_probed[slot]);
                for (uint8_t i = 0; i < sw->n_arch_sessions; i++) {
                    sw->arch_sessions[i] = s_mws->sort_tmp[i];
                    uint32_t known = sess_span_s(&sw->arch_sessions[i]);
                    if (known > 0u) {
                        s_mws->sess_dur_s[slot][i] = known;
                        s_mws->sess_probed[slot][i] = 1u;
                    } else {
                        for (uint8_t j = 0; j < prev_n; j++) {
                            if (s_mws->prev_probed[j] != 0u &&
                                strcmp(s_mws->prev_arch[j].session_id,
                                       sw->arch_sessions[i].session_id) == 0) {
                                s_mws->sess_dur_s[slot][i] = s_mws->prev_dur_s[j];
                                s_mws->sess_probed[slot][i] = s_mws->prev_probed[j];
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    uint8_t total_pages = (sw->n_arch_sessions == 0u)
                        ? 1u
                        : (uint8_t)((sw->n_arch_sessions + PUI_SESS_PAGE_CAP - 1u) / PUI_SESS_PAGE_CAP);
    if (total_pages > PUI_SESS_MAX_PAGES) total_pages = PUI_SESS_MAX_PAGES;

    for (uint8_t pg = 0u; pg < PUI_SESS_MAX_PAGES; pg++) {
        if (pg >= total_pages) {
            if (pg > 0u) {
                char rm_path[40];
                snprintf(rm_path, sizeof rm_path, "/meter/m_%u/sessions/p%u",
                         (unsigned)slot, (unsigned)pg);
                (void)pui_core_remove_screen(st, rm_path);
            }
            continue;
        }
        pui_sess_row_t *rows = s_mws->menu_rows;
        memset(rows, 0, sizeof s_mws->menu_rows);
        uint8_t nr = 0u;

        if (pg == 0u) {
            /* Row 0 (act 30): Live Capture */
            snprintf(rows[nr].title, sizeof rows[nr].title, "Live Capture");
            if (sw->attached) {
                char dstr[20];
                uint32_t lspan = (sw->live_st.log_t_end_us > sw->live_st.log_t_start_us)
                               ? (uint32_t)((sw->live_st.log_t_end_us - sw->live_st.log_t_start_us) / 1000000ull)
                               : (uint32_t)st->meters[slot].hist_n;
                pui_core_fmt_elapsed_dhms(lspan, dstr, sizeof dstr);
                snprintf(rows[nr].sub, sizeof rows[nr].sub, "%s %s", dstr,
                         sw->live_st.model[0] ? sw->live_st.model : "USB");
            } else {
                snprintf(rows[nr].sub, sizeof rows[nr].sub, "Detached");
            }
            snprintf(rows[nr].badge, sizeof rows[nr].badge, "%s",
                     sw->viewing_archive ? "LIVE" : "ON");
            rows[nr].badge_col = 204u;
            rows[nr].act_id = 30;
            nr++;
        }

        uint8_t start_i = (uint8_t)(pg * PUI_SESS_PAGE_CAP);
        uint8_t end_i   = (uint8_t)(start_i + PUI_SESS_PAGE_CAP);
        if (end_i > sw->n_arch_sessions) end_i = sw->n_arch_sessions;

        for (uint8_t i = start_i; i < end_i && nr < 9u; i++) {
            const pui_meter_sess_t *se = &sw->arch_sessions[i];
            fmt_short_sid(se->session_id, rows[nr].title, sizeof rows[nr].title);
            uint32_t dur_s = sess_span_s(se);
            if (dur_s == 0u && s_mws->sess_probed[slot][i] == 1u) {
                dur_s = s_mws->sess_dur_s[slot][i];
            }
            fmt_sess_sub(se, dur_s, rows[nr].sub, sizeof rows[nr].sub);
            bool is_sel = sw->viewing_archive &&
                          strcmp(sw->active_sess.session_id, se->session_id) == 0;
            snprintf(rows[nr].badge, sizeof rows[nr].badge, "%s", is_sel ? "ON" : "SD");
            rows[nr].badge_col = is_sel ? 204u : 207u;
            rows[nr].act_id = 31 + (int32_t)i;
            nr++;
        }

        if (pg + 1u < total_pages && end_i < sw->n_arch_sessions && nr < 10u) {
            uint8_t rem = (uint8_t)(sw->n_arch_sessions - end_i);
            snprintf(rows[nr].title, sizeof rows[nr].title, "More Captures...");
            snprintf(rows[nr].sub, sizeof rows[nr].sub, "%u more on SD", (unsigned)rem);
            snprintf(rows[nr].badge, sizeof rows[nr].badge, "p%u", (unsigned)(pg + 2u));
            rows[nr].badge_col = 207u;
            snprintf(rows[nr].open_path, sizeof rows[nr].open_path,
                     "/meter/m_%u/sessions/p%u", (unsigned)slot, (unsigned)(pg + 1u));
            nr++;
        }

        (void)pui_core_set_sessions_menu_page_slot(st, slot, pg, rows, nr);
    }

    if (fetch_rpc) {
        sd_kick_probe_next();
    }
}

static void on_core_sessions_req_slot(pui_core_t *st, uint8_t slot, void *ctx) {
    (void)ctx;
    populate_sessions_menu_slot(st, slot, true);
}

static int on_core_session_sel_slot(pui_core_t *st, uint8_t slot, int32_t act_id,
                                    char *reply, size_t cap, void *ctx) {
    (void)ctx;
    if (!st || !st->meters || slot >= st->max_meters) return -1;
    if (!ensure_mws()) {
        return snprintf(reply, cap, "{\"ok\":false,\"err\":\"no_memory\"}");
    }
    pui_meter_slot_ws_t *sw = &s_mws->slots[slot];

    if (act_id == 30) {
        /* Switch back to Live Capture for this slot */
        sw->viewing_archive = false;
        sw->sd_gen++;
        s_sd_pending[slot].valid = false;
        uint32_t lspan = (sw->live_st.log_t_end_us > sw->live_st.log_t_start_us)
                       ? (uint32_t)((sw->live_st.log_t_end_us - sw->live_st.log_t_start_us) / 1000000ull)
                       : 0u;
        memset(&sw->active_sess, 0, sizeof sw->active_sess);
        snprintf(sw->active_sess.serial, sizeof sw->active_sess.serial, "%s", sw->live_serial);
        snprintf(sw->active_sess.session_id, sizeof sw->active_sess.session_id, "%s", sw->live_sid);
        sw->active_sess.t_start_us = sw->live_st.log_t_start_us;
        sw->active_sess.t_end_us   = sw->live_st.log_t_end_us;
        sw->active_sess.tiers_mask = sw->live_st.tiers_mask;
        sw->active_sess.active     = true;
        sw->active_sess.on_sd      = true;

        pui_core_set_archive_mode_slot(st, slot, false, NULL, lspan);
        if (sw->attached) {
            load_live_ram_and_sd_backfill_slot(slot);
            if (sw->live_st.have_latest) {
                pui_core_feed_meter_slot(st, slot, sw->live_st.vbus_mv, sw->live_st.ibus_ma,
                                         sw->live_st.cc1_mv, sw->live_st.cc2_mv,
                                         sw->live_st.pwr_mw);
            }
            pui_core_refresh_graph_slot(st, slot, true);
        }
        populate_sessions_menu_slot(st, slot, false);
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Live Capture\",\"vibe\":\"short\"}");
    }

    if (act_id >= 31 && act_id < 31 + (int32_t)PUI_MAX_SESS_ROWS) {
        uint8_t idx = (uint8_t)(act_id - 31);
        if (idx >= sw->n_arch_sessions) {
            return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Not found\"}");
        }
        sw->viewing_archive = true;
        sw->active_sess = sw->arch_sessions[idx];
        sw->sd_gen++;
        s_sd_pending[slot].valid = false;

        char short_id[16], hdr[28];
        fmt_short_sid(sw->active_sess.session_id, short_id, sizeof short_id);
        snprintf(hdr, sizeof hdr, "ARCHIVE %s", short_id);

        uint32_t span = sess_span_s(&sw->active_sess);
        if (span == 0u && idx < PUI_MAX_SESS_ROWS && s_mws->sess_probed[slot][idx] == 1u) {
            span = s_mws->sess_dur_s[slot][idx];
        }
        pui_core_reset_meter_hist_slot(st, slot);
        pui_core_set_archive_mode_slot(st, slot, true, hdr, span);
        (void)sd_launch_job(slot, SD_JOB_LOAD_ARCHIVE, 0u, 1u, 64u, st->meters[slot].gmask);
        populate_sessions_menu_slot(st, slot, false);
        return snprintf(reply, cap, "{\"ok\":true,\"toast\":\"Archive %s\",\"vibe\":\"short\"}",
                        short_id);
    }

    return -1;
}

static void poll_usb_meter(void) {
    if (!s_core || !s_core->meters || s_core->max_meters == 0u || !pex_avail(pex_bus_call)) return;
    if (!s_mws) {
        char probe[32];
        int pr = pex_bus_call("usb_meter.status", "{}", probe, sizeof(probe) - 1u);
        if (pr == PEX_ENOENT) return;
        if (!ensure_mws()) return;
    }
    int n = pex_bus_call("usb_meter.status", "{}",
                         s_mws->rpc_buf, sizeof(s_mws->rpc_buf) - 1u);
    if (n <= 0) return;
    s_mws->rpc_buf[n] = '\0';

    uint8_t max_m = s_core->max_meters;
    if (max_m > PUI_MAX_METERS) max_m = PUI_MAX_METERS;
    uint8_t cnt = pui_meter_parse_status_all(s_mws->rpc_buf, s_mws->poll_st, max_m);

    bool slot_seen[PUI_MAX_METERS] = { false };
    int8_t poll_to_slot[PUI_MAX_METERS];
    for (uint8_t p = 0; p < PUI_MAX_METERS; p++) poll_to_slot[p] = -1;

    /* Pass 1: Match each polled meter to its existing stable slot by serial */
    for (uint8_t p = 0; p < cnt; p++) {
        const pui_meter_status_t *st_now = &s_mws->poll_st[p];
        for (uint8_t k = 0; k < PUI_MAX_METERS; k++) {
            if (!s_mws->slots[k].attached || slot_seen[k]) continue;
            if (st_now->serial[0] && s_mws->slots[k].live_serial[0] &&
                strcmp(s_mws->slots[k].live_serial, st_now->serial) == 0) {
                slot_seen[k] = true;
                poll_to_slot[p] = (int8_t)k;
                break;
            }
        }
    }

    /* Pass 2: Unmount any previously attached slot that detached */
    for (uint8_t k = 0; k < PUI_MAX_METERS; k++) {
        if (s_mws->slots[k].attached && !slot_seen[k]) {
            sd_abort_slot(k);
            memset(&s_mws->slots[k], 0, sizeof s_mws->slots[k]);
            memset(s_mws->sess_dur_s[k], 0, sizeof s_mws->sess_dur_s[k]);
            memset(s_mws->sess_probed[k], 0, sizeof s_mws->sess_probed[k]);
            pui_core_unmount_meter_slot(s_core, k);
        }
    }

    /* Pass 3: Assign any newly attached meters to lowest free slot */
    for (uint8_t p = 0; p < cnt; p++) {
        if (poll_to_slot[p] >= 0) continue;
        for (uint8_t k = 0; k < PUI_MAX_METERS; k++) {
            if (!s_mws->slots[k].attached && !slot_seen[k]) {
                slot_seen[k] = true;
                poll_to_slot[p] = (int8_t)k;
                break;
            }
        }
    }

    /* Pass 4: Update metadata, backfill newly attached / rolled sessions, and feed latest sample */
    for (uint8_t p = 0; p < cnt; p++) {
        if (poll_to_slot[p] < 0) continue;
        uint8_t k = (uint8_t)poll_to_slot[p];
        const pui_meter_status_t *st_now = &s_mws->poll_st[p];
        pui_meter_slot_ws_t *sw = &s_mws->slots[k];

        if (st_now->log_dir[0]) {
            snprintf(s_mws->log_dir, sizeof s_mws->log_dir, "%s", st_now->log_dir);
        }
        sw->live_st = *st_now;
        if (st_now->chmap.n_ch > 0u) {
            sw->chmap = st_now->chmap;
        }

        bool newly_attached = !sw->attached ||
                              strcmp(sw->live_serial, st_now->serial) != 0 ||
                              (st_now->log_session_id[0] &&
                               strcmp(sw->live_sid, st_now->log_session_id) != 0);

        sw->attached = true;
        snprintf(sw->live_serial, sizeof sw->live_serial, "%s", st_now->serial);
        snprintf(sw->live_sid, sizeof sw->live_sid, "%s", st_now->log_session_id);

        uint32_t live_span_s = (st_now->log_t_end_us > st_now->log_t_start_us)
                             ? (uint32_t)((st_now->log_t_end_us - st_now->log_t_start_us) / 1000000ull)
                             : 0u;
        int64_t en = st_now->energy_nwh < 0 ? -st_now->energy_nwh : st_now->energy_nwh;
        int64_t ch = st_now->charge_nah < 0 ? -st_now->charge_nah : st_now->charge_nah;
        uint32_t energy_mwh = (uint32_t)(en / 1000000ll);
        uint32_t charge_mah = (uint32_t)(ch / 1000000ll);

        pui_core_set_meter_meta_slot(s_core, k, st_now->model, st_now->serial,
                                     live_span_s, st_now->sps, st_now->streaming,
                                     energy_mwh, charge_mah);

        if (sw->sess_scan_retry) {
            sw->sess_scan_retry = false;
            populate_sessions_menu_slot(s_core, k, true);
        }
        if (!sw->viewing_archive) {
            snprintf(sw->active_sess.serial, sizeof sw->active_sess.serial, "%s", st_now->serial);
            snprintf(sw->active_sess.session_id, sizeof sw->active_sess.session_id, "%s", st_now->log_session_id);
            sw->active_sess.t_start_us = st_now->log_t_start_us;
            sw->active_sess.t_end_us   = st_now->log_t_end_us;
            sw->active_sess.tiers_mask = st_now->tiers_mask;
            sw->active_sess.active     = true;
            sw->active_sess.on_sd      = true;

            if (newly_attached) {
                load_live_ram_and_sd_backfill_slot(k);
            }
            if (st_now->have_latest) {
                pui_core_feed_meter_slot(s_core, k, st_now->vbus_mv, st_now->ibus_ma,
                                         st_now->cc1_mv, st_now->cc2_mv, st_now->pwr_mw);
            }
        }
    }
}

/* ---- Core & BLE Channel Wiring ---- */

static int on_core_act(const char *mod, const char *path, const char *params,
                       char *reply, size_t cap, void *ctx) {
    (void)path; (void)ctx;
    if (!mod || !mod[0] || !pex_avail(pex_bus_call)) return -1;
    char op[40];
    snprintf(op, sizeof op, "%s.pui_act", mod);
    return pex_bus_call(op, params ? params : "{}", reply, cap);
}

static void sync_ble_status(void) {
    if (!s_core) return;
    s_core->ble_registered = (s_ble_reg != 0);
    s_core->ble_sub_mode = s_sub_mode;
    s_core->ble_mtu = s_chan.mtu;
    s_core->ble_rx_msgs = s_chan.rx_msgs;
    s_core->ble_tx_msgs = s_chan.tx_msgs;
    if (s_have_peer) fmt_mac(s_peer_addr, s_core->ble_peer);
    else s_core->ble_peer[0] = '\0';
}

/* Emit event to subscribed /ws / NUS / Serial pipes AND to active BLE PUI watch */
static void on_core_emit(const char *topic, const char *json, void *ctx) {
    (void)ctx;
    if (!topic || !json) return;
    if (!pex_avail(pex_bus_has_subs) || pex_bus_has_subs(topic)) {
        pex_bus_emit(topic, json);
    }
    if (s_have_peer && s_sub_mode > 0 && s_slab) {
        /* Backpressure: never let 1 Hz patches pile up ahead of user RPC replies */
        if (strcmp(topic, "pui.patch") == 0 && s_chan.tx_count >= 2u) {
            return;
        }
        int n = snprintf(s_slab->tx_frame, sizeof s_slab->tx_frame,
                         "{\"evt\":\"%s\",\"data\":%s}", topic, json);
        if (n > 0 && (size_t)n <= PUI_CHAN_MAX_MSG) {
            (void)pui_chan_send(&s_chan, (const uint8_t *)s_slab->tx_frame, (size_t)n);
            sync_ble_status();
        }
    }
}

static void on_deck_save(const char *deck_json, void *ctx) {
    (void)ctx;
    if (!deck_json || !pex_avail(pex_fs_open) || !pex_avail(pex_fs_write) || !pex_avail(pex_fs_close)) {
        return;
    }
    int fd = pex_fs_open("cfg/pui_home.json", PEX_FS_WRITE, NULL, NULL);
    if (fd >= 0) {
        (void)pex_fs_write(fd, deck_json, strlen(deck_json), NULL, NULL);
        (void)pex_fs_close(fd);
    }
}

static void load_saved_deck(void) {
    if (!pex_avail(pex_fs_open) || !pex_avail(pex_fs_read) || !pex_avail(pex_fs_close)) return;
    int fd = pex_fs_open("cfg/pui_home.json", PEX_FS_READ, NULL, NULL);
    if (fd < 0) return;
    char buf[256];
    int n = pex_fs_read(fd, buf, sizeof(buf) - 1u, NULL, NULL);
    (void)pex_fs_close(fd);
    if (n > 0) {
        buf[n] = '\0';
        (void)pui_core_load_deck_json(s_core, buf);
    }
}

/* Complete JSON-RPC message arrived from Pebble over PUI_TO_GW */
static void on_chan_rx(const uint8_t *msg, size_t len, void *ctx) {
    (void)ctx;
    if (!s_core || !s_slab || !msg || len == 0u) return;
    pui_core_set_now_ms(s_core, pex_ms());
    int n = pui_core_handle_rpc_frame(s_core, (const char *)msg,
                                      s_slab->rx_reply, sizeof s_slab->rx_reply);
    sync_ble_status();
    if (n > 0 && (size_t)n <= PUI_CHAN_MAX_MSG) {
        (void)pui_chan_send(&s_chan, (const uint8_t *)s_slab->rx_reply, (size_t)n);
    }
}

static int on_tx_retry(void *arg) {
    (void)arg;
    s_tx_retry_armed = 0;
    if (s_running && s_have_peer && s_sub_mode > 0) {
        pui_chan_kick(&s_chan);
        sync_ble_status();
    }
    return PEX_OK;
}

/* Send one ATT_MTU-3 chunk over PUI_TO_WATCH (Indicate for ble_central_channel, or Notify) */
static int on_chan_tx_chunk(const uint8_t *chunk, size_t len, void *ctx) {
    (void)ctx;
    if (!s_have_peer || s_chr_tx < 0 || !chunk || len == 0u) return PEX_ESTATE;
    if (s_sub_mode == 2 && pex_avail(pex_gatt_indicate)) {
        int rc = pex_gatt_indicate(s_peer_addr, s_chr_tx, chunk, (uint16_t)len);
        /* gatt_server_indicate returns 1 when sent, 0 when peer is not subscribed (no IND_DONE!) */
        if (rc == 0) return PEX_ESTATE;
        if (rc > 0) {
            s_tx_inflight_ms = pex_ms();
            return rc;
        }
        if (!s_tx_retry_armed) {
            s_tx_retry_armed = 1;
            pex_sched_after(15u, on_tx_retry, NULL);
        }
        return rc;
    }
    if (s_sub_mode == 1 && pex_avail(pex_gatt_notify)) {
        int rc = pex_gatt_notify(s_peer_addr, s_chr_tx, chunk, (uint16_t)len);
        if (rc == 0) return PEX_ESTATE;
        if (rc > 0) {
            /* Notify has no ATT confirmation event, so advance immediately */
            pui_chan_on_tx_done(&s_chan, 0);
            return rc;
        }
        if (!s_tx_retry_armed) {
            s_tx_retry_armed = 1;
            pex_sched_after(15u, on_tx_retry, NULL);
        }
        return rc;
    }
    return PEX_ESTATE;
}

static int on_caps_read(void *arg, const pex_gatt_read_t *req) {
    (void)arg;
    if (!req || !req->out || req->max_len == 0u) return PEX_EINVAL;
    char buf[96];
    int n = snprintf(buf, sizeof buf, "{\"pui\":1,\"max\":%u,\"rev\":%lu}",
                     (unsigned)PUI_CHAN_MAX_MSG, (unsigned long)(s_core ? s_core->tree_rev : 0u));
    if (n < 0) return PEX_EIO;
    if (req->offset >= (uint16_t)n) return 0;
    size_t avail = (size_t)n - req->offset;
    if (avail > req->max_len) avail = req->max_len;
    memcpy(req->out, buf + req->offset, avail);
    return (int)avail;
}

static int try_register_ble(void) {
    if (!pex_avail(pex_gatt_begin) || !pex_avail(pex_gatt_service) ||
        !pex_avail(pex_gatt_characteristic) || !pex_avail(pex_gatt_commit)) {
        return PEX_ENOTSUP;
    }
    int rc = pex_gatt_begin();
    if (rc != PEX_OK) return rc;

    rc = pex_gatt_service(PUI_SVC_UUID);
    if (rc != PEX_OK) { if (pex_avail(pex_gatt_reset)) pex_gatt_reset(); return rc; }

    /* Open unauthenticated access per wristla/ble-central (connects unencrypted). */
    s_chr_rx   = pex_gatt_characteristic(PUI_TO_GW_UUID, 0x04 | 0x08);    /* WRITE_NO_RSP | WRITE */
    s_chr_tx   = pex_gatt_characteristic(PUI_TO_WATCH_UUID, 0x10 | 0x20); /* NOTIFY | INDICATE */
    s_chr_caps = pex_gatt_characteristic(PUI_CAPS_UUID, 0x02);            /* READ */
    if (s_chr_rx < 0 || s_chr_tx < 0 || s_chr_caps < 0) {
        if (pex_avail(pex_gatt_reset)) pex_gatt_reset();
        s_chr_rx = s_chr_tx = s_chr_caps = -1;
        return PEX_ENOMEM;
    }

    rc = pex_gatt_commit();
    if (rc != PEX_OK) {
        if (pex_avail(pex_gatt_reset)) pex_gatt_reset();
        s_chr_rx = s_chr_tx = s_chr_caps = -1;
        return rc;
    }

    if (pex_avail(pex_gatt_on_read)) pex_gatt_on_read(s_chr_caps, on_caps_read, NULL);
    if (pex_avail(pex_gatt_advertise_service)) pex_gatt_advertise_service(PUI_SVC_UUID, 1);
    s_ble_reg = 1;
    sync_ble_status();
    pex_log(PEX_LOG_INFO, "pebble_ui: PUI GATT service registered (rx=%d tx=%d caps=%d)",
            s_chr_rx, s_chr_tx, s_chr_caps);
    return PEX_OK;
}

static void on_bt_event(void *arg, const pex_bt_event_t *e) {
    (void)arg;
    if (!s_running || !e) return;
    switch (e->kind) {
    case PEX_BT_PERIPH_STATE: {
        int enabled = (e->status & PEX_BT_PERIPH_ENABLED) != 0;
        if (enabled && !s_ble_reg) {
            (void)try_register_ble();
        } else if (!enabled && s_ble_reg) {
            if (pex_avail(pex_gatt_reset)) pex_gatt_reset();
            s_ble_reg = 0;
            s_chr_rx = s_chr_tx = s_chr_caps = -1;
            s_have_peer = 0;
            s_sub_mode = 0;
            s_tx_retry_armed = 0;
            pui_chan_reset(&s_chan);
            sync_ble_status();
        }
        break;
    }
    case PEX_BT_LINK_UP:
        if (e->status == 1) {
            memcpy(s_peer_addr, e->addr, 6u);
            s_have_peer = 1;
            pui_chan_reset(&s_chan);
            if (pex_avail(pex_bt_mtu)) {
                int m = pex_bt_mtu(e->addr);
                if (m >= 23) pui_chan_set_mtu(&s_chan, (uint16_t)m);
            }
            sync_ble_status();
            on_core_emit("pui.status", "{\"ble_connected\":true}", NULL);
        }
        break;
    case PEX_BT_LINK_DOWN:
        if (s_have_peer && memcmp(s_peer_addr, e->addr, 6u) == 0) {
            s_have_peer = 0;
            s_sub_mode = 0;
            s_tx_retry_armed = 0;
            pui_chan_reset(&s_chan);
            sync_ble_status();
            on_core_emit("pui.status", "{\"ble_connected\":false}", NULL);
        }
        break;
    case PEX_BT_LOCAL_SUB:
        if (e->chr == s_chr_tx) {
            memcpy(s_peer_addr, e->addr, 6u);
            s_have_peer = (e->status > 0);
            s_sub_mode = (int)e->status;
            if (pex_avail(pex_bt_mtu)) {
                int m = pex_bt_mtu(e->addr);
                if (m >= 23) pui_chan_set_mtu(&s_chan, (uint16_t)m);
            }
            sync_ble_status();
        }
        break;
    case PEX_BT_LOCAL_WRITE:
        if (e->chr == s_chr_rx && e->data && e->len > 0u) {
            if (!s_have_peer) {
                memcpy(s_peer_addr, e->addr, 6u);
                s_have_peer = 1;
            }
            (void)pui_chan_feed_rx(&s_chan, e->data, e->len);
            sync_ble_status();
        }
        break;
    case PEX_BT_LOCAL_IND_DONE:
        if (e->chr == s_chr_tx) {
            s_tx_inflight_ms = 0u;
            pui_chan_on_tx_done(&s_chan, (int)e->status);
            sync_ble_status();
        }
        break;
    default:
        break;
    }
}

static int op_pui_dispatch(void *arg, const char *params, char *reply, size_t cap) {
    const char *op = (const char *)arg;
    if (!s_core) return PEX_ESTATE;
    sync_ble_status();
    pui_core_set_now_ms(s_core, pex_ms());
    int n = pui_core_dispatch(s_core, op, params, reply, cap);
    if (n < 0) return (n == -11) ? PEX_ENOENT : PEX_EINVAL;
    return n;
}

static int on_tick(void *arg) {
    (void)arg;
    if (!s_running || !s_core) return PEX_OK;
    uint32_t up = pex_ms();
    if (s_chan.tx_in_flight && s_tx_inflight_ms != 0u &&
        (uint32_t)(up - s_tx_inflight_ms) >= 5000u) {
        pex_log(PEX_LOG_WARN, "pebble_ui: BLE TX indication watchdog reset (stuck >=5s)");
        s_tx_inflight_ms = 0u;
        pui_chan_on_tx_done(&s_chan, -1);
        sync_ble_status();
    }
    pui_chan_kick(&s_chan);
    poll_usb_meter();
    sd_kick_probe_next();
    bool want_emit = (s_have_peer && s_sub_mode > 0) ||
                     (!pex_avail(pex_bus_has_subs) || pex_bus_has_subs("pui.patch"));
    uint32_t heap_pct = 38u + ((up / 1000u) % 24u);
    pui_core_set_now_ms(s_core, up);
    pui_core_tick(s_core, up, heap_pct, "OK", want_emit);
    pex_sched_after(1000u, on_tick, NULL);
    return PEX_OK;
}

static void on_watch_diag(const pui_watch_diag_t *d, void *ctx) {
    (void)ctx;
    if (!d) return;
    int lvl = (d->err_parse > 0u || d->err_tx > 0u || d->err_timeout > 0u ||
               d->last_err[0] != '\0' || d->rtt_max_ms >= 800u)
              ? PEX_LOG_WARN : PEX_LOG_INFO;
    pex_log(lvl,
            "pebble_ui: watch[%s] rtt=%u/%ums(n=%u) draw=%ums heap=%luB err=p:%u/t:%u/to:%u%s%s",
            d->tr[0] ? d->tr : "?",
            (unsigned)d->rtt_avg_ms,
            (unsigned)d->rtt_max_ms,
            (unsigned)d->rtt_n,
            (unsigned)d->draw_max_ms,
            (unsigned long)d->heap_free,
            (unsigned)d->err_parse,
            (unsigned)d->err_tx,
            (unsigned)d->err_timeout,
            d->last_err[0] ? " last=" : "",
            d->last_err[0] ? d->last_err : "");
    if (pex_avail(pex_bus_has_subs) && pex_bus_has_subs("pui.status")) {
        char ev[320];
        memcpy(ev, "{\"watch\":", 9u);
        size_t wn = pui_core_format_watch_diag(d, ev + 9u, sizeof(ev) - 11u);
        ev[9u + wn] = '}';
        ev[10u + wn] = '\0';
        pex_bus_emit("pui.status", ev);
    }
}

static void init_core_hooks(void) {
    pui_core_init_ext(s_core, &s_core_bufs, on_core_emit, on_deck_save, NULL);
    pui_core_set_act_handler(s_core, on_core_act, NULL);
    pui_core_set_hist_req_slot_handler(s_core, on_core_hist_req_slot, NULL);
    pui_core_set_sessions_req_slot_handler(s_core, on_core_sessions_req_slot,
                                           on_core_session_sel_slot, NULL);
    pui_core_set_watch_diag_handler(s_core, on_watch_diag, NULL);
}

int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host; (void)arg;
    switch (reason) {
    case PEX_INIT: {
        int rc = alloc_state();
        if (rc < 0) return rc;
        s_sd.fd = -1;
        init_core_hooks();
        pui_chan_init(&s_chan, on_chan_rx, on_chan_tx_chunk, NULL);
        return PEX_OK;
    }

    case PEX_APP_RUN:
        if (!s_core) {
            int rc = alloc_state();
            if (rc < 0) return rc;
            s_sd.fd = -1;
            init_core_hooks();
        }
        s_running = 1;
        load_saved_deck();
        if (pex_avail(pex_bus_declare_events)) {
            (void)pex_bus_declare_events(K_PUI_EVENTS,
                (uint32_t)(sizeof(K_PUI_EVENTS) / sizeof(K_PUI_EVENTS[0])));
        }
        for (size_t i = 0; i < sizeof(K_PUI_OPS) / sizeof(K_PUI_OPS[0]); i++) {
            (void)pex_bus_op(K_PUI_OPS[i], op_pui_dispatch, (void *)K_PUI_OPS[i]);
        }
        if (pex_avail(pex_ui_register)) {
            (void)pex_ui_register("pebble_ui", "Pebble UI", "js/pexui/pebble_ui/index.js");
        }
        if (pex_avail(pex_bt_listen)) {
            s_listen_id = pex_bt_listen(NULL, on_bt_event, NULL);
        }
        if (pex_avail(pex_bt_periph_state) && (pex_bt_periph_state() & PEX_BT_PERIPH_ENABLED)) {
            (void)try_register_ble();
        }
        pex_sched_after(1000u, on_tick, NULL);
        pex_log(PEX_LOG_INFO,
                "pebble_ui: started (PUI v1, mode=%s, core=%s, scr=%u, wid=%u, mtr=%u, deck=%u)",
                s_compact ? "compact" : "full",
                s_core_psram ? "psram" : "heap",
                (unsigned)s_core->max_screens,
                (unsigned)s_core->max_widgets,
                (unsigned)s_core->max_meters,
                (unsigned)s_core->deck_len);
        return PEX_OK;

    case PEX_APP_STOP:
    case PEX_DEINIT:
        s_running = 0;
        sd_abort();
        for (size_t i = 0; i < sizeof(K_PUI_OPS) / sizeof(K_PUI_OPS[0]); i++) {
            (void)pex_bus_op_remove(K_PUI_OPS[i]);
        }
        if (pex_avail(pex_ui_unregister)) (void)pex_ui_unregister("pebble_ui");
        if (s_listen_id > 0 && pex_avail(pex_bt_unlisten)) {
            (void)pex_bt_unlisten(s_listen_id);
            s_listen_id = 0;
        }
        if (s_ble_reg && pex_avail(pex_gatt_reset)) {
            (void)pex_gatt_reset();
            s_ble_reg = 0;
        }
        s_have_peer = 0;
        s_sub_mode = 0;
        s_tx_retry_armed = 0;
        pui_chan_reset(&s_chan);
        if (reason == PEX_DEINIT) free_state();
        return PEX_OK;

    default:
        return PEX_OK;
    }
}

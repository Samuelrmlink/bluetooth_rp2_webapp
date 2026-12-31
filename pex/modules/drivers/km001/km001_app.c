/*
 * km001.pex -- ChargerLAB POWER-Z KM001 / KM001C / KM001-Pro HID Driver.
 *
 * Talks to USB Host Group 20 (pex_usb_*), runs the confirmed 0x55/0xAA HID
 * protocol (km001_wire.c), and pushes normalized 5-channel samples into
 * usb_meter.pex via its exported C vtable (`meter_coord_api()`).
 */
#include "pex.h"
#include "usb_meter/pex_usb_abi.h"
#include "usb_meter/meter_abi.h"
#include "km001_wire.h"

#include <string.h>

PEX_WEAK_IMPORT(pex_bus_declare_events);
PEX_WEAK_IMPORT(pex_bus_caller);
PEX_WEAK_IMPORT(pex_bus_caller_id);
PEX_WEAK_IMPORT(pex_bus_emit_to);

#define KM001_MAX_SLOTS        4u
#define KM001_TICK_MS          25u
#define KM001_KEEPALIVE_US     5000000ull
#define KM001_STREAM_STALL_US  1000000ull
#define KM001_PROBE_REPLY_MS   500u
#define KM001_PROBE_RETRIES    3u
#define KM001_OFFLINE_REPLY_MS 100u
#define KM001_OFFLINE_TRIES    12u
#define KM001_VERIFY_WAIT_US   250000ull
#define KM001_VERIFY_TRIES     6u

/* USB transfer tag encoding: high 8 bits = kind, low 8 bits = slot index */
#define TAG_MK(kind, slot)     (((uintptr_t)(kind) << 8) | (uintptr_t)(slot))
#define TAG_KIND(tag)          ((uint8_t)((tag) >> 8))
#define TAG_SLOT(tag)          ((uint8_t)((tag) & 0xFFu))

enum {
    TAG_STR_MFR  = 1,
    TAG_STR_PROD = 2,
    TAG_INTR_IN  = 3,
    TAG_TX_OUT   = 4,
    TAG_SET_IDLE = 5,
    TAG_HID_DESC = 6,
};

enum {
    KP_IDLE = 0,
    KP_STR_MFR,
    KP_STR_PROD,
    KP_HID_DESC,
    KP_SET_IDLE,
    KP_HOLD,
    KP_BOOTLOADER,
    KP_HANDSHAKE,
    KP_CONFIG,
    KP_POLL,
    KP_STOPPED,
};

enum {
    JOB_NONE = 0,
    JOB_OFFLINE_REFRESH,
    JOB_OFFLINE_GET,
    JOB_CONFIG_WRITE,
    JOB_CMD,
    JOB_REGS,
    JOB_QCTEST,
};

typedef struct {
    uint8_t  active;
    uint8_t  pkt[KM001_PKT_LEN];
    size_t   len;
    uint8_t  type;
    uint16_t id;
    uint8_t  sub;
    uint8_t  match_sub;
    uint32_t timeout_ms;
    uint8_t  tries;
    uint8_t  max_tries;
    uint64_t sent_us;
} km001_req_t;

typedef struct {
    uint8_t  kind;
    uint8_t  step;
    uint8_t  need_dir;
    uint8_t  group;
    uint16_t points;
    uint16_t chunks;
    uint16_t chunk;
    uint32_t interval_ms;
    km001_integrator_t acc;

    km001_config_t want;
    uint8_t  set_mask;
    uint8_t  page0[KM001_PKT_LEN];
    uint64_t not_before_us;
    uint8_t  verify_tries;

    uint16_t cmd_id;
    uint8_t  cmd_sub;
    uint16_t cmd_value;
    uint8_t  cmd_status;
    uint8_t  qc_op;
    uint8_t  reply_bytes[16];
    uint8_t  reply_len;
    char     cmd_name[24];
    uint64_t caller;
    int32_t  rid;
} km001_job_t;

typedef struct {
    uint8_t  in_use;
    uint32_t usb_handle;
    uint16_t vid;
    uint16_t pid;
    uint8_t  hub_addr;
    uint8_t  hub_port;
    uint8_t  itf_num;
    uint8_t  ep_in;
    uint8_t  ep_out;
    uint8_t  ep_in_int;
    uint8_t  ep_out_int;
    uint8_t  idx_mfr;
    uint8_t  idx_prod;

    uint8_t  state;
    uint8_t  step;          /* handshake step: 2, 3, 4 */
    uint8_t  hs3_sent;      /* count of step-3 handshakes sent */
    uint8_t  in_inflight;   /* single-shot IN transfer in flight */
    uint8_t  is_bootloader;
    uint8_t  registered;
    uint32_t dev_id;        /* assigned by usb_meter.pex */
    uint8_t  streaming;
    uint32_t seq;
    uint32_t attach_ms;
    uint32_t tx_cnt;
    uint32_t rx_cnt;
    uint64_t last_sample_us;
    int64_t  energy_nwh;
    int64_t  charge_nah;

    char     mfr[32];
    char     prod[32];
    char     model[24];
    char     raw_serial[13];
    char     serial[32];

    uint64_t last_frame_us;
    uint64_t last_rx_us;
    uint64_t last_keepalive_us;
    uint32_t str_deadline_ms;
    uint8_t  tx_pkt[KM001_PKT_LEN];

    km001_req_t        req;
    km001_job_t        job;
    km001_config_t     cfg;
    uint8_t            have_cfg;
    km001_group_stat_t groups[KM001_GROUPS];
    km001_group_stat_t live;
    uint8_t            recording;
    uint8_t            rate_idx;

    /* Cached register dump & QCTEST / offline results */
    uint8_t            regs[KM001_REGS_COUNT];
    uint8_t            have_regs;
    uint8_t            last_qc_status;
    uint8_t            last_qc_data[16];
    uint8_t            last_qc_len;
    uint8_t            have_qc;

    /* Downloaded offline recording buffer (compact [int16 mv, int16 ma] per point) */
    uint8_t            dl_group;
    uint8_t            dl_ready;
    uint16_t           dl_points;
    uint32_t           dl_interval_ms;
    int16_t           *dl_mv_ma; /* 2 * dl_points int16s allocated on demand */
} km001_dev_t;

#define KM001_DIAG_RING 8u

typedef struct {
    uint32_t rel_ms;
    uint8_t  len;
    uint8_t  data[12];
} km001_pkt_log_t;

typedef struct {
    uint32_t attaches;
    uint32_t detaches;
    uint32_t last_uptime_ms;
    uint32_t tx_cnt;
    uint32_t rx_cnt;
    uint16_t vid;
    uint16_t pid;
    uint8_t  itf_num;
    uint8_t  ep_in;
    uint8_t  ep_out;
    uint8_t  ep_in_int;
    uint8_t  ep_out_int;
    uint8_t  last_state;
    int8_t   set_idle_rc;
    char     mfr[32];
    char     prod[32];
    char     model[24];
    char     serial[32];
    uint32_t tx_n;
    uint32_t rx_n;
    km001_pkt_log_t tx_log[KM001_DIAG_RING];
    km001_pkt_log_t rx_log[KM001_DIAG_RING];
    uint8_t         last_rx_full[KM001_PKT_LEN];
    uint8_t         last_rx_len;
} km001_diag_t;

static struct {
    uint8_t                    running;
    int                        usb_listener;
    int                        tick_task;
    pex_mod_t                 *coord_mod;
    const meter_coord_vtable_t *coord_vt;
    km001_dev_t                devs[KM001_MAX_SLOTS];
    /* Runtime protocol/diagnostic knobs (adjustable via km001.diag) */
    uint8_t                    cfg_skip_f180;
    uint8_t                    cfg_set_idle;
    uint8_t                    cfg_double_hs3;
    uint8_t                    cfg_hold_before_hs;
    uint8_t                    cfg_block_jobs;
    uint8_t                    cfg_no_reg;
    uint8_t                    cfg_get_hid_desc;
    uint8_t                    cfg_force_ep0;
    uint8_t                    cfg_poll_f180;
    uint8_t                    cfg_single_in;
    uint32_t                   cfg_poll_ms;
    uint32_t                   cfg_in_delay_ms;
    km001_diag_t               diag;
    km001_diag_t               last_dead;
} s_km;

static char s_ev_buf[1280];

/* ---- Coordinator bridge helpers ------------------------------------------ */
static void coord_bind(void) {
    if (s_km.coord_vt) { return; }
    pex_mod_t *m = pex_find("usb_meter");
    if (!m) { return; }
    uint32_t sym = pex_sym(m, "meter_coord_api");
    if (!sym) { return; }
    const meter_coord_vtable_t *vt =
        (const meter_coord_vtable_t *)(uintptr_t)pex_call(m, sym, 0u, 0u, 0u, 0u);
    if (!vt || vt->version != METER_ABI_VERSION) { return; }
    pex_ref(m);
    s_km.coord_mod = m;
    s_km.coord_vt = vt;
}

static void coord_unbind(void) {
    if (s_km.coord_mod) {
        pex_unref(s_km.coord_mod);
        s_km.coord_mod = NULL;
    }
    s_km.coord_vt = NULL;
}

static int coord_register(const meter_desc_t *desc, meter_ctrl_fn ctrl, void *ctx) {
    coord_bind();
    if (!s_km.coord_mod || !s_km.coord_vt || !s_km.coord_vt->dev_register) { return PEX_ENOENT; }
    return (int)(int32_t)(uint32_t)pex_call(
        s_km.coord_mod, (uint32_t)(uintptr_t)s_km.coord_vt->dev_register,
        (uint32_t)(uintptr_t)desc, (uint32_t)(uintptr_t)ctrl, (uint32_t)(uintptr_t)ctx, 0u);
}

static void coord_unregister(uint32_t dev_id, uint8_t reason) {
    if (!s_km.coord_mod || !s_km.coord_vt || !s_km.coord_vt->dev_unregister) { return; }
    (void)pex_call(s_km.coord_mod, (uint32_t)(uintptr_t)s_km.coord_vt->dev_unregister,
                   dev_id, (uint32_t)reason, 0u, 0u);
}

static void coord_ingest(uint32_t dev_id, const meter_sample_t *smp, size_t cnt) {
    if (!s_km.coord_mod || !s_km.coord_vt || !s_km.coord_vt->ingest_samples) { return; }
    (void)pex_call(s_km.coord_mod, (uint32_t)(uintptr_t)s_km.coord_vt->ingest_samples,
                   dev_id, (uint32_t)(uintptr_t)smp, (uint32_t)cnt, 0u);
}

static void coord_heartbeat(uint32_t dev_id) {
    if (!s_km.coord_mod || !s_km.coord_vt || !s_km.coord_vt->heartbeat) { return; }
    (void)pex_call(s_km.coord_mod, (uint32_t)(uintptr_t)s_km.coord_vt->heartbeat,
                   dev_id, 0u, 0u, 0u);
}

static void coord_state(km001_dev_t *d) {
    if (!d->registered || !s_km.coord_vt || !s_km.coord_vt->update_state) { return; }
    s_km.coord_vt->update_state(d->dev_id, d->streaming, d->state == KP_POLL ? 10u : 0u,
                                0u, d->energy_nwh, d->charge_nah);
}

/* ---- Helpers ------------------------------------------------------------- */
static void cpy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) { return; }
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    while (src[i] && i + 1u < cap) { dst[i] = src[i]; i++; }
    dst[i] = '\0';
}

static int is_km001_vid_pid(uint16_t vid, uint16_t pid) {
    return (vid == 0x0483u && (pid == 0x5750u || pid == 0x5F50u)) ||
           (vid == 0x0416u && (pid == 0x5750u || pid == 0x5F50u));
}

static const char *default_model_for(uint16_t vid, uint16_t pid) {
    if (vid == 0x0483u && pid == 0x5750u) { return "KM001C"; }
    if (vid == 0x0483u && pid == 0x5F50u) { return "KM001"; }
    return "KM001-Pro";
}

/* Copy UTF-8 string already decoded by host usbh_core.c (CTRL_OP_STRING) */
static void copy_usb_str_utf8(const uint8_t *data, size_t len, char *out, size_t cap) {
    if (!out || cap == 0u) { return; }
    out[0] = '\0';
    if (!data || len == 0u) { return; }
    size_t w = 0u;
    for (size_t i = 0u; i < len && w + 1u < cap; i++) {
        uint8_t c = data[i];
        if (c == 0u) { break; }
        out[w++] = (c >= 0x20u && c <= 0x7Eu) ? (char)c : ' ';
    }
    out[w] = '\0';
}

static void normalize_model_string(const char *prod, uint16_t vid, uint16_t pid,
                                   char *out, size_t cap) {
    if (prod && prod[0]) {
        const char *src = prod;
        if (strncmp(src, "KINGMETER", 9) == 0) { src += 9; }
        size_t w = 0u;
        int pending_gap = 0;
        for (; *src; src++) {
            if (*src == ' ' || *src == '\t') {
                pending_gap = (w > 0u);
                continue;
            }
            if (pending_gap && w + 1u < cap) { out[w++] = '-'; }
            pending_gap = 0;
            if (w + 1u < cap) { out[w++] = *src; }
        }
        out[w] = '\0';
        if (w > 0u) { return; }
    }
    cpy_str(out, cap, default_model_for(vid, pid));
}

/* Parse standard USB configuration descriptor to find HID interface & endpoints */
static void parse_hid_endpoints(const uint8_t *cfg, size_t len,
                                uint8_t *itf_out, uint8_t *ep_in_out, uint8_t *ep_out_out,
                                uint8_t *ep_in_int_out, uint8_t *ep_out_int_out) {
    *itf_out = 0u;
    *ep_in_out = 0x81u;
    *ep_out_out = 0u;
    if (ep_in_int_out)  { *ep_in_int_out = 0u; }
    if (ep_out_int_out) { *ep_out_int_out = 0u; }
    if (!cfg || len < 9u) { return; }
    int in_hid_itf = 0;
    int found_hid = 0;
    size_t off = 0u;
    while (off + 2u <= len) {
        uint8_t dlen = cfg[off];
        uint8_t dtype = cfg[off + 1u];
        if (dlen < 2u || off + dlen > len) { break; }
        if (dtype == 0x04u && dlen >= 9u) { /* INTERFACE */
            uint8_t icls = cfg[off + 5u];
            if (icls == 0x03u && !found_hid) {
                *itf_out = cfg[off + 2u];
                *ep_in_out = 0u;
                *ep_out_out = 0u;
                in_hid_itf = 1;
                found_hid = 1;
            } else {
                in_hid_itf = 0;
            }
        } else if (dtype == 0x05u && dlen >= 7u && in_hid_itf) { /* ENDPOINT */
            uint8_t addr = cfg[off + 2u];
            uint8_t attr = cfg[off + 3u] & 0x03u;
            uint8_t iv   = cfg[off + 6u];
            if (attr == 0x03u) { /* Interrupt */
                if ((addr & 0x80u) && *ep_in_out == 0u) {
                    *ep_in_out = addr;
                    if (ep_in_int_out) { *ep_in_int_out = iv; }
                } else if (!(addr & 0x80u) && *ep_out_out == 0u) {
                    *ep_out_out = addr;
                    if (ep_out_int_out) { *ep_out_int_out = iv; }
                }
            }
        }
        off += dlen;
    }
    if (*ep_in_out == 0u) { *ep_in_out = 0x81u; }
}

/* ---- USB HID TX & Request Queue ------------------------------------------ */
static int km001_slot_idx(const km001_dev_t *d) {
    return (int)(d - s_km.devs);
}

static void diag_log_pkt(km001_pkt_log_t *ring, uint32_t *cnt, uint32_t attach_ms,
                         const uint8_t *pkt, size_t len) {
    uint32_t idx = (*cnt) % KM001_DIAG_RING;
    (*cnt)++;
    km001_pkt_log_t *e = &ring[idx];
    e->rel_ms = pex_ms() - attach_ms;
    e->len = (uint8_t)(len > 255u ? 255u : len);
    size_t cp = len < sizeof(e->data) ? len : sizeof(e->data);
    memset(e->data, 0, sizeof(e->data));
    if (pkt && cp > 0u) { memcpy(e->data, pkt, cp); }
}

static void arm_single_in(km001_dev_t *d) {
    if (!s_km.cfg_single_in || d->in_inflight || !d->in_use || d->usb_handle == 0u) { return; }
    uintptr_t tag = TAG_MK(TAG_INTR_IN, km001_slot_idx(d));
    if (pex_usb_xfer(d->usb_handle, d->ep_in, NULL, KM001_PKT_LEN, 350u, tag) == PEX_USB_OK) {
        d->in_inflight = 1u;
    }
}

static int km001_send_pkt(km001_dev_t *d, const uint8_t pkt[KM001_PKT_LEN]) {
    memcpy(d->tx_pkt, pkt, KM001_PKT_LEN);
    d->tx_cnt++;
    s_km.diag.tx_cnt = d->tx_cnt;
    diag_log_pkt(s_km.diag.tx_log, &s_km.diag.tx_n, d->attach_ms, pkt,
                 (size_t)pkt[1] + 4u <= KM001_PKT_LEN ? (size_t)pkt[1] + 4u : 12u);
    uintptr_t tag = TAG_MK(TAG_TX_OUT, km001_slot_idx(d));
    int rc;
    if (d->ep_out != 0u && !s_km.cfg_force_ep0) {
        rc = pex_usb_xfer(d->usb_handle, d->ep_out, d->tx_pkt, KM001_PKT_LEN, 500u, tag);
    } else {
        /* HID SET_REPORT (Output report, Report ID = pkt[0] = 0x55) */
        pex_usb_setup_t setup;
        setup.bmRequestType = 0x21u;
        setup.bRequest      = 0x09u;
        setup.wValue        = (uint16_t)(0x0200u | pkt[0]);
        setup.wIndex        = (uint16_t)d->itf_num;
        setup.wLength       = KM001_PKT_LEN;
        rc = pex_usb_control_xfer(d->usb_handle, &setup, d->tx_pkt, 500u, tag);
    }
    if (s_km.cfg_single_in && (s_km.cfg_in_delay_ms == 0u || d->state != KP_POLL)) {
        arm_single_in(d);
    }
    return rc;
}

static void km001_submit(km001_dev_t *d, const uint8_t pkt[KM001_PKT_LEN], size_t len,
                         uint8_t type, uint16_t id, uint8_t sub, uint8_t match_sub,
                         uint32_t timeout_ms, uint8_t max_tries) {
    km001_req_t *q = &d->req;
    memcpy(q->pkt, pkt, KM001_PKT_LEN);
    q->len        = len;
    q->type       = type;
    q->id         = id;
    q->sub        = sub;
    q->match_sub  = match_sub;
    q->timeout_ms = timeout_ms;
    q->tries      = 1u;
    q->max_tries  = max_tries;
    q->active     = 1u;
    q->sent_us    = pex_us();
    (void)km001_send_pkt(d, pkt);
}

static int req_matches(const km001_req_t *q, uint8_t type, uint16_t id, uint8_t sub) {
    if (!q->active || q->type != type) { return 0; }
    if (type == KM001_TYPE_HANDSHAKE) { return (id & 0xFFu) == (q->id & 0xFFu); }
    return q->id == id && (!q->match_sub || q->sub == sub);
}

static void req_done(km001_dev_t *d) {
    d->req.active = 0u;
}

static void send_handshake(km001_dev_t *d, uint8_t step) {
    uint8_t pkt[KM001_PKT_LEN];
    size_t n = km001_build_handshake(step, pkt);
    d->step = step;
    km001_submit(d, pkt, n, KM001_TYPE_HANDSHAKE, step, 0u, 0u,
                 KM001_PROBE_REPLY_MS, KM001_PROBE_RETRIES);
}

static void send_read(km001_dev_t *d, uint16_t id) {
    uint8_t pkt[KM001_PKT_LEN];
    size_t n = km001_build_read(id, 0u, pkt);
    km001_submit(d, pkt, n, KM001_TYPE_READ, id, 0u, 0u,
                 KM001_PROBE_REPLY_MS, KM001_PROBE_RETRIES);
}

static void send_cfg_page(km001_dev_t *d, uint8_t page) {
    uint8_t pkt[KM001_PKT_LEN];
    size_t n = km001_build_read(KM001_ID_CONFIG, page, pkt);
    km001_submit(d, pkt, n, KM001_TYPE_READ, KM001_ID_CONFIG, page, 1u,
                 KM001_PROBE_REPLY_MS, KM001_PROBE_RETRIES);
}

static void send_offline_chunk(km001_dev_t *d, uint8_t group, uint16_t chunk) {
    uint8_t pkt[KM001_PKT_LEN];
    size_t n = km001_build_offline_req(group, chunk, pkt);
    km001_submit(d, pkt, n, KM001_TYPE_READ, KM001_ID_MEASURE, KM001_SUB_OFFLINE, 1u,
                 KM001_OFFLINE_REPLY_MS, KM001_OFFLINE_TRIES);
}

/* ---- Registration with usb_meter.pex ------------------------------------- */
static int km001_ctrl(void *ctx, uint32_t dev_id, uint32_t cmd,
                      uint32_t arg0, const char *params_json,
                      char *out_json, size_t out_cap);

static void register_meter(km001_dev_t *d) {
    if (d->registered) { return; }
    meter_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.usb_handle    = d->usb_handle;
    desc.vid           = d->vid;
    desc.pid           = d->pid;
    desc.hub_addr      = d->hub_addr;
    desc.hub_port      = d->hub_port;
    desc.is_bootloader = d->is_bootloader;
    desc.groups        = KM001_GROUPS;
    cpy_str(desc.driver_name, sizeof(desc.driver_name), "km001");
    cpy_str(desc.model, sizeof(desc.model), d->model[0] ? d->model : default_model_for(d->vid, d->pid));
    if (d->serial[0]) {
        cpy_str(desc.serial, sizeof(desc.serial), d->serial);
    } else {
        pex_snprintf(desc.serial, sizeof(desc.serial), "KM001_%u", (unsigned)d->usb_handle);
        cpy_str(d->serial, sizeof(d->serial), desc.serial);
    }
    desc.caps = METER_CAP_DPDM | METER_CAP_TEMP | METER_CAP_OFFLINE |
                METER_CAP_RECORD | METER_CAP_RECCFG | METER_CAP_SPEED |
                METER_CAP_COUNTERS | METER_CAP_REGS | METER_CAP_QCTEST;
    desc.v_max_mv    = 24000u;
    desc.i_max_ma    = 5000u;
    desc.p_max_mw    = 120000u;
    desc.rates[0]    = 10u;
    desc.n_rates     = 1u;
    desc.watchdog_ms = 9000u;
    desc.n_channels  = 5u;

    /* 0: vbus (uV -> V) */
    cpy_str(desc.channels[0].id, sizeof(desc.channels[0].id), "vbus");
    cpy_str(desc.channels[0].label, sizeof(desc.channels[0].label), "VBUS");
    cpy_str(desc.channels[0].unit, sizeof(desc.channels[0].unit), "V");
    desc.channels[0].axis       = METER_AXIS_VOLT;
    desc.channels[0].decimals   = 4u;
    desc.channels[0].scale_num  = 1;
    desc.channels[0].scale_den  = 1000000;
    desc.channels[0].color_rgb  = 0xF59E0Bu;
    desc.channels[0].default_on = 1u;

    /* 1: ibus (uA -> A) */
    cpy_str(desc.channels[1].id, sizeof(desc.channels[1].id), "ibus");
    cpy_str(desc.channels[1].label, sizeof(desc.channels[1].label), "IBUS");
    cpy_str(desc.channels[1].unit, sizeof(desc.channels[1].unit), "A");
    desc.channels[1].axis       = METER_AXIS_CURR;
    desc.channels[1].decimals   = 4u;
    desc.channels[1].scale_num  = 1;
    desc.channels[1].scale_den  = 1000000;
    desc.channels[1].color_rgb  = 0x38BDF8u;
    desc.channels[1].default_on = 1u;

    /* 2: dp (mV -> V) */
    cpy_str(desc.channels[2].id, sizeof(desc.channels[2].id), "dp");
    cpy_str(desc.channels[2].label, sizeof(desc.channels[2].label), "D+");
    cpy_str(desc.channels[2].unit, sizeof(desc.channels[2].unit), "V");
    desc.channels[2].axis       = METER_AXIS_VOLT;
    desc.channels[2].decimals   = 3u;
    desc.channels[2].scale_num  = 1;
    desc.channels[2].scale_den  = 1000;
    desc.channels[2].color_rgb  = 0x22C55Eu;
    desc.channels[2].default_on = 0u;

    /* 3: dm (mV -> V) */
    cpy_str(desc.channels[3].id, sizeof(desc.channels[3].id), "dm");
    cpy_str(desc.channels[3].label, sizeof(desc.channels[3].label), "D-");
    cpy_str(desc.channels[3].unit, sizeof(desc.channels[3].unit), "V");
    desc.channels[3].axis       = METER_AXIS_VOLT;
    desc.channels[3].decimals   = 3u;
    desc.channels[3].scale_num  = 1;
    desc.channels[3].scale_den  = 1000;
    desc.channels[3].color_rgb  = 0xA855F7u;
    desc.channels[3].default_on = 0u;

    /* 4: temp (0.1 C -> C) */
    cpy_str(desc.channels[4].id, sizeof(desc.channels[4].id), "temp");
    cpy_str(desc.channels[4].label, sizeof(desc.channels[4].label), "Temp");
    cpy_str(desc.channels[4].unit, sizeof(desc.channels[4].unit), "C");
    desc.channels[4].axis       = METER_AXIS_TEMP;
    desc.channels[4].decimals   = 1u;
    desc.channels[4].scale_num  = 1;
    desc.channels[4].scale_den  = 10;
    desc.channels[4].color_rgb  = 0xEF4444u;
    desc.channels[4].default_on = 0u;

    int id = coord_register(&desc, km001_ctrl, d);
    if (id > 0) {
        d->dev_id = (uint32_t)id;
        d->registered = 1u;
        coord_state(d);
    }
}

/* ---- Job completion notifications ---------------------------------------- */
static void km001_emit_ctrl(uint64_t caller, int32_t rid, const char *json) {
    if (caller != 0u && pex_avail(pex_bus_emit_to)) {
        (void)pex_bus_emit_to(caller, rid, "usb_meter.ctrl_result", json);
        return;
    }
    (void)pex_bus_emit("usb_meter.ctrl_result", json);
}

static void emit_job_event(const km001_dev_t *d, uint64_t caller, int32_t rid,
                           const char *kind, int ok, const char *msg) {
    pex_jw_t w;
    pex_jw_init(&w, s_ev_buf, sizeof(s_ev_buf));
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "serial", d->serial);
    pex_jw_str(&w, "kind", kind);
    pex_jw_bool(&w, "ok", ok);
    if (msg && msg[0]) { pex_jw_str(&w, "message", msg); }
    pex_jw_end(&w);
    if (pex_jw_finish(&w) > 0) { km001_emit_ctrl(caller, rid, s_ev_buf); }
}

static void job_fail(km001_dev_t *d, const char *why) {
    uint8_t was_dl = (d->job.kind == JOB_OFFLINE_GET);
    uint64_t caller = d->job.caller;
    int32_t rid = d->job.rid;
    memset(&d->job, 0, sizeof(d->job));
    emit_job_event(d, caller, rid, was_dl ? "offline_read" : "ctrl", 0, why);
    if (was_dl && d->state == KP_POLL) {
        d->last_keepalive_us = pex_us();
        d->last_frame_us = 0u;
        send_read(d, KM001_ID_MEASURE);
    }
}

static int offline_open_group(km001_dev_t *d, km001_job_t *j) {
    if (j->group >= KM001_GROUPS || !d->groups[j->group].valid) {
        job_fail(d, "no such recording group");
        return 0;
    }
    uint16_t pts = km001_stat_points(&d->groups[j->group]);
    if (pts < 2u) {
        job_fail(d, "recording group is empty");
        return 0;
    }
    if (d->recording && d->have_cfg && d->cfg.active_group == j->group) {
        job_fail(d, "meter is actively recording into that group");
        return 0;
    }
    if (!d->have_cfg || d->cfg.interval_0p1s == 0u) {
        job_fail(d, "meter did not report record interval");
        return 0;
    }
    if (d->dl_mv_ma) {
        pex_free(d->dl_mv_ma);
        d->dl_mv_ma = NULL;
    }
    d->dl_mv_ma = (int16_t *)pex_alloc_long((size_t)pts * 2u * sizeof(int16_t));
    if (!d->dl_mv_ma) {
        job_fail(d, "out of RAM for recording cache");
        return 0;
    }
    d->dl_ready = 0u;
    d->dl_group = j->group;
    d->dl_points = 0u;
    d->dl_interval_ms = (uint32_t)d->cfg.interval_0p1s * 100u;
    j->points = pts;
    j->chunks = km001_offline_chunks(pts);
    j->chunk = 0u;
    j->interval_ms = d->dl_interval_ms;
    memset(&j->acc, 0, sizeof(j->acc));
    return 1;
}

static void job_step(km001_dev_t *d) {
    km001_job_t *j = &d->job;
    if (j->kind == JOB_NONE || d->req.active) { return; }
    uint64_t now = pex_us();
    if (j->not_before_us && now < j->not_before_us) { return; }

    static const uint8_t k_pages[4] = {
        KM001_CFG_PAGE_MAIN, KM001_CFG_PAGE_GROUPS01,
        KM001_CFG_PAGE_GROUPS23, KM001_CFG_PAGE_GROUP4
    };
    if ((j->kind == JOB_OFFLINE_REFRESH || j->need_dir) && j->step < 4u) {
        send_cfg_page(d, k_pages[j->step]);
        return;
    }
    if (j->kind == JOB_OFFLINE_REFRESH) {
        uint64_t caller = j->caller;
        int32_t rid = j->rid;
        memset(&d->job, 0, sizeof(d->job));
        emit_job_event(d, caller, rid, "offline_list", 1, "directory refreshed");
        return;
    }
    if (j->kind == JOB_REGS) {
        if (j->step == 0u) {
            uint8_t pkt[KM001_PKT_LEN];
            size_t len = km001_build_read(KM001_ID_MEASURE, KM001_SUB_REGS, pkt);
            km001_submit(d, pkt, len, KM001_TYPE_READ, KM001_ID_MEASURE, KM001_SUB_REGS, 1u,
                         KM001_PROBE_REPLY_MS, KM001_PROBE_RETRIES);
            return;
        }
        uint64_t caller = j->caller;
        int32_t rid = j->rid;
        memset(&d->job, 0, sizeof(d->job));
        pex_jw_t w;
        pex_jw_init(&w, s_ev_buf, sizeof(s_ev_buf));
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "serial", d->serial);
        pex_jw_str(&w, "kind", "regs");
        pex_jw_str(&w, "chip", "FUSB302B");
        pex_jw_str(&w, "map", "01-10,3C-42");
        pex_jw_hex(&w, "hex", d->regs, KM001_REGS_COUNT);
        pex_jw_end(&w);
        if (pex_jw_finish(&w) > 0) { km001_emit_ctrl(caller, rid, s_ev_buf); }
        return;
    }
    if (j->kind == JOB_CMD) {
        if (j->step == 0u) {
            uint8_t pkt[KM001_PKT_LEN];
            size_t len = km001_build_cmd(j->cmd_id, 1u, (uint8_t)j->cmd_value, pkt);
            km001_submit(d, pkt, len, KM001_TYPE_CMD, j->cmd_id, 1u, 1u,
                         KM001_PROBE_REPLY_MS, KM001_PROBE_RETRIES);
            return;
        }
        /* Re-read group counters so listing agrees with meter */
        j->kind = JOB_OFFLINE_REFRESH;
        j->step = 0u;
        return;
    }
    if (j->kind == JOB_QCTEST) {
        if (j->step == 0u) {
            uint8_t pkt[KM001_PKT_LEN];
            uint16_t cid = 0u;
            uint8_t sub = 1u;
            size_t len = km001_build_qctest(j->qc_op, j->cmd_value, pkt, &cid, &sub);
            if (len == 0u) { job_fail(d, "invalid qctest parameters"); return; }
            j->cmd_id = cid;
            j->cmd_sub = sub;
            km001_submit(d, pkt, len, KM001_TYPE_CMD, cid, sub, 1u,
                         KM001_PROBE_REPLY_MS, KM001_PROBE_RETRIES);
            return;
        }
        d->last_qc_status = j->cmd_status;
        d->last_qc_len = j->reply_len;
        memcpy(d->last_qc_data, j->reply_bytes, j->reply_len);
        d->have_qc = 1u;
        pex_jw_t w;
        pex_jw_init(&w, s_ev_buf, sizeof(s_ev_buf));
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "serial", d->serial);
        pex_jw_str(&w, "kind", "qctest");
        pex_jw_int(&w, "cmd_id", (int64_t)j->cmd_id);
        pex_jw_int(&w, "status", (int64_t)j->cmd_status);
        if (j->reply_len > 0u) { pex_jw_hex(&w, "data", j->reply_bytes, j->reply_len); }
        pex_jw_end(&w);
        uint64_t caller = j->caller;
        int32_t rid = j->rid;
        memset(&d->job, 0, sizeof(d->job));
        if (pex_jw_finish(&w) > 0) { km001_emit_ctrl(caller, rid, s_ev_buf); }
        return;
    }
    if (j->kind == JOB_CONFIG_WRITE) {
        if (j->step == 0u) {
            send_cfg_page(d, KM001_CFG_PAGE_MAIN);
            return;
        }
        if (j->step == 1u && j->set_mask == 0u) {
            j->step = 4u;
        }
        if (j->step == 1u) {
            uint8_t pkt[KM001_PKT_LEN];
            if (km001_build_config_write(j->page0, sizeof(j->page0), &j->want,
                                         j->set_mask, pkt) == 0u) {
                job_fail(d, "invalid settings block");
                return;
            }
            km001_submit(d, pkt, KM001_PKT_LEN, KM001_TYPE_WRITE,
                         KM001_ID_CONFIG, KM001_CFG_PAGE_MAIN, 1u,
                         KM001_PROBE_REPLY_MS, KM001_PROBE_RETRIES);
            return;
        }
        if (j->step == 2u) {
            /* Commit write with 0x31 0xB11D Save */
            uint8_t pkt[KM001_PKT_LEN];
            size_t len = km001_build_cmd(KM001_CMD_SAVE, 1u, 1u, pkt);
            km001_submit(d, pkt, len, KM001_TYPE_CMD, KM001_CMD_SAVE, 1u, 1u,
                         KM001_PROBE_REPLY_MS, KM001_PROBE_RETRIES);
            return;
        }
        if (j->step == 3u) {
            /* Read back after 250 ms commit wait */
            send_cfg_page(d, KM001_CFG_PAGE_MAIN);
            return;
        }
        /* Verify applied */
        int applied = 1;
        if ((j->set_mask & KM001_SET_INTERVAL)    && d->cfg.interval_0p1s != j->want.interval_0p1s) { applied = 0; }
        if ((j->set_mask & KM001_SET_AUTORUN_MA)  && d->cfg.autorun_ma != j->want.autorun_ma)       { applied = 0; }
        if ((j->set_mask & KM001_SET_AUTOSTOP_MA) && d->cfg.autostop_ma != j->want.autostop_ma)     { applied = 0; }
        if ((j->set_mask & KM001_SET_STOPTIME)    && d->cfg.stoptime_10min != j->want.stoptime_10min) { applied = 0; }
        if ((j->set_mask & KM001_SET_FLAGS)       && d->cfg.flags != j->want.flags)                 { applied = 0; }
        if ((j->set_mask & KM001_SET_SPEED)       && d->cfg.speed != j->want.speed)                 { applied = 0; }
        if (!applied) {
            if (++j->verify_tries < KM001_VERIFY_TRIES) {
                j->step = 3u;
                j->not_before_us = pex_us() + KM001_VERIFY_WAIT_US;
                return;
            }
            job_fail(d, "meter did not apply settings write");
            return;
        }
        uint64_t caller = j->caller;
        int32_t rid = j->rid;
        memset(&d->job, 0, sizeof(d->job));
        emit_job_event(d, caller, rid, "record_config", 1, "settings committed");
        return;
    }
    if (j->kind == JOB_OFFLINE_GET) {
        if (j->need_dir) {
            j->need_dir = 0u;
            if (!offline_open_group(d, j)) { return; }
        }
        if (j->chunk >= j->chunks) {
            uint64_t caller = j->caller;
            int32_t rid = j->rid;
            d->dl_ready = 1u;
            memset(&d->job, 0, sizeof(d->job));
            d->last_keepalive_us = pex_us();
            d->last_frame_us = 0u;
            send_read(d, KM001_ID_MEASURE);
            emit_job_event(d, caller, rid, "offline_read", 1, "download complete");
            return;
        }
        send_offline_chunk(d, j->group, j->chunk);
    }
}

static int job_on_report(km001_dev_t *d, const uint8_t *r, size_t n,
                         uint8_t type, uint16_t id, uint8_t sub) {
    km001_job_t *j = &d->job;
    if (j->kind == JOB_NONE || !req_matches(&d->req, type, id, sub)) {
        return 0;
    }
    req_done(d);

    if (j->kind == JOB_REGS) {
        if (km001_parse_regs(r, n, d->regs, sizeof(d->regs)) == (int)KM001_REGS_COUNT) {
            d->have_regs = 1u;
        }
        j->step++;
        return 1;
    }
    if (j->kind == JOB_CMD || j->kind == JOB_QCTEST) {
        j->cmd_status = (n > 6u) ? r[6] : 0xFFu;
        size_t keep = (n > 6u) ? (n - 6u) : 0u;
        if (keep > sizeof(j->reply_bytes)) { keep = sizeof(j->reply_bytes); }
        if (keep > 0u) { memcpy(j->reply_bytes, r + 6, keep); }
        j->reply_len = (uint8_t)keep;
        j->step++;
        return 1;
    }
    if (j->kind == JOB_CONFIG_WRITE) {
        if (j->step == 2u) {
            /* 250 ms commit wait after 0x31 0xB11D Save */
            j->not_before_us = pex_us() + KM001_VERIFY_WAIT_US;
        }
        if (j->step == 0u || j->step == 3u) {
            size_t keep = n < sizeof(j->page0) ? n : sizeof(j->page0);
            memset(j->page0, 0, sizeof(j->page0));
            memcpy(j->page0, r, keep);
            if (km001_parse_config(r, n, &d->cfg) == 0) { d->have_cfg = 1u; }
        }
        j->step++;
        return 1;
    }
    if (j->kind == JOB_OFFLINE_REFRESH || j->need_dir) {
        if (sub == KM001_CFG_PAGE_MAIN) {
            if (km001_parse_config(r, n, &d->cfg) == 0) { d->have_cfg = 1u; }
        } else {
            km001_group_stat_t got[2];
            uint8_t first = 0u;
            int ng = km001_parse_group_stats(r, n, sub, got, &first);
            for (int i = 0; i < ng && (uint32_t)(first + i) < KM001_GROUPS; i++) {
                d->groups[first + i] = got[i];
            }
        }
        j->step++;
        return 1;
    }
    if (j->kind == JOB_OFFLINE_GET) {
        int want = (j->chunk + 1u == j->chunks)
                       ? (int)km001_offline_last_chunk(j->points)
                       : (int)KM001_OFFLINE_PER_CHUNK;
        km001_offline_sample_t smp[KM001_OFFLINE_PER_CHUNK];
        int got = km001_decode_offline_chunk(r, n, want, j->interval_ms, &j->acc, smp);
        if (got < 0) {
            job_fail(d, "malformed offline chunk");
            return 1;
        }
        for (int i = 0; i < got && d->dl_mv_ma && d->dl_points < j->points; i++) {
            d->dl_mv_ma[d->dl_points * 2u + 0u] = (int16_t)(smp[i].vbus_uv / 1000);
            d->dl_mv_ma[d->dl_points * 2u + 1u] = (int16_t)(smp[i].ibus_ua / 1000);
            d->dl_points++;
        }
        j->chunk++;
        return 1;
    }
    return 0;
}

static void enter_poll(km001_dev_t *d) {
    d->state = KP_POLL;
    s_km.diag.last_state = d->state;
    d->streaming = 1u;
    d->last_keepalive_us = pex_us();
    d->last_frame_us = pex_us();
    if (!s_km.cfg_no_reg) { register_meter(d); }
    send_read(d, s_km.cfg_poll_f180 ? KM001_ID_CONFIG : KM001_ID_MEASURE);
}

/* ---- Incoming HID report handler ----------------------------------------- */
static void on_hid_report(km001_dev_t *d, const uint8_t *r, size_t n, uint64_t t_us) {
    d->rx_cnt++;
    d->last_rx_us = pex_us();
    s_km.diag.rx_cnt = d->rx_cnt;
    diag_log_pkt(s_km.diag.rx_log, &s_km.diag.rx_n, d->attach_ms, r, n);
    if (r && n > 0u) {
        size_t cp = n < KM001_PKT_LEN ? n : KM001_PKT_LEN;
        memcpy(s_km.diag.last_rx_full, r, cp);
        s_km.diag.last_rx_len = (uint8_t)cp;
    }
    if (!r || n < 6u || r[0] != KM001_SYNC_IN) { return; }
    uint8_t type = r[2] & 0x3Fu;
    uint16_t id  = (uint16_t)((uint16_t)r[3] | ((uint16_t)r[4] << 8));
    uint8_t sub  = r[5];

    if (d->registered) { coord_heartbeat(d->dev_id); }

    if (job_on_report(d, r, n, type, id, sub)) { return; }
    if (req_matches(&d->req, type, id, sub)) { req_done(d); }

    switch (d->state) {
    case KP_HANDSHAKE:
        if (type == KM001_TYPE_HANDSHAKE && r[3] == d->step) {
            if (d->step == 3u && s_km.cfg_double_hs3 && d->hs3_sent < 2u) {
                d->hs3_sent++;
                send_handshake(d, 3u);
            } else if (d->step == 4u && n >= 14u) {
                km001_decode_serial(&r[6], d->raw_serial);
                km001_clean_serial(d->raw_serial, d->serial, sizeof(d->serial));
                cpy_str(s_km.diag.serial, sizeof(s_km.diag.serial), d->serial);
                pex_log(PEX_LOG_INFO, "km001: connected %s serial=%s", d->model, d->serial);
                if (s_km.cfg_hold_before_hs == 3u) {
                    d->state = KP_HOLD;
                    s_km.diag.last_state = d->state;
                } else if (s_km.cfg_skip_f180) {
                    enter_poll(d);
                } else {
                    d->state = KP_CONFIG;
                    s_km.diag.last_state = d->state;
                    send_read(d, KM001_ID_CONFIG);
                }
            } else {
                uint8_t next = (uint8_t)(d->step + 1u);
                if (next == 3u) { d->hs3_sent = 1u; }
                send_handshake(d, next);
            }
        }
        break;

    case KP_CONFIG:
        if (type == KM001_TYPE_READ && id == KM001_ID_CONFIG) {
            if (km001_parse_config(r, n, &d->cfg) == 0) { d->have_cfg = 1u; }
            enter_poll(d);
        }
        break;

    case KP_POLL: {
        km001_measure_t meas;
        if (km001_parse_measure(r, n, &meas) != 0) { break; }
        if (meas.has_counters) {
            d->live = meas.live_counters;
            d->recording = meas.recording ? 1u : 0u;
            d->rate_idx = meas.rate_idx;
        }
        d->last_frame_us = t_us;
        if (meas.sub == KM001_SUB_STREAM && d->streaming && d->registered) {
            if (d->last_sample_us > 0u && t_us > d->last_sample_us) {
                uint64_t dt_us = t_us - d->last_sample_us;
                if (dt_us < 2000000ull) {
                    /* charge_nah += (i_ua * dt_us) / 3600000; energy_nwh += (p_uw * dt_us) / 3600000 */
                    d->charge_nah += ((int64_t)meas.ibus_ua * (int64_t)dt_us) / 3600000LL;
                    int64_t p_uw = ((int64_t)meas.vbus_uv * (int64_t)meas.ibus_ua) / 1000000LL;
                    d->energy_nwh += (p_uw * (int64_t)dt_us) / 3600000LL;
                }
            }
            d->last_sample_us = t_us;
            meter_sample_t smp;
            memset(&smp, 0, sizeof(smp));
            smp.ts_us     = t_us;
            smp.seq       = d->seq++;
            smp.values[0] = meas.vbus_uv;
            smp.values[1] = meas.ibus_ua;
            smp.values[2] = meas.dp_mv;
            smp.values[3] = meas.dm_mv;
            smp.values[4] = (int32_t)meas.temp_0p1c;
            coord_ingest(d->dev_id, &smp, 1u);
            if ((d->seq % 5u) == 0u) { coord_state(d); }
        }
        break;
    }

    default:
        break;
    }
}

/* ---- Control dispatch from usb_meter.pex --------------------------------- */
static int start_job(km001_dev_t *d, uint8_t kind, char *out, size_t cap) {
    if (s_km.cfg_block_jobs) {
        pex_snprintf(out, cap, "{\"error\":\"blocked\",\"message\":\"KM001 jobs blocked for diag\"}");
        return PEX_EBUSY;
    }
    if (d->state != KP_POLL) {
        pex_snprintf(out, cap, "{\"error\":\"not_ready\",\"message\":\"KM001 not ready\"}");
        return PEX_ESTATE;
    }
    if (d->job.kind != JOB_NONE) {
        pex_snprintf(out, cap, "{\"error\":\"busy\",\"message\":\"KM001 busy with another job\"}");
        return PEX_EBUSY;
    }
    memset(&d->job, 0, sizeof(d->job));
    d->job.kind = kind;
    d->job.caller = pex_avail(pex_bus_caller) ? pex_bus_caller() : 0u;
    d->job.rid    = pex_avail(pex_bus_caller_id) ? pex_bus_caller_id() : 0;
    return PEX_OK;
}

static size_t b64_enc_local(const uint8_t *in, size_t len, char *out, size_t cap) {
    static const char k_b64[65] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t need = ((len + 2u) / 3u) * 4u;
    if (need + 1u > cap) { out[0] = '\0'; return 0u; }
    size_t i = 0, o = 0;
    while (i + 3u <= len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | (uint32_t)in[i + 2];
        out[o++] = k_b64[(v >> 18) & 0x3Fu];
        out[o++] = k_b64[(v >> 12) & 0x3Fu];
        out[o++] = k_b64[(v >> 6) & 0x3Fu];
        out[o++] = k_b64[v & 0x3Fu];
        i += 3u;
    }
    size_t rem = len - i;
    if (rem == 1u) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = k_b64[(v >> 18) & 0x3Fu];
        out[o++] = k_b64[(v >> 12) & 0x3Fu];
        out[o++] = '='; out[o++] = '=';
    } else if (rem == 2u) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = k_b64[(v >> 18) & 0x3Fu];
        out[o++] = k_b64[(v >> 12) & 0x3Fu];
        out[o++] = k_b64[(v >> 6) & 0x3Fu];
        out[o++] = '=';
    }
    out[o] = '\0';
    return o;
}

static void wr_u32_le_k(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu); p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu); p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static int km001_ctrl(void *ctx, uint32_t dev_id, uint32_t cmd,
                      uint32_t arg0, const char *params,
                      char *out, size_t cap) {
    (void)dev_id;
    km001_dev_t *d = (km001_dev_t *)ctx;
    if (!d || !d->in_use) { return PEX_ENOENT; }

    pex_jw_t w;
    switch (cmd) {
    case METER_CMD_START:
        if (d->state != KP_POLL) { return PEX_ESTATE; }
        if (!d->streaming) {
            d->streaming = 1u;
            d->seq = 0u;
            d->last_sample_us = 0u;
        }
        coord_state(d);
        pex_jw_init(&w, out, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_int(&w, "sps", 10);
        pex_jw_end(&w);
        return pex_jw_finish(&w);

    case METER_CMD_STOP:
        d->streaming = 0u;
        coord_state(d);
        pex_jw_init(&w, out, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_end(&w);
        return pex_jw_finish(&w);

    case METER_CMD_SET_RATE:
        /* KM001 fixed 10 Hz host HID stream */
        pex_jw_init(&w, out, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_int(&w, "sps", 10);
        pex_jw_end(&w);
        return pex_jw_finish(&w);

    case METER_CMD_ENERGY_RESET:
        d->energy_nwh = 0;
        d->charge_nah = 0;
        coord_state(d);
        pex_jw_init(&w, out, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_end(&w);
        return pex_jw_finish(&w);

    case METER_CMD_REBOOT:
        return pex_usb_reset_device(d->usb_handle);

    case METER_CMD_READ_REGS: {
        int rc = start_job(d, JOB_REGS, out, cap);
        if (rc != PEX_OK) { return rc; }
        pex_jw_init(&w, out, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "pending", 1);
        pex_jw_str(&w, "chip", "FUSB302B");
        pex_jw_str(&w, "map", "01-10,3C-42");
        if (d->have_regs) { pex_jw_hex(&w, "cached_hex", d->regs, KM001_REGS_COUNT); }
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    case METER_CMD_OFFLINE_LIST: {
        int refresh = 0;
        if (params) { pex_json_bool(params, "refresh", &refresh); }
        if (!s_km.cfg_block_jobs && (refresh || !d->have_cfg) && d->state == KP_POLL && d->job.kind == JOB_NONE) {
            memset(&d->job, 0, sizeof(d->job));
            d->job.kind = JOB_OFFLINE_REFRESH;
            d->job.caller = pex_avail(pex_bus_caller) ? pex_bus_caller() : 0u;
            d->job.rid    = pex_avail(pex_bus_caller_id) ? pex_bus_caller_id() : 0;
        }
        pex_jw_init(&w, out, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "refreshing", d->job.kind == JOB_OFFLINE_REFRESH);
        pex_jw_arr(&w, "groups");
        for (uint8_t g = 0u; g < KM001_GROUPS; g++) {
            uint16_t pts = km001_stat_points(&d->groups[g]);
            if (!d->groups[g].valid || pts < 2u) { continue; }
            pex_jw_obj(&w, NULL);
            pex_jw_int(&w, "group", (int64_t)g);
            pex_jw_int(&w, "points", (int64_t)pts);
            pex_jw_int(&w, "interval_ms", d->have_cfg ? (int64_t)d->cfg.interval_0p1s * 100 : 0);
            pex_jw_int(&w, "duration_s", (int64_t)(d->groups[g].elapsed_0p1s / 10u));
            pex_jw_int(&w, "charge_uah", (int64_t)km001_stat_charge_uah(&d->groups[g]));
            pex_jw_int(&w, "energy_uwh", (int64_t)km001_stat_energy_uwh(&d->groups[g]));
            pex_jw_bool(&w, "active", d->have_cfg && d->cfg.active_group == g);
            pex_jw_bool(&w, "recording", d->recording && d->have_cfg && d->cfg.active_group == g);
            pex_jw_end(&w);
        }
        pex_jw_end(&w);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    case METER_CMD_OFFLINE_READ: {
        int64_t group = 0, cursor = (int64_t)arg0;
        if (params) {
            pex_json_int(params, "group", &group);
            pex_json_int(params, "cursor", &cursor);
        }
        if (group < 0 || group >= (int64_t)KM001_GROUPS) { return PEX_EINVAL; }
        /* If not cached for this group yet, kick off stop-and-wait download */
        if (!d->dl_ready || d->dl_group != (uint8_t)group || !d->dl_mv_ma) {
            int rc = start_job(d, JOB_OFFLINE_GET, out, cap);
            if (rc != PEX_OK) { return rc; }
            d->job.group = (uint8_t)group;
            if (!d->have_cfg) {
                d->job.need_dir = 1u;
            } else if (!offline_open_group(d, &d->job)) {
                return PEX_EINVAL;
            }
            pex_jw_init(&w, out, cap);
            pex_jw_obj(&w, NULL);
            pex_jw_bool(&w, "pending", 1);
            pex_jw_int(&w, "group", group);
            pex_jw_end(&w);
            return pex_jw_finish(&w);
        }
        /* Serve paged compact base64 chunk (2 channels: vbus_uv, ibus_ua; 20 B/pt) */
        uint32_t pos = (cursor < 0) ? 0u : (uint32_t)cursor;
        uint8_t raw[600];
        uint16_t raw_len = 0u, n_pts = 0u;
        uint64_t t0_us = (uint64_t)pos * (uint64_t)d->dl_interval_ms * 1000ull;
        while (pos < d->dl_points && (size_t)raw_len + 20u <= sizeof(raw)) {
            uint64_t ts = (uint64_t)pos * (uint64_t)d->dl_interval_ms * 1000ull;
            int32_t v_uv = (int32_t)d->dl_mv_ma[pos * 2u + 0u] * 1000;
            int32_t i_ua = (int32_t)d->dl_mv_ma[pos * 2u + 1u] * 1000;
            wr_u32_le_k(raw + raw_len + 0u,  (uint32_t)(ts & 0xFFFFFFFFu));
            wr_u32_le_k(raw + raw_len + 4u,  (uint32_t)(ts >> 32));
            wr_u32_le_k(raw + raw_len + 8u,  pos);
            wr_u32_le_k(raw + raw_len + 12u, (uint32_t)v_uv);
            wr_u32_le_k(raw + raw_len + 16u, (uint32_t)i_ua);
            raw_len += 20u;
            n_pts++;
            pos++;
        }
        char b64[820];
        b64_enc_local(raw, raw_len, b64, sizeof(b64));
        pex_jw_init(&w, out, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "source", "meter");
        pex_jw_str(&w, "serial", d->serial);
        pex_jw_int(&w, "group", group);
        pex_jw_int(&w, "n_ch", 2);
        pex_jw_int(&w, "stride", 20);
        pex_jw_int(&w, "t0_us", (int64_t)t0_us);
        pex_jw_int(&w, "n", (int64_t)n_pts);
        pex_jw_int(&w, "total", (int64_t)d->dl_points);
        pex_jw_int(&w, "cursor_next", pos >= d->dl_points ? 0 : (int64_t)pos);
        pex_jw_bool(&w, "done", pos >= d->dl_points);
        pex_jw_str(&w, "b64", b64);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    case METER_CMD_RECORD_CTRL: {
        char cmd_s[24] = "", action[24] = "";
        if (params) {
            pex_json_str(params, "cmd", cmd_s, sizeof(cmd_s));
            pex_json_str(params, "action", action, sizeof(action));
        }
        const char *op = action[0] ? action : cmd_s;
        if (strcmp(op, "counters") == 0) {
            pex_jw_init(&w, out, cap);
            pex_jw_obj(&w, NULL);
            pex_jw_bool(&w, "recording", d->recording);
            pex_jw_int(&w, "active_group", d->have_cfg ? (int64_t)d->cfg.active_group : 0);
            pex_jw_int(&w, "speed", d->have_cfg ? (int64_t)d->cfg.speed : 0);
            pex_jw_int(&w, "points", (int64_t)km001_stat_points(&d->live));
            pex_jw_int(&w, "duration_s", (int64_t)(d->live.elapsed_0p1s / 10u));
            pex_jw_int(&w, "charge_uah", (int64_t)km001_stat_charge_uah(&d->live));
            pex_jw_int(&w, "energy_uwh", (int64_t)km001_stat_energy_uwh(&d->live));
            pex_jw_end(&w);
            return pex_jw_finish(&w);
        }
        if (strcmp(op, "counters_refresh") == 0) {
            int rc = start_job(d, JOB_OFFLINE_REFRESH, out, cap);
            if (rc != PEX_OK) { return rc; }
            pex_snprintf(out, cap, "{\"pending\":true,\"action\":\"counters_refresh\"}");
            return (int)strlen(out);
        }
        if (strcmp(op, "record_start") == 0 || strcmp(op, "record_stop") == 0 ||
            strcmp(op, "record_clear") == 0 || strcmp(op, "counters_reset") == 0) {
            int64_t grp = -1;
            int all = 0;
            if (params) {
                pex_json_int(params, "group", &grp);
                pex_json_bool(params, "all", &all);
            }
            if (strcmp(op, "record_stop") == 0 && !d->recording) {
                pex_snprintf(out, cap, "{\"ok\":true,\"recording\":false}");
                return (int)strlen(out);
            }
            int rc = start_job(d, JOB_CMD, out, cap);
            if (rc != PEX_OK) { return rc; }
            if (strcmp(op, "record_start") == 0 || strcmp(op, "record_stop") == 0) {
                d->job.cmd_id = KM001_CMD_REC_START;
                d->job.cmd_value = (uint16_t)((grp >= 0 && grp < 5) ? grp : (d->have_cfg ? d->cfg.active_group : 0));
            } else if (all) {
                d->job.cmd_id = KM001_CMD_REC_CLEAR_ALL;
                d->job.cmd_value = 1u;
            } else {
                d->job.cmd_id = KM001_CMD_REC_CLEAR;
                d->job.cmd_value = (uint16_t)((grp >= 0 && grp < 5) ? grp : 0);
            }
            cpy_str(d->job.cmd_name, sizeof(d->job.cmd_name), op);
            pex_snprintf(out, cap, "{\"pending\":true,\"action\":\"%s\"}", op);
            return (int)strlen(out);
        }
        if (strcmp(op, "record_config") == 0 || strcmp(op, "speed") == 0) {
            int rc = start_job(d, JOB_CONFIG_WRITE, out, cap);
            if (rc != PEX_OK) { return rc; }
            int64_t iv = 0;
            if (params) {
                if (pex_json_int(params, "interval_ms", &iv) && iv >= 100) {
                    d->job.want.interval_0p1s = (uint16_t)(iv / 100);
                    d->job.set_mask |= KM001_SET_INTERVAL;
                }
                if (pex_json_int(params, "autorun_ma", &iv) && iv >= 0) {
                    d->job.want.autorun_ma = (uint16_t)iv;
                    d->job.set_mask |= KM001_SET_AUTORUN_MA;
                }
                if (pex_json_int(params, "autostop_ma", &iv) && iv >= 0) {
                    d->job.want.autostop_ma = (uint16_t)iv;
                    d->job.set_mask |= KM001_SET_AUTOSTOP_MA;
                }
                if (pex_json_int(params, "stoptime_min", &iv) && iv >= 0) {
                    d->job.want.stoptime_10min = (uint16_t)(iv / 10);
                    d->job.set_mask |= KM001_SET_STOPTIME;
                }
                if (pex_json_int(params, "flags", &iv) && iv >= 0) {
                    d->job.want.flags = (uint8_t)iv;
                    d->job.set_mask |= KM001_SET_FLAGS;
                }
                if (pex_json_int(params, "speed", &iv) && iv >= 0 && iv <= 3) {
                    d->job.want.speed = (uint8_t)iv;
                    d->job.set_mask |= KM001_SET_SPEED;
                }
            }
            pex_snprintf(out, cap, "{\"pending\":true,\"action\":\"%s\",\"mask\":%u}",
                         op, (unsigned)d->job.set_mask);
            return (int)strlen(out);
        }
        return PEX_EINVAL;
    }

    case METER_CMD_QCTEST: {
        char sub[16] = "", proto[16] = "";
        int64_t val = 0;
        if (params) {
            pex_json_str(params, "action", sub, sizeof(sub));
            if (!sub[0]) { pex_json_str(params, "sub", sub, sizeof(sub)); }
            pex_json_str(params, "proto", proto, sizeof(proto));
            pex_json_int(params, "value", &val);
        }
        uint8_t qc_op = 0u;
        uint16_t qc_val = (uint16_t)val;
        if (strcmp(sub, "select") == 0) {
            qc_op = KM001_QC_OP_SELECT;
            if (strcmp(proto, "QC2") == 0 || strcmp(proto, "qc2") == 0)      { qc_val = KM001_QC_PROTO_QC2; }
            else if (strcmp(proto, "QC3") == 0 || strcmp(proto, "qc3") == 0) { qc_val = KM001_QC_PROTO_QC3; }
            else if (strcmp(proto, "FCP") == 0 || strcmp(proto, "fcp") == 0) { qc_val = KM001_QC_PROTO_FCP; }
            else if (strcmp(proto, "AFC") == 0 || strcmp(proto, "afc") == 0) { qc_val = KM001_QC_PROTO_AFC; }
            else if (strcmp(proto, "SCP") == 0 || strcmp(proto, "scp") == 0) { qc_val = KM001_QC_PROTO_SCP; }
            if (qc_val < 1u || qc_val > 5u) { return PEX_EINVAL; }
        } else if (strcmp(sub, "pollsel") == 0) { qc_op = KM001_QC_OP_POLLSEL; }
        else if (strcmp(sub, "trigger") == 0)   { qc_op = KM001_QC_OP_TRIGGER; }
        else if (strcmp(sub, "poll") == 0)      { qc_op = KM001_QC_OP_POLL; }
        else if (strcmp(sub, "volt") == 0)      { qc_op = KM001_QC_OP_VOLT; }
        else if (strcmp(sub, "auto") == 0)      { qc_op = KM001_QC_OP_AUTO; }
        else if (strcmp(sub, "exit") == 0)      { qc_op = KM001_QC_OP_EXIT; }
        else { return PEX_EINVAL; }

        int rc = start_job(d, JOB_QCTEST, out, cap);
        if (rc != PEX_OK) { return rc; }
        d->job.qc_op = qc_op;
        d->job.cmd_value = qc_val;
        pex_jw_init(&w, out, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "pending", 1);
        pex_jw_str(&w, "action", sub);
        pex_jw_int(&w, "value", (int64_t)qc_val);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    default:
        return PEX_ENOTSUP;
    }
}

/* ---- USB attach / detach & event callbacks ------------------------------- */
static void start_hid_stream_and_hs(km001_dev_t *d) {
    if (s_km.cfg_hold_before_hs == 1u) {
        d->state = KP_HOLD;
        s_km.diag.last_state = d->state;
        return;
    }
    if (!s_km.cfg_single_in) {
        uintptr_t tag = TAG_MK(TAG_INTR_IN, km001_slot_idx(d));
        (void)pex_usb_intr_stream(d->usb_handle, d->ep_in, KM001_PKT_LEN, 1, tag);
    }
    if (s_km.cfg_hold_before_hs == 2u) {
        d->state = KP_HOLD;
        s_km.diag.last_state = d->state;
        return;
    }
    d->state = KP_HANDSHAKE;
    s_km.diag.last_state = d->state;
    d->hs3_sent = 0u;
    send_handshake(d, 2u);
}

static uint8_t s_hid_desc_buf[64];

static void begin_set_idle_or_hs(km001_dev_t *d) {
    if (s_km.cfg_set_idle) {
        pex_usb_setup_t setup;
        setup.bmRequestType = 0x21u; /* Host->Dev, Class, Interface */
        setup.bRequest      = 0x0Au; /* HID SET_IDLE */
        setup.wValue        = 0x0000u; /* duration=0 (indefinite), report_id=0 */
        setup.wIndex        = (uint16_t)d->itf_num;
        setup.wLength       = 0u;
        int slot = km001_slot_idx(d);
        if (pex_usb_control_xfer(d->usb_handle, &setup, NULL, 200u, TAG_MK(TAG_SET_IDLE, slot)) == PEX_USB_OK) {
            d->state = KP_SET_IDLE;
            s_km.diag.last_state = d->state;
            d->str_deadline_ms = pex_ms() + 300u;
            return;
        }
    }
    start_hid_stream_and_hs(d);
}

static void begin_handshake(km001_dev_t *d) {
    if (strcmp(d->mfr, "BOOT") == 0) {
        d->is_bootloader = 1u;
        d->state = KP_BOOTLOADER;
        s_km.diag.last_state = d->state;
        register_meter(d);
        return;
    }
    if (s_km.cfg_get_hid_desc) {
        pex_usb_setup_t setup;
        setup.bmRequestType = 0x81u; /* Dev->Host, Standard, Interface */
        setup.bRequest      = 0x06u; /* GET_DESCRIPTOR */
        setup.wValue        = 0x2200u; /* HID Report Descriptor */
        setup.wIndex        = (uint16_t)d->itf_num;
        setup.wLength       = sizeof(s_hid_desc_buf);
        int slot = km001_slot_idx(d);
        if (pex_usb_control_xfer(d->usb_handle, &setup, s_hid_desc_buf, 300u, TAG_MK(TAG_HID_DESC, slot)) == PEX_USB_OK) {
            d->state = KP_HID_DESC;
            s_km.diag.last_state = d->state;
            d->str_deadline_ms = pex_ms() + 400u;
            return;
        }
    }
    begin_set_idle_or_hs(d);
}

static void detach_slot(km001_dev_t *d, uint8_t reason) {
    if (!d->in_use) { return; }
    s_km.diag.detaches++;
    s_km.diag.last_uptime_ms = pex_ms() - d->attach_ms;
    s_km.diag.last_state = d->state;
    s_km.last_dead = s_km.diag;
    if (d->usb_handle != 0u) {
        (void)pex_usb_intr_stream(d->usb_handle, d->ep_in, KM001_PKT_LEN, 0,
                                  TAG_MK(TAG_INTR_IN, km001_slot_idx(d)));
        (void)pex_usb_release_interface(d->usb_handle, d->itf_num);
    }
    if (d->registered) {
        coord_unregister(d->dev_id, reason);
        d->registered = 0u;
    }
    if (d->dl_mv_ma) {
        pex_free(d->dl_mv_ma);
        d->dl_mv_ma = NULL;
    }
    memset(d, 0, sizeof(*d));
}

static void attach_device(const pex_usb_dev_info_t *info) {
    if (!info || !is_km001_vid_pid(info->vid, info->pid)) { return; }
    for (uint32_t i = 0; i < KM001_MAX_SLOTS; i++) {
        if (s_km.devs[i].in_use && s_km.devs[i].usb_handle == info->handle) { return; }
    }
    km001_dev_t *d = NULL;
    for (uint32_t i = 0; i < KM001_MAX_SLOTS; i++) {
        if (!s_km.devs[i].in_use) { d = &s_km.devs[i]; break; }
    }
    if (!d) { return; }

    memset(d, 0, sizeof(*d));
    d->in_use     = 1u;
    d->usb_handle = info->handle;
    d->vid        = info->vid;
    d->pid        = info->pid;
    d->hub_addr   = info->hub_addr;
    d->hub_port   = info->hub_port;
    d->idx_mfr    = info->idx_mfr;
    d->idx_prod   = info->idx_prod;
    d->attach_ms  = pex_ms();
    cpy_str(d->model, sizeof(d->model), default_model_for(info->vid, info->pid));

    uint8_t cfg[256];
    int clen = pex_usb_get_config_desc(info->handle, cfg, sizeof(cfg));
    if (clen > 0) {
        parse_hid_endpoints(cfg, (size_t)clen, &d->itf_num, &d->ep_in, &d->ep_out,
                            &d->ep_in_int, &d->ep_out_int);
    } else {
        d->itf_num = 0u;
        d->ep_in = 0x81u;
        d->ep_out = 0u;
    }
    s_km.diag.attaches++;
    s_km.diag.vid        = d->vid;
    s_km.diag.pid        = d->pid;
    s_km.diag.itf_num    = d->itf_num;
    s_km.diag.ep_in      = d->ep_in;
    s_km.diag.ep_out     = d->ep_out;
    s_km.diag.ep_in_int  = d->ep_in_int;
    s_km.diag.ep_out_int = d->ep_out_int;
    s_km.diag.tx_cnt     = 0u;
    s_km.diag.rx_cnt     = 0u;
    s_km.diag.tx_n       = 0u;
    s_km.diag.rx_n       = 0u;
    s_km.diag.set_idle_rc = -1;
    s_km.diag.mfr[0]     = '\0';
    s_km.diag.prod[0]    = '\0';
    s_km.diag.serial[0]  = '\0';
    cpy_str(s_km.diag.model, sizeof(s_km.diag.model), d->model);
    if (pex_usb_claim_interface(info->handle, d->itf_num) != PEX_USB_OK) {
        pex_log(PEX_LOG_WARN, "km001: claim_interface(%u) failed for handle %u",
                (unsigned)d->itf_num, (unsigned)info->handle);
        memset(d, 0, sizeof(*d));
        return;
    }

    int slot = km001_slot_idx(d);
    if (d->idx_mfr != 0u &&
        pex_usb_get_string(d->usb_handle, d->idx_mfr, 0x0409u, TAG_MK(TAG_STR_MFR, slot)) == PEX_USB_OK) {
        d->state = KP_STR_MFR;
        d->str_deadline_ms = pex_ms() + 1000u;
    } else if (d->idx_prod != 0u &&
               pex_usb_get_string(d->usb_handle, d->idx_prod, 0x0409u, TAG_MK(TAG_STR_PROD, slot)) == PEX_USB_OK) {
        d->state = KP_STR_PROD;
        d->str_deadline_ms = pex_ms() + 1000u;
    } else {
        begin_handshake(d);
    }
}

static void on_usb_ev(const pex_usb_event_t *ev, const uint8_t *data, void *arg) {
    (void)arg;
    if (!ev || !s_km.running) { return; }

    if (ev->kind == PEX_USB_EV_ATTACH) {
        pex_usb_dev_info_t info;
        memset(&info, 0, sizeof(info));
        if (pex_usb_dev_info(ev->dev_handle, &info) == PEX_USB_OK) {
            attach_device(&info);
        }
        return;
    }
    if (ev->kind == PEX_USB_EV_DETACH) {
        for (uint32_t i = 0; i < KM001_MAX_SLOTS; i++) {
            if (s_km.devs[i].in_use && s_km.devs[i].usb_handle == ev->dev_handle) {
                detach_slot(&s_km.devs[i], METER_DETACH_UNPLUG);
            }
        }
        return;
    }

    uint8_t slot = TAG_SLOT(ev->tag);
    uint8_t kind = TAG_KIND(ev->tag);
    if (slot >= KM001_MAX_SLOTS || !s_km.devs[slot].in_use ||
        s_km.devs[slot].usb_handle != ev->dev_handle) {
        return;
    }
    km001_dev_t *d = &s_km.devs[slot];

    if (ev->kind == PEX_USB_EV_CTRL_DONE && kind == TAG_STR_MFR) {
        if (ev->status == PEX_USB_OK && data && ev->actual_len > 0u) {
            copy_usb_str_utf8(data, ev->actual_len, d->mfr, sizeof(d->mfr));
            cpy_str(s_km.diag.mfr, sizeof(s_km.diag.mfr), d->mfr);
        }
        if (d->idx_prod != 0u &&
            pex_usb_get_string(d->usb_handle, d->idx_prod, 0x0409u, TAG_MK(TAG_STR_PROD, slot)) == PEX_USB_OK) {
            d->state = KP_STR_PROD;
            s_km.diag.last_state = d->state;
            d->str_deadline_ms = pex_ms() + 1000u;
        } else {
            begin_handshake(d);
        }
        return;
    }
    if (ev->kind == PEX_USB_EV_CTRL_DONE && kind == TAG_STR_PROD) {
        if (ev->status == PEX_USB_OK && data && ev->actual_len > 0u) {
            copy_usb_str_utf8(data, ev->actual_len, d->prod, sizeof(d->prod));
            cpy_str(s_km.diag.prod, sizeof(s_km.diag.prod), d->prod);
            normalize_model_string(d->prod, d->vid, d->pid, d->model, sizeof(d->model));
            cpy_str(s_km.diag.model, sizeof(s_km.diag.model), d->model);
        }
        begin_handshake(d);
        return;
    }
    if (ev->kind == PEX_USB_EV_CTRL_DONE && kind == TAG_HID_DESC) {
        if (d->state == KP_HID_DESC) {
            begin_set_idle_or_hs(d);
        }
        return;
    }
    if (ev->kind == PEX_USB_EV_CTRL_DONE && kind == TAG_SET_IDLE) {
        if (d->state == KP_SET_IDLE) {
            s_km.diag.set_idle_rc = (int8_t)ev->status;
            start_hid_stream_and_hs(d);
        }
        return;
    }
    if (ev->kind == PEX_USB_EV_XFER_DONE && kind == TAG_INTR_IN) {
        d->in_inflight = 0u;
        if (ev->status == PEX_USB_OK && data && ev->actual_len > 0u) {
            uint64_t ts = ev->timestamp_us ? ev->timestamp_us : pex_us();
            on_hid_report(d, data, ev->actual_len, ts);
        }
    }
}

/* ---- Cooperative tick (25 ms) -------------------------------------------- */
static int km001_tick(void *arg) {
    (void)arg;
    if (!s_km.running) { return PEX_TASK_DONE; }

    uint32_t now_ms = pex_ms();
    uint64_t now_u  = pex_us();

    for (uint32_t i = 0; i < KM001_MAX_SLOTS; i++) {
        km001_dev_t *d = &s_km.devs[i];
        if (!d->in_use) { continue; }

        /* String / SET_IDLE fetch timeout fallback */
        if ((d->state == KP_STR_MFR || d->state == KP_STR_PROD) &&
            (int32_t)(now_ms - d->str_deadline_ms) >= 0) {
            begin_handshake(d);
            continue;
        }
        if (d->state == KP_HID_DESC && (int32_t)(now_ms - d->str_deadline_ms) >= 0) {
            begin_set_idle_or_hs(d);
            continue;
        }
        if (d->state == KP_SET_IDLE && (int32_t)(now_ms - d->str_deadline_ms) >= 0) {
            s_km.diag.set_idle_rc = -2;
            start_hid_stream_and_hs(d);
            continue;
        }
        if (d->state == KP_IDLE || d->state == KP_STOPPED || d->state == KP_BOOTLOADER || d->state == KP_HOLD) {
            continue;
        }

        /* Keepalive / periodic poll + 1 s stall recovery (paused while a multi-step job runs) */
        if (d->state == KP_POLL && s_km.cfg_single_in && !d->in_inflight) {
            if (s_km.cfg_in_delay_ms == 0u || d->last_rx_us == 0u ||
                (now_u > d->last_rx_us &&
                 (now_u - d->last_rx_us) >= (uint64_t)s_km.cfg_in_delay_ms * 1000ull)) {
                arm_single_in(d);
            }
        }
        if (d->state == KP_POLL && d->job.kind == JOB_NONE) {
            uint64_t poll_us = s_km.cfg_poll_ms ? (uint64_t)s_km.cfg_poll_ms * 1000ull : KM001_KEEPALIVE_US;
            uint16_t pid_q = s_km.cfg_poll_f180 ? KM001_ID_CONFIG : KM001_ID_MEASURE;
            if (now_u > d->last_keepalive_us && (now_u - d->last_keepalive_us) >= poll_us) {
                d->last_keepalive_us = now_u;
                send_read(d, pid_q);
                continue;
            } else if (!s_km.cfg_poll_f180 && d->last_frame_us && now_u > d->last_frame_us &&
                       (now_u - d->last_frame_us) > KM001_STREAM_STALL_US) {
                d->last_frame_us = 0u;
                d->last_keepalive_us = now_u;
                send_read(d, KM001_ID_MEASURE);
                continue;
            }
        }

        /* Retry outstanding request as itself */
        if (d->req.active && now_u > d->req.sent_us &&
            (now_u - d->req.sent_us) > (uint64_t)d->req.timeout_ms * 1000ull) {
            if (d->req.tries >= d->req.max_tries) {
                d->req.active = 0u;
                if (d->job.kind != JOB_NONE) {
                    job_fail(d, "meter stopped answering");
                    continue;
                }
                if (d->state == KP_CONFIG) {
                    pex_log(PEX_LOG_WARN, "km001: config 0xF180 timed out, entering poll anyway");
                    enter_poll(d);
                    continue;
                }
                pex_log(PEX_LOG_WARN, "km001: no reply after %u tries in state %u",
                        (unsigned)d->req.tries, (unsigned)d->state);
                d->state = KP_STOPPED;
                s_km.diag.last_state = d->state;
                continue;
            }
            d->req.tries++;
            d->req.sent_us = now_u;
            (void)km001_send_pkt(d, d->req.pkt);
            continue;
        }

        job_step(d);
    }

    return PEX_TASK_AGAIN;
}

static int op_km001_diag(void *ctx, const char *params, char *out, size_t cap) {
    (void)ctx;
    if (params && params[0]) {
        int bv = 0;
        int64_t iv = 0;
        if (pex_json_bool(params, "skip_cfg", &bv))       { s_km.cfg_skip_f180 = (uint8_t)(bv != 0); }
        else if (pex_json_int(params, "skip_cfg", &iv))   { s_km.cfg_skip_f180 = (uint8_t)(iv != 0); }
        if (pex_json_bool(params, "set_idle", &bv))       { s_km.cfg_set_idle = (uint8_t)(bv != 0); }
        else if (pex_json_int(params, "set_idle", &iv))   { s_km.cfg_set_idle = (uint8_t)(iv != 0); }
        if (pex_json_bool(params, "double_hs3", &bv))     { s_km.cfg_double_hs3 = (uint8_t)(bv != 0); }
        else if (pex_json_int(params, "double_hs3", &iv)) { s_km.cfg_double_hs3 = (uint8_t)(iv != 0); }
        if (pex_json_bool(params, "hold_before_hs", &bv))       { s_km.cfg_hold_before_hs = (uint8_t)(bv ? 1u : 0u); }
        else if (pex_json_int(params, "hold_before_hs", &iv))   { s_km.cfg_hold_before_hs = (uint8_t)(iv & 0xFF); }
        if (pex_json_bool(params, "block_jobs", &bv))           { s_km.cfg_block_jobs = (uint8_t)(bv != 0); }
        else if (pex_json_int(params, "block_jobs", &iv))       { s_km.cfg_block_jobs = (uint8_t)(iv != 0); }
        if (pex_json_bool(params, "no_reg", &bv))               { s_km.cfg_no_reg = (uint8_t)(bv != 0); }
        else if (pex_json_int(params, "no_reg", &iv))           { s_km.cfg_no_reg = (uint8_t)(iv != 0); }
        if (pex_json_bool(params, "get_hid_desc", &bv))         { s_km.cfg_get_hid_desc = (uint8_t)(bv != 0); }
        else if (pex_json_int(params, "get_hid_desc", &iv))     { s_km.cfg_get_hid_desc = (uint8_t)(iv != 0); }
        if (pex_json_bool(params, "force_ep0", &bv))            { s_km.cfg_force_ep0 = (uint8_t)(bv != 0); }
        else if (pex_json_int(params, "force_ep0", &iv))        { s_km.cfg_force_ep0 = (uint8_t)(iv != 0); }
        if (pex_json_bool(params, "poll_f180", &bv))            { s_km.cfg_poll_f180 = (uint8_t)(bv != 0); }
        else if (pex_json_int(params, "poll_f180", &iv))        { s_km.cfg_poll_f180 = (uint8_t)(iv != 0); }
        if (pex_json_bool(params, "single_in", &bv))            { s_km.cfg_single_in = (uint8_t)(bv != 0); }
        else if (pex_json_int(params, "single_in", &iv))        { s_km.cfg_single_in = (uint8_t)(iv != 0); }
        if (pex_json_int(params, "poll_ms", &iv) && iv >= 0 && iv <= 60000) {
            s_km.cfg_poll_ms = (uint32_t)iv;
        }
        if (pex_json_int(params, "in_delay_ms", &iv) && iv >= 0 && iv <= 5000) {
            s_km.cfg_in_delay_ms = (uint32_t)iv;
        }
        int kick = 0;
        if (pex_json_bool(params, "kick", &kick) && kick) {
            for (uint32_t i = 0; i < KM001_MAX_SLOTS; i++) {
                if (s_km.devs[i].in_use && s_km.devs[i].state == KP_HOLD) {
                    if (s_km.devs[i].serial[0]) {
                        if (s_km.cfg_single_in) {
                            (void)pex_usb_intr_stream(s_km.devs[i].usb_handle, s_km.devs[i].ep_in,
                                                      KM001_PKT_LEN, 0, TAG_MK(TAG_INTR_IN, i));
                        }
                        enter_poll(&s_km.devs[i]);
                    } else {
                        if (s_km.cfg_hold_before_hs == 1u || s_km.cfg_hold_before_hs == 2u) {
                            s_km.cfg_hold_before_hs = 0u;
                        }
                        start_hid_stream_and_hs(&s_km.devs[i]);
                    }
                }
            }
        }
    }
    int want_dead = 0;
    if (params && params[0]) { (void)pex_json_bool(params, "dead", &want_dead); }
    const km001_diag_t *g = (want_dead && s_km.last_dead.attaches > 0u) ? &s_km.last_dead : &s_km.diag;
    pex_jw_t w;
    pex_jw_init(&w, out, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "attaches", (int64_t)g->attaches);
    pex_jw_int(&w, "detaches", (int64_t)g->detaches);
    pex_jw_int(&w, "last_uptime_ms", (int64_t)g->last_uptime_ms);
    pex_jw_int(&w, "last_state", (int64_t)g->last_state);
    pex_jw_int(&w, "vid", (int64_t)g->vid);
    pex_jw_int(&w, "pid", (int64_t)g->pid);
    pex_jw_int(&w, "itf", (int64_t)g->itf_num);
    pex_jw_int(&w, "ep_in", (int64_t)g->ep_in);
    pex_jw_int(&w, "ep_out", (int64_t)g->ep_out);
    pex_jw_int(&w, "ep_in_int", (int64_t)g->ep_in_int);
    pex_jw_int(&w, "ep_out_int", (int64_t)g->ep_out_int);
    pex_jw_int(&w, "set_idle_rc", (int64_t)g->set_idle_rc);
    pex_jw_int(&w, "tx_cnt", (int64_t)g->tx_cnt);
    pex_jw_int(&w, "rx_cnt", (int64_t)g->rx_cnt);
    pex_jw_str(&w, "mfr", g->mfr);
    pex_jw_str(&w, "prod", g->prod);
    pex_jw_str(&w, "model", g->model);
    pex_jw_str(&w, "serial", g->serial);
    pex_jw_obj(&w, "cfg");
    pex_jw_bool(&w, "skip_cfg", s_km.cfg_skip_f180);
    pex_jw_bool(&w, "set_idle", s_km.cfg_set_idle);
    pex_jw_bool(&w, "double_hs3", s_km.cfg_double_hs3);
    pex_jw_bool(&w, "hold_before_hs", s_km.cfg_hold_before_hs);
    pex_jw_bool(&w, "single_in", s_km.cfg_single_in);
    pex_jw_int(&w, "poll_ms", (int64_t)s_km.cfg_poll_ms);
    pex_jw_int(&w, "in_delay_ms", (int64_t)s_km.cfg_in_delay_ms);
    pex_jw_end(&w);
    if (g->last_rx_len > 0u) {
        pex_jw_hex(&w, "last_rx_full", g->last_rx_full, g->last_rx_len);
    }
    pex_jw_arr(&w, "tx");
    uint32_t ntx = g->tx_n < KM001_DIAG_RING ? g->tx_n : KM001_DIAG_RING;
    uint32_t stx = g->tx_n >= KM001_DIAG_RING ? (g->tx_n % KM001_DIAG_RING) : 0u;
    for (uint32_t i = 0u; i < ntx; i++) {
        const km001_pkt_log_t *e = &g->tx_log[(stx + i) % KM001_DIAG_RING];
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "ms", (int64_t)e->rel_ms);
        pex_jw_int(&w, "n", (int64_t)e->len);
        pex_jw_hex(&w, "h", e->data, e->len < 12u ? e->len : 12u);
        pex_jw_end(&w);
    }
    pex_jw_end(&w);
    pex_jw_arr(&w, "rx");
    uint32_t nrx = g->rx_n < KM001_DIAG_RING ? g->rx_n : KM001_DIAG_RING;
    uint32_t srx = g->rx_n >= KM001_DIAG_RING ? (g->rx_n % KM001_DIAG_RING) : 0u;
    for (uint32_t i = 0u; i < nrx; i++) {
        const km001_pkt_log_t *e = &g->rx_log[(srx + i) % KM001_DIAG_RING];
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "ms", (int64_t)e->rel_ms);
        pex_jw_int(&w, "n", (int64_t)e->len);
        pex_jw_hex(&w, "h", e->data, e->len < 12u ? e->len : 12u);
        pex_jw_end(&w);
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static void km001_shutdown(void) {
    s_km.running = 0u;
    if (s_km.tick_task > 0) {
        pex_sched_cancel(s_km.tick_task);
        s_km.tick_task = 0;
    }
    if (s_km.usb_listener >= 0) {
        pex_usb_unlisten(s_km.usb_listener);
        s_km.usb_listener = -1;
    }
    for (uint32_t i = 0; i < KM001_MAX_SLOTS; i++) {
        if (s_km.devs[i].in_use) {
            detach_slot(&s_km.devs[i], METER_DETACH_DRIVER_STOP);
        }
    }
    coord_unbind();
}

int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host; (void)arg;
    switch (reason) {
    case PEX_INIT:
        memset(&s_km, 0, sizeof(s_km));
        s_km.usb_listener     = -1;
        s_km.cfg_skip_f180    = 0u;
        s_km.cfg_set_idle     = 0u;
        s_km.cfg_double_hs3   = 0u;
        s_km.cfg_hold_before_hs = 0u;
        s_km.cfg_block_jobs   = 0u;
        s_km.cfg_no_reg       = 0u;
        s_km.cfg_get_hid_desc = 0u;
        s_km.cfg_force_ep0    = 0u;
        s_km.cfg_poll_f180    = 0u;
        s_km.cfg_single_in    = 0u;
        s_km.cfg_poll_ms      = 0u;
        s_km.cfg_in_delay_ms  = 0u;
        if (pex_avail(pex_bus_declare_events)) {
            static const pex_ev_desc_t k_evs[] = {
                { "usb_meter.ctrl_result", PEX_EV_RPC, 0u },
            };
            (void)pex_bus_declare_events(k_evs, 1u);
        }
        return PEX_OK;

    case PEX_APP_RUN:
        s_km.running = 1u;
        (void)pex_bus_op("km001.diag", op_km001_diag, NULL);
        coord_bind();
        s_km.usb_listener = pex_usb_listen(0u, 0u, on_usb_ev, NULL);
        {
            pex_usb_dev_info_t list[16];
            int n = pex_usb_list(list, 16u);
            for (int i = 0; i < n; i++) {
                attach_device(&list[i]);
            }
        }
        s_km.tick_task = pex_sched_every(KM001_TICK_MS, km001_tick, NULL);
        if (s_km.tick_task <= 0) {
            km001_shutdown();
            return s_km.tick_task;
        }
        pex_log(PEX_LOG_INFO, "km001: driver running");
        return PEX_OK;

    case PEX_APP_STOP:
    case PEX_DEINIT:
        km001_shutdown();
        return PEX_OK;

    default:
        return PEX_OK;
    }
}

/* KM003C USB Power Meter Driver PEX Module (km003c.pex).
 *
 * Strictly non-blocking cooperative state machine built exclusively on PEX
 * Group 20 (pex_usb_*), integrating with usb_meter.pex via pex_find("usb_meter")
 * + pex_sym("meter_coord_api").
 *
 * Features:
 *   - VID:PID 0x5FC9:0x0063 matching with num_itf + product string ("BOOT")
 *     bootloader detection BEFORE sending any app handshake.
 *   - Full handshake: CONNECT (0x02) -> MEMORY_READ (DEVICE_INFO, FIRMWARE,
 *     CALIBRATION, HARDWARE_ID) with exact trailing ZLP drain on 64-byte
 *     Bulk IN multiples -> STREAMING_AUTH (0x4C) -> GET_DATA SETTINGS ->
 *     STOP_GRAPH.
 *   - Live streaming at 2 / 10 / 50 / 1000 SPS, 6 channels (vbus, ibus, dp,
 *     dm, cc1, cc2), exact 128-bit integer energy/charge integration, and
 *     zero-alloc callback-streamed USB-PD packet sniffing.
 *   - 5 s idle CONNECT keepalive, 5 s streaming silence watchdog, 9 s liveness
 *     heartbeat (coord->heartbeat()) with soft resume + rate-limited USB reset.
 *   - Interleaved 1 KB on-meter offline recording pulls (QSPI 0x98100000 with
 *     legacy 0x00100000 fallback) and SET_DATA (0x0028) recording delete.
 *   - Protocol Trigger (PDTEST / QCTEST) via km003c_trigger.c.
 *   - .mencrypt DFU Flasher (DFU_START / DFU_STATUS / DFU_BOOT_APP) via km003c_dfu.c.
 */
#include "km003c_internal.h"

#include <string.h>

/* ---- Weak imports for PEX Group 20 (usb v1.0) ---------------------------- */
PEX_WEAK_IMPORT(pex_usb_list);
PEX_WEAK_IMPORT(pex_usb_dev_info);
PEX_WEAK_IMPORT(pex_usb_get_config_desc);
PEX_WEAK_IMPORT(pex_usb_reset_device);
PEX_WEAK_IMPORT(pex_usb_claim_interface);
PEX_WEAK_IMPORT(pex_usb_release_interface);
PEX_WEAK_IMPORT(pex_usb_listen);
PEX_WEAK_IMPORT(pex_usb_unlisten);
PEX_WEAK_IMPORT(pex_usb_control_xfer);
PEX_WEAK_IMPORT(pex_usb_get_string);
PEX_WEAK_IMPORT(pex_usb_xfer);
PEX_WEAK_IMPORT(pex_usb_cancel);

PEX_META_STR("description", "ChargerLAB POWER-Z KM003C USB meter driver (live/PD/offline/trigger/DFU)");
PEX_META_STR("license", "MIT");

/* ---- Constants & module-wide state --------------------------------------- */
#define KM_TICK_MS             5u
#define KM_RESET_WINDOW_US     (10ull * 60ull * 1000000ull)
#define KM_RESET_MAX_IN_WIN    3u
#define KM_MEM_MAX_RETRIES     2u
#define KM_PD_IDLE_POLL_US     50000ull  /* 50 ms PD-only poll when graph stopped */
#define KM_BATCH_PUSH_MAX      16u
#define KM_OFFLINE_MAX_JSON_N  32u       /* max samples returned per JSON page */

static km003c_dev_t s_devs[KM_MAX_DEVS];
static int          s_listener_id = -1;
static int          s_tick_task_id = -1;
static uint8_t      s_running = 0;
static uint32_t     s_prng_state = 0x9E3779B9u;

/* usb_meter.pex coordinator binding */
static pex_mod_t                  *s_coord_mod = NULL;
static const meter_coord_vtable_t *s_coord_vt = NULL;

/* USB reset rate limiter (max 3 resets per 10 minutes across module) */
static uint64_t s_reset_ts[KM_RESET_MAX_IN_WIN];
static uint8_t  s_reset_count = 0;

/* Remember per-port user rate (and short auto-resume across USB reset) so
 * re-attaching after a reset never silently snaps the meter back to 10 SPS. */
typedef struct {
    uint8_t  valid;
    uint8_t  hub_addr;
    uint8_t  hub_port;
    uint8_t  rate;
    uint8_t  auto_resume;
    uint8_t  want_pd;
    uint64_t auto_resume_until_us;
} km_saved_pref_t;
static km_saved_pref_t s_saved_prefs[KM_MAX_DEVS];

/* Shared static scratch buffers (single-threaded main loop -> keeps RAM lean) */
static struct km_adc_sample s_adc_scratch[KM_MAX_ADC_SAMPLES];
static uint8_t              s_shared_tx[KM_DIR_MAX * KM_RECORD_ENTRY + 16u];
static uint8_t              s_cfg_desc_buf[256];

/* Single board-wide paged offline recording cache (1 KB window = 64 samples) */
static struct {
    uint8_t  active;
    uint8_t  pending;
    uint8_t  ready;
    uint8_t  err;
    uint8_t  slot;
    uint8_t  rec_id;
    uint8_t  use_legacy;
    uint8_t  _pad;
    uint32_t dev_handle;
    uint32_t dir_gen;
    uint32_t win_off;
    uint32_t win_len;
    uint8_t  buf[KM_MEMORY_WINDOW_MAX];
    char     err_msg[48];
} s_dl;

/* Forward declarations */
static void dev_start_txn_ctrl(km003c_dev_t *d, uint8_t type, uint16_t attr, int expect_reply);
static void dev_start_txn_memread(km003c_dev_t *d, uint32_t addr, uint32_t size,
                                  uint8_t *dst, size_t cap, int honour_enc);
static void dev_start_txn_auth(km003c_dev_t *d);
static void dev_start_txn_getdata(km003c_dev_t *d, uint16_t attr);
static void dev_start_txn_setdata(km003c_dev_t *d, const uint8_t *pkt, uint16_t len);
static void dev_start_txn_drain(km003c_dev_t *d, uint8_t count);
static void dev_start_txn_delay(km003c_dev_t *d, uint32_t ms);
static void dev_advance_hs(km003c_dev_t *d, uint8_t prev_kind, int prev_ok, const struct km_raw_pkt *pkt);
static void dev_start_op(km003c_dev_t *d);
static void dev_advance_op(km003c_dev_t *d, uint8_t prev_kind, int prev_ok, const struct km_raw_pkt *pkt);
static void dev_enter_cooldown(km003c_dev_t *d, uint64_t now_us, const char *why);
static void dev_register_coord(km003c_dev_t *d);
static void dev_unregister_coord(km003c_dev_t *d, uint8_t reason);
static int  meter_ctrl_dispatch(void *ctx, uint32_t dev_id, uint32_t cmd,
                                uint32_t arg0, const char *params_json,
                                char *out_json, size_t out_cap);

/* ---- Per-device diagnostics helpers -------------------------------------- */

static void dev_note_err(km003c_dev_t *d, const char *reason) {
    if (!d || !reason || !reason[0]) {
        return;
    }
    km003c_copy_str(d->diag.last_err_reason, sizeof(d->diag.last_err_reason), reason);
}

static void dev_log_evt(km003c_dev_t *d, uint64_t now_us, uint8_t evt,
                        uint8_t arg0, uint16_t arg1) {
    if (!d) {
        return;
    }
    km_diag_evt_t *e = &d->diag.ring[d->diag.ring_head % KM_DIAG_RING_CAP];
    e->ms   = (uint32_t)(now_us / 1000ull);
    e->evt  = evt;
    e->arg0 = arg0;
    e->arg1 = arg1;
    d->diag.ring_head = (uint8_t)((d->diag.ring_head + 1u) % KM_DIAG_RING_CAP);
    if (d->diag.ring_count < KM_DIAG_RING_CAP) {
        d->diag.ring_count++;
    }
}

static const char *dev_state_name(uint8_t st) {
    switch (st) {
    case KM_ST_PROBE_STR: return "probe_str";
    case KM_ST_BOOT:      return "boot";
    case KM_ST_HS:        return "hs";
    case KM_ST_READY:     return "ready";
    case KM_ST_COOLDOWN:  return "cooldown";
    default:              return "free";
    }
}

static const char *op_name(uint8_t op) {
    switch (op) {
    case KM_OP_START:        return "start";
    case KM_OP_STOP:         return "stop";
    case KM_OP_PD_ON:        return "pd_on";
    case KM_OP_PD_OFF:       return "pd_off";
    case KM_OP_REBOOT:       return "reboot";
    case KM_OP_OFFLINE_LIST: return "offline_list";
    case KM_OP_OFFLINE_DEL:  return "offline_del";
    case KM_OP_SOFT_RESUME:  return "soft_resume";
    default:                 return "none";
    }
}

static const char *txn_kind_name(uint8_t k) {
    switch (k) {
    case KM_TXN_CTRL:    return "ctrl";
    case KM_TXN_MEMREAD: return "memread";
    case KM_TXN_AUTH:    return "auth";
    case KM_TXN_GETDATA: return "getdata";
    case KM_TXN_SETDATA: return "setdata";
    case KM_TXN_DRAIN:   return "drain";
    case KM_TXN_DELAY:   return "delay";
    default:             return "none";
    }
}

static const char *diag_evt_name(uint8_t evt) {
    switch (evt) {
    case KM_EVT_ATTACH:     return "ATTACH";
    case KM_EVT_HS_OK:      return "HS_OK";
    case KM_EVT_HS_FAIL:    return "HS_FAIL";
    case KM_EVT_AUTH_OK:    return "AUTH_OK";
    case KM_EVT_AUTH_FAIL:  return "AUTH_FAIL";
    case KM_EVT_AUTH_STALE: return "AUTH_STALE";
    case KM_EVT_START_OK:   return "START_OK";
    case KM_EVT_START_FAIL: return "START_FAIL";
    case KM_EVT_SILENCE_WD: return "SILENCE_WD";
    case KM_EVT_LIVE_WD:    return "LIVE_WD";
    case KM_EVT_USB_RESET:  return "USB_RESET";
    case KM_EVT_PKT_REJECT: return "PKT_REJECT";
    case KM_EVT_TXN_TMO:    return "TXN_TMO";
    case KM_EVT_USB_ERR:    return "USB_ERR";
    case KM_EVT_PD_OK:      return "PD_OK";
    case KM_EVT_PD_FAIL:    return "PD_FAIL";
    default:                return "NONE";
    }
}

/* ---- Shared helpers exposed in km003c_internal.h ------------------------- */

km003c_dev_t *km003c_dev_at(int idx) {
    if (idx < 0 || idx >= KM_MAX_DEVS) {
        return NULL;
    }
    return &s_devs[idx];
}

void km003c_copy_str(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

uint32_t km003c_rand32(void) {
    uint32_t x = s_prng_state ^ (uint32_t)pex_us();
    if (x == 0u) {
        x = 0xA3C59AC3u;
    }
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    s_prng_state = x;
    return x;
}

int km003c_write_err_json(char *out, size_t cap, const char *msg) {
    if (!out || cap == 0u) {
        return PEX_EINVAL;
    }
    pex_jw_t w;
    pex_jw_init(&w, out, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 0);
    pex_jw_str(&w, "error", (msg && msg[0]) ? msg : "error");
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int km003c_write_ok_json(char *out, size_t cap) {
    if (!out || cap == 0u) {
        return 0;
    }
    pex_jw_t w;
    pex_jw_init(&w, out, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

void km003c_notify_state(km003c_dev_t *d) {
    if (!d || !d->registered || !s_coord_vt || !s_coord_vt->update_state) {
        return;
    }
    s_coord_vt->update_state(d->coord_id, d->streaming,
                             (uint16_t)km_rate_sps((enum km_rate)d->rate),
                             d->pd_on, d->energy_nwh, d->charge_nah);
}

void km003c_notify_heartbeat(km003c_dev_t *d) {
    if (!d || !d->registered || !s_coord_vt || !s_coord_vt->heartbeat) {
        return;
    }
    s_coord_vt->heartbeat(d->coord_id);
}

static km_saved_pref_t *saved_pref_find(uint8_t hub_addr, uint8_t hub_port, int create) {
    km_saved_pref_t *free_slot = NULL;
    for (int i = 0; i < KM_MAX_DEVS; i++) {
        if (s_saved_prefs[i].valid &&
            s_saved_prefs[i].hub_addr == hub_addr &&
            s_saved_prefs[i].hub_port == hub_port) {
            return &s_saved_prefs[i];
        }
        if (!s_saved_prefs[i].valid && !free_slot) {
            free_slot = &s_saved_prefs[i];
        }
    }
    if (!create) {
        return NULL;
    }
    km_saved_pref_t *dst = free_slot ? free_slot : &s_saved_prefs[0];
    memset(dst, 0, sizeof(*dst));
    dst->valid = 1;
    dst->hub_addr = hub_addr;
    dst->hub_port = hub_port;
    dst->rate = KM_RATE_10;
    return dst;
}

static void saved_pref_save(const km003c_dev_t *d, int arm_auto_resume, uint64_t now_us) {
    if (!d) {
        return;
    }
    km_saved_pref_t *p = saved_pref_find(d->hub_addr, d->hub_port, 1);
    if (!p) {
        return;
    }
    p->rate = d->rate;
    p->want_pd = d->want_pd;
    if (arm_auto_resume && d->want_streaming) {
        p->auto_resume = 1;
        p->auto_resume_until_us = now_us + 15000000ull;
    } else if (!d->want_streaming) {
        p->auto_resume = 0;
        p->auto_resume_until_us = 0;
    }
}

static void dev_queue_op(km003c_dev_t *d, uint8_t op, uint8_t arg) {
    d->op = op;
    d->op_arg = arg;
    if (d->txn_for_op && d->txn_kind != KM_TXN_NONE) {
        /* An op USB transfer is already in flight; let it finish cleanly so
         * txn_finish() restarts the newly queued op from op_step = 0. */
        d->op_restart = 1;
    } else {
        d->op_step = 0;
        d->op_retries = 0;
        d->op_restart = 0;
    }
}

void km003c_set_pd_wanted(km003c_dev_t *d, int on) {
    if (!d) {
        return;
    }
    d->want_pd = on ? 1u : 0u;
    d->pd_failures = 0;
    d->pd_retry_until_us = 0;
    saved_pref_save(d, 0, pex_us());
    if (d->st == KM_ST_READY && d->op == KM_OP_NONE && !km003c_dfu_is_active_for(d)) {
        if (on && !d->pd_on) {
            dev_queue_op(d, KM_OP_PD_ON, 0u);
        } else if (!on && d->pd_on) {
            dev_queue_op(d, KM_OP_PD_OFF, 0u);
        }
    }
}

void km003c_quiesce_for_dfu(km003c_dev_t *d) {
    if (!d) {
        return;
    }
    d->want_streaming = 0;
    d->streaming = 0;
    d->want_pd = 0;
    d->pd_on = 0;
    d->op = KM_OP_NONE;
    d->op_step = 0;
    d->op_restart = 0;
    d->txn_for_op = 0;
    if (d->txn_kind != KM_TXN_NONE) {
        if (d->ep_in) {
            pex_usb_cancel(d->handle, d->ep_in, km_make_tag(TAG_KIND_IN, d->slot, d->txn_gen));
        }
        if (d->ep_out) {
            pex_usb_cancel(d->handle, d->ep_out, km_make_tag(TAG_KIND_OUT, d->slot, d->txn_gen));
        }
        d->txn_kind = KM_TXN_NONE;
        d->txn_phase = KM_PH_IDLE;
        d->txn_gen++;
    }
    if (s_dl.active && s_dl.slot == d->slot) {
        s_dl.pending = 0;
        s_dl.ready = 0;
        s_dl.active = 0;
    }
    km003c_notify_state(d);
}

/* ---- String & descriptor utilities --------------------------------------- */

static int contains_boot_ci(const char *s) {
    if (!s) {
        return 0;
    }
    for (; *s; s++) {
        char c0 = s[0];
        if (c0 == 'B' || c0 == 'b') {
            char c1 = s[1], c2 = s[2], c3 = s[3];
            if ((c1 == 'O' || c1 == 'o') &&
                (c2 == 'O' || c2 == 'o') &&
                (c3 == 'T' || c3 == 't')) {
                return 1;
            }
        }
    }
    return 0;
}

static uint8_t next_tid(km003c_dev_t *d) {
    d->tid++;
    return d->tid;
}

/* Parse standard USB configuration descriptor for:
 *   - Vendor-specific Bulk interface (class 0xFF, alt 0) -> vend_itf, ep_in, ep_out
 *   - Optional CDC-ACM Comm (0x02) + Data (0x0A, alt 0) -> cdc_comm_itf, cdc_data_itf, cdc_ep_in/out
 * Falls back to first interface with 2 Bulk endpoints if class != 0xFF. */
static int parse_config_desc(const uint8_t *buf, size_t len, km003c_dev_t *d) {
    uint8_t cur_itf = 0xFFu;
    uint8_t cur_cls = 0u;
    uint8_t cur_alt = 0u;

    uint8_t fb_itf = 0xFFu, fb_in = 0u, fb_out = 0u;
    uint8_t vend_itf = 0xFFu, vend_in = 0u, vend_out = 0u;
    uint8_t cdc_comm = 0xFFu, cdc_data = 0xFFu, cdc_in = 0u, cdc_out = 0u;

    size_t off = 0u;
    while (off + 2u <= len) {
        uint8_t blen = buf[off];
        uint8_t btype = buf[off + 1u];
        if (blen < 2u || off + blen > len) {
            break;
        }
        if (btype == 4u && blen >= 9u) { /* INTERFACE */
            cur_itf = buf[off + 2u];
            cur_alt = buf[off + 3u];
            cur_cls = buf[off + 5u];
            if (cur_alt == 0u) {
                if (cur_cls == 0x02u && cdc_comm == 0xFFu) {
                    cdc_comm = cur_itf;
                } else if (cur_cls == 0x0Au && cdc_data == 0xFFu) {
                    cdc_data = cur_itf;
                }
            }
        } else if (btype == 5u && blen >= 7u && cur_alt == 0u && cur_itf != 0xFFu) { /* ENDPOINT */
            uint8_t ep = buf[off + 2u];
            uint8_t attr = (uint8_t)(buf[off + 3u] & 0x03u);
            if (attr == 2u) { /* Bulk */
                if (cur_cls == 0xFFu) {
                    if (vend_itf == 0xFFu || vend_itf == cur_itf) {
                        vend_itf = cur_itf;
                        if (ep & 0x80u) { vend_in = ep; }
                        else            { vend_out = ep; }
                    }
                } else if (cur_cls == 0x0Au && cur_itf == cdc_data) {
                    if (ep & 0x80u) { cdc_in = ep; }
                    else            { cdc_out = ep; }
                } else if (fb_itf == 0xFFu || fb_itf == cur_itf) {
                    fb_itf = cur_itf;
                    if (ep & 0x80u) { fb_in = ep; }
                    else            { fb_out = ep; }
                }
            }
        }
        off += blen;
    }

    if (vend_in && vend_out) {
        d->vend_itf = vend_itf;
        d->ep_in = vend_in;
        d->ep_out = vend_out;
    } else if (fb_in && fb_out) {
        d->vend_itf = fb_itf;
        d->ep_in = fb_in;
        d->ep_out = fb_out;
    } else {
        return -1;
    }

    if (cdc_data != 0xFFu && cdc_in && cdc_out) {
        d->has_cdc = 1;
        d->cdc_comm_itf = (cdc_comm != 0xFFu) ? cdc_comm : cdc_data;
        d->cdc_data_itf = cdc_data;
        d->cdc_ep_in = cdc_in;
        d->cdc_ep_out = cdc_out;
    }
    return 0;
}

/* ---- Coordinator lookup & device registration ---------------------------- */

static void coord_try_bind(void) {
    if (s_coord_vt) {
        return;
    }
    pex_mod_t *m = pex_find("usb_meter");
    if (!m) {
        return;
    }
    uint32_t sym = pex_sym(m, "meter_coord_api");
    if (!sym) {
        return;
    }
    const meter_coord_vtable_t *vt =
        (const meter_coord_vtable_t *)(uintptr_t)(uint32_t)pex_call(m, sym, 0, 0, 0, 0);
    if (!vt || vt->version != METER_ABI_VERSION) {
        pex_log(PEX_LOG_WARN, "usb_meter ABI mismatch");
        return;
    }
    pex_ref(m);
    s_coord_mod = m;
    s_coord_vt = vt;
    pex_log(PEX_LOG_INFO, "bound to usb_meter coordinator");

    for (int i = 0; i < KM_MAX_DEVS; i++) {
        km003c_dev_t *d = &s_devs[i];
        if ((d->st == KM_ST_READY || d->st == KM_ST_BOOT) && !d->registered) {
            dev_register_coord(d);
        }
    }
}

static void coord_unbind(void) {
    for (int i = 0; i < KM_MAX_DEVS; i++) {
        if (s_devs[i].registered) {
            dev_unregister_coord(&s_devs[i], METER_DETACH_DRIVER_STOP);
        }
    }
    if (s_coord_mod) {
        pex_unref(s_coord_mod);
        s_coord_mod = NULL;
    }
    s_coord_vt = NULL;
}

static void init_channel(meter_channel_t *c, const char *id, const char *label,
                         const char *unit, uint8_t axis, uint8_t decimals,
                         uint32_t color_rgb, uint8_t default_on) {
    memset(c, 0, sizeof(*c));
    km003c_copy_str(c->id, sizeof(c->id), id);
    km003c_copy_str(c->label, sizeof(c->label), label);
    km003c_copy_str(c->unit, sizeof(c->unit), unit);
    c->axis = axis;
    c->decimals = decimals;
    c->scale_num = 1;
    c->scale_den = 1000000; /* uV -> V or uA -> A */
    c->color_rgb = color_rgb;
    c->default_on = default_on;
}

static void dev_register_coord(km003c_dev_t *d) {
    if (!d || d->registered) {
        return;
    }
    coord_try_bind();
    if (!s_coord_vt || !s_coord_vt->dev_register) {
        return;
    }

    meter_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.usb_handle = d->handle;
    desc.vid = d->vid;
    desc.pid = d->pid;
    desc.hub_addr = d->hub_addr;
    desc.hub_port = d->hub_port;
    desc.is_bootloader = d->is_boot;
    desc.groups = 0;

    km003c_copy_str(desc.driver_name, sizeof(desc.driver_name), "km003c");
    km003c_copy_str(desc.model, sizeof(desc.model), d->model[0] ? d->model : "KM003C");
    if (d->serial[0]) {
        km003c_copy_str(desc.serial, sizeof(desc.serial), d->serial);
    } else if (d->have_hwid) {
        pex_snprintf(desc.serial, sizeof(desc.serial),
                     "%02X%02X%02X%02X%02X%02X",
                     d->hwid[0], d->hwid[1], d->hwid[2],
                     d->hwid[3], d->hwid[4], d->hwid[5]);
    } else {
        pex_snprintf(desc.serial, sizeof(desc.serial), "km003c-%u-%u",
                     (unsigned)d->hub_addr, (unsigned)d->hub_port);
    }
    km003c_copy_str(desc.fw_ver, sizeof(desc.fw_ver), d->is_boot ? "BOOT" : d->fw);
    km003c_copy_str(desc.hw_ver, sizeof(desc.hw_ver), d->hw);

    if (d->is_boot) {
        desc.caps = METER_CAP_DFU | METER_CAP_REBOOT;
    } else {
        desc.caps = METER_CAP_PD | METER_CAP_CC | METER_CAP_DPDM | METER_CAP_TEMP |
                    METER_CAP_OFFLINE | METER_CAP_OFFDEL | METER_CAP_PDTEST |
                    METER_CAP_QCTEST | METER_CAP_DFU | METER_CAP_REBOOT;
    }

    desc.v_max_mv = 50000u;
    desc.i_max_ma = 6000u;
    desc.p_max_mw = 300000u;
    desc.rates[0] = 2u;
    desc.rates[1] = 10u;
    desc.rates[2] = 50u;
    desc.rates[3] = 1000u;
    desc.n_rates = 4u;
    desc.watchdog_ms = (uint16_t)KM_LIVENESS_MS;

    desc.n_channels = 6u;
    init_channel(&desc.channels[0], "vbus", "VBUS", "V", METER_AXIS_VOLT, 4u, 0xF59E0Bu, 1u);
    init_channel(&desc.channels[1], "ibus", "IBUS", "A", METER_AXIS_CURR, 4u, 0x3B82F6u, 1u);
    init_channel(&desc.channels[2], "dp",   "D+",   "V", METER_AXIS_VOLT, 3u, 0x10B981u, 0u);
    init_channel(&desc.channels[3], "dm",   "D-",   "V", METER_AXIS_VOLT, 3u, 0x06B6D4u, 0u);
    init_channel(&desc.channels[4], "cc1",  "CC1",  "V", METER_AXIS_VOLT, 3u, 0xA855F7u, 0u);
    init_channel(&desc.channels[5], "cc2",  "CC2",  "V", METER_AXIS_VOLT, 3u, 0xEC4899u, 0u);

    int id = s_coord_vt->dev_register(&desc, meter_ctrl_dispatch, d);
    if (id > 0) {
        d->coord_id = (uint32_t)id;
        d->registered = 1;
        km003c_notify_state(d);
        km003c_notify_heartbeat(d);
        pex_log(PEX_LOG_INFO, "registered slot=%u coord_id=%u model=%s fw=%s hw=%s boot=%u",
                (unsigned)d->slot, (unsigned)d->coord_id, desc.model, desc.fw_ver,
                desc.hw_ver, (unsigned)d->is_boot);
    } else {
        pex_log(PEX_LOG_WARN, "dev_register failed rc=%d", id);
    }
}

static void dev_unregister_coord(km003c_dev_t *d, uint8_t reason) {
    if (!d || !d->registered) {
        return;
    }
    if (s_coord_vt && s_coord_vt->dev_unregister) {
        s_coord_vt->dev_unregister(d->coord_id, reason);
    }
    d->registered = 0;
    d->coord_id = 0;
}

/* ---- Rate-limited USB device reset --------------------------------------- */

static int try_usb_reset(km003c_dev_t *d, uint64_t now_us, const char *why) {
    if (!d || km003c_dfu_is_busy() || km003c_dfu_jump_settling(now_us)) {
        return 0;
    }
    uint8_t kept = 0;
    for (uint8_t i = 0; i < s_reset_count; i++) {
        if (now_us >= s_reset_ts[i] && (now_us - s_reset_ts[i]) < KM_RESET_WINDOW_US) {
            s_reset_ts[kept++] = s_reset_ts[i];
        }
    }
    s_reset_count = kept;
    if (s_reset_count >= KM_RESET_MAX_IN_WIN) {
        pex_log(PEX_LOG_WARN, "slot=%u reset suppressed (rate limit): %s", (unsigned)d->slot, why);
        return 0;
    }
    s_reset_ts[s_reset_count++] = now_us;
    d->diag.usb_resets++;
    dev_note_err(d, why);
    dev_log_evt(d, now_us, KM_EVT_USB_RESET, d->start_failures, d->silent_restarts);
    saved_pref_save(d, 1, now_us);
    pex_log(PEX_LOG_WARN, "slot=%u resetting USB device: %s", (unsigned)d->slot, why);
    pex_usb_reset_device(d->handle);
    return 1;
}

/* ---- Streaming ADC + PD ingest helpers ----------------------------------- */

static void on_pd_record_cb(void *ctx, const km_pd_record_t *rec) {
    km003c_dev_t *d = (km003c_dev_t *)ctx;
    if (!d) {
        return;
    }
    d->diag.pd_events++;
    if (!d->registered || !s_coord_vt || !s_coord_vt->ingest_pd) {
        return;
    }
    meter_pd_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.ts_us = rec->t_us;
    ev.meter_ms = rec->dev_ms;
    ev.sop = rec->sop;
    ev.cc_pin = (rec->kind != KM_PD_MSG) ? (uint8_t)(rec->ev >> 4) : 0u;
    ev.tx = rec->tx;
    switch (rec->kind) {
    case KM_PD_MSG:         ev.kind = METER_PD_EV_MSG;        break;
    case KM_PD_CONNECT:     ev.kind = METER_PD_EV_ATTACH;     break;
    case KM_PD_DISCONNECT:  ev.kind = METER_PD_EV_DETACH;     break;
    case KM_PD_HARD_RESET:  ev.kind = METER_PD_EV_HARD_RESET; break;
    case KM_PD_CABLE_RESET: ev.kind = METER_PD_EV_CABLE_RST;  break;
    case KM_PD_ERROR:       ev.kind = METER_PD_EV_ERROR;      break;
    default:                ev.kind = METER_PD_EV_USB_NOTE;   break;
    }
    ev.data_len = rec->data_len;
    if (rec->data && rec->data_len > 0u) {
        size_t copy_n = rec->data_len;
        if (copy_n > sizeof(ev.data)) {
            copy_n = sizeof(ev.data);
        }
        memcpy(ev.data, rec->data, copy_n);
    }
    s_coord_vt->ingest_pd(d->coord_id, &ev);
}

static int process_putdata(km003c_dev_t *d, const struct km_raw_pkt *pkt, uint64_t ts_us) {
    uint16_t step = km_seq_step((enum km_rate)d->rate);
    int pushed_any = 0;
    int adc_total = 0;

    for (int i = 0; i < pkt->n_logical; i++) {
        const struct km_logical *l = &pkt->logical[i];
        if (l->attribute == KM_ATTR_ADCQUEUE) {
            int n = 0;
            if (km_adcqueue_parse(l->payload, l->payload_len, (enum km_rate)d->rate,
                                  s_adc_scratch, KM_MAX_ADC_SAMPLES, &n) == 0 && n > 0) {
                km_stamp_adc_batch_monotonic(&d->ts_pll, s_adc_scratch, n, ts_us);
                d->last_adc_rx_us = ts_us;
                d->silent_restarts = 0;
                d->start_failures = 0;
                d->start_retry_until_us = 0;
                d->diag.adc_batches++;
                d->diag.adc_samples += (uint32_t)n;
                adc_total += n;

                meter_sample_t batch[KM_BATCH_PUSH_MAX];
                size_t bcount = 0;

                for (int k = 0; k < n; k++) {
                    struct km_adc_sample *s = &s_adc_scratch[k];
                    if (d->have_seq) {
                        uint16_t diff = (uint16_t)(s->seq - d->last_seq);
                        uint32_t advance = 1u;
                        if (diff > step && diff < 32768u) {
                            uint32_t steps = (uint32_t)(diff / step);
                            if (steps > 1u) {
                                d->seq_gaps += steps - 1u;
                                advance = steps;
                            }
                        }
                        d->sample_seq += advance;
                    } else {
                        d->sample_seq = 0u;
                    }
                    d->last_seq = s->seq;
                    d->have_seq = 1;

                    if (d->have_energy_t && s->t_us > d->last_energy_t_us) {
                        uint64_t dt_us = s->t_us - d->last_energy_t_us;
                        if (dt_us <= 5000000ull) {
                            d->energy_nwh = km_energy_step(&d->energy_accum,
                                                           s->vbus_uv, s->i_ua, dt_us);
                            d->charge_nah = km_energy_step(&d->charge_accum,
                                                           1000000, s->i_ua, dt_us);
                        }
                    }
                    d->last_energy_t_us = s->t_us;
                    d->have_energy_t = 1;
                    d->last_vbus_uv = s->vbus_uv;
                    d->last_ibus_ua = s->i_ua;

                    meter_sample_t *ms = &batch[bcount++];
                    ms->ts_us = s->t_us;
                    ms->seq = d->sample_seq;
                    ms->values[0] = s->vbus_uv;
                    ms->values[1] = s->i_ua;
                    ms->values[2] = s->dp_uv;
                    ms->values[3] = s->dm_uv;
                    ms->values[4] = s->cc1_uv;
                    ms->values[5] = s->cc2_uv;
                    ms->values[6] = 0;
                    ms->values[7] = 0;

                    if (bcount == KM_BATCH_PUSH_MAX) {
                        if (d->registered && s_coord_vt && s_coord_vt->ingest_samples) {
                            s_coord_vt->ingest_samples(d->coord_id, batch, bcount);
                        }
                        bcount = 0;
                        pushed_any = 1;
                    }
                }
                if (bcount > 0u) {
                    if (d->registered && s_coord_vt && s_coord_vt->ingest_samples) {
                        s_coord_vt->ingest_samples(d->coord_id, batch, bcount);
                    }
                    pushed_any = 1;
                }
            }
        } else if (l->attribute == KM_ATTR_PDPACKET) {
            int npd = 0;
            (void)km_pd_parse_stream(l->payload, l->payload_len, ts_us,
                                     on_pd_record_cb, d, &npd);
        } else if (l->attribute == KM_ATTR_SETTINGS && l->payload_len >= 4u) {
            uint8_t rbyte = l->payload[0];
            if (rbyte <= KM_RATE_1000) {
                d->settings_rate = (int)rbyte;
            }
        }
    }

    if (pushed_any) {
        km003c_notify_state(d);
    }
    return adc_total;
}

/* ---- Offline directory parsing ------------------------------------------- */

static void parse_logmetadata_dir(km003c_dev_t *d, const uint8_t *payload, size_t len) {
    size_t max_entries = len / KM_RECORD_ENTRY;
    if (max_entries > KM_DIR_MAX) {
        max_entries = KM_DIR_MAX;
        d->dir.truncated = 1;
    } else {
        d->dir.truncated = 0;
    }
    uint8_t count = 0;
    for (size_t i = 0; i < max_entries; i++) {
        const uint8_t *e = payload + i * KM_RECORD_ENTRY;
        km_offline_entry_t tmp;
        uint32_t foff = 0;
        if (km_parse_record_entry(e, &tmp, &foff) == 0) {
            memcpy(d->dir.raw + (size_t)count * KM_RECORD_ENTRY, e, KM_RECORD_ENTRY);
            d->dir.off[count] = foff;
            count++;
        }
    }
    d->dir.count = count;
    d->dir.valid = 1;
    d->dir.refreshing = 0;
    d->dir.generation++;
    d->dir.err[0] = '\0';
}

static int buf_is_blank_flash(const uint8_t *b, size_t n) {
    if (n == 0u) {
        return 1;
    }
    int all_00 = 1, all_ff = 1;
    for (size_t i = 0; i < n; i++) {
        if (b[i] != 0x00u) { all_00 = 0; }
        if (b[i] != 0xFFu) { all_ff = 0; }
        if (!all_00 && !all_ff) { return 0; }
    }
    return 1;
}

/* ---- Unified non-blocking vendor-bulk transaction engine ----------------- */

static void txn_finish(km003c_dev_t *d, int ok, const struct km_raw_pkt *pkt) {
    uint8_t kind = d->txn_kind;
    uint8_t was_for_op = d->txn_for_op;
    d->txn_kind = KM_TXN_NONE;
    d->txn_phase = KM_PH_IDLE;
    d->txn_for_op = 0;

    if (d->st == KM_ST_HS) {
        dev_advance_hs(d, kind, ok, pkt);
        return;
    }

    if (d->st != KM_ST_READY) {
        return;
    }

    /* Check if this completed an offline 1 KB window read */
    if (kind == KM_TXN_MEMREAD && s_dl.active && s_dl.pending &&
        s_dl.slot == d->slot && d->txn_mem_dst == s_dl.buf) {
        if (ok) {
            d->memread_failures = 0;
            /* First-window QSPI XIP all-00/FF fallback -> legacy 0x00100000 */
            if (s_dl.win_off == 0u && !s_dl.use_legacy &&
                buf_is_blank_flash(s_dl.buf, s_dl.win_len)) {
                s_dl.use_legacy = 1;
                pex_log(PEX_LOG_INFO, "offline QSPI window blank; retrying legacy 0x00100000");
                return; /* keep s_dl.pending = 1 so next turn reads legacy address */
            }
            s_dl.pending = 0;
            s_dl.ready = 1;
            s_dl.err = 0;
            s_dl.err_msg[0] = '\0';
        } else {
            d->memread_failures++;
            s_dl.pending = 0;
            s_dl.ready = 0;
            s_dl.err = 1;
            km003c_copy_str(s_dl.err_msg, sizeof(s_dl.err_msg), "memory read failed");
        }
        return;
    }

    /* Check if this completed a queued high-level op transaction */
    if (was_for_op) {
        if (d->op_restart) {
            d->op_restart = 0;
            d->op_step = 0;
            d->op_retries = 0;
            if (d->op != KM_OP_NONE && !km003c_dfu_is_active_for(d)) {
                dev_start_op(d);
            }
            return;
        }
        if (d->op != KM_OP_NONE) {
            dev_advance_op(d, kind, ok, pkt);
        }
        return;
    }

    /* Otherwise it was a routine background poll or idle keepalive */
    if (kind == KM_TXN_GETDATA) {
        if (ok && pkt) {
            uint64_t now_us = pex_us();
            d->diag.getdata_ok++;
            int n_adc = process_putdata(d, pkt, now_us);
            if (d->streaming && n_adc == 0) {
                d->diag.getdata_empty++;
            }
            /* At 1000 SPS, immediately chain another GET_DATA when a large burst arrived
             * so we drain the meter's internal ADCQUEUE without waiting for the next tick. */
            int offline_waiting = (s_dl.active && s_dl.pending && s_dl.slot == d->slot &&
                                   s_dl.dev_handle == d->handle);
            if (d->streaming && d->rate == KM_RATE_1000 && n_adc >= 12 &&
                d->op == KM_OP_NONE && !offline_waiting && !km003c_dfu_is_active_for(d)) {
                uint16_t attr = (uint16_t)(KM_ATTR_ADCQUEUE | (d->pd_on ? KM_ATTR_PDPACKET : 0u));
                d->last_poll_us = now_us;
                dev_start_txn_getdata(d, attr);
                return;
            }
        } else {
            d->diag.getdata_err++;
        }
    } else if (kind == KM_TXN_CTRL && ok) {
        d->last_keepalive_us = pex_us();
    }

    /* If a control op was queued while this background transfer was in flight,
     * launch it immediately now that the wire is idle. */
    if (d->op != KM_OP_NONE && d->txn_kind == KM_TXN_NONE && !km003c_dfu_is_active_for(d)) {
        d->op_restart = 0;
        dev_start_op(d);
    }
}

static void txn_submit_out(km003c_dev_t *d, uint32_t timeout_ms) {
    d->txn_gen++;
    d->txn_phase = KM_PH_SEND;
    d->txn_deadline_us = pex_us() + (uint64_t)timeout_ms * 1000ull;
    uintptr_t tag = km_make_tag(TAG_KIND_OUT, d->slot, d->txn_gen);
    int rc = pex_usb_xfer(d->handle, d->ep_out, (uint8_t *)d->txn_tx_ptr,
                          d->txn_tx_len, timeout_ms, tag);
    if (rc < 0) {
        d->diag.out_err++;
        d->diag.last_usb_status = (int8_t)rc;
        dev_note_err(d, "out submit");
        dev_log_evt(d, pex_us(), KM_EVT_USB_ERR, d->txn_kind, (uint16_t)(int16_t)rc);
        txn_finish(d, 0, NULL);
    }
}

static void txn_submit_in(km003c_dev_t *d, uint16_t len, uint32_t timeout_ms) {
    if (len > KM_RX_BUF_CAP) {
        len = KM_RX_BUF_CAP;
    }
    d->txn_gen++;
    d->txn_deadline_us = pex_us() + (uint64_t)timeout_ms * 1000ull;
    uintptr_t tag = km_make_tag(TAG_KIND_IN, d->slot, d->txn_gen);
    int rc = pex_usb_xfer(d->handle, d->ep_in, NULL, len, timeout_ms, tag);
    if (rc < 0) {
        d->diag.in_err++;
        d->diag.last_usb_status = (int8_t)rc;
        dev_note_err(d, "in submit");
        dev_log_evt(d, pex_us(), KM_EVT_USB_ERR, d->txn_kind, (uint16_t)(int16_t)rc);
        txn_finish(d, 0, NULL);
    }
}

static void dev_start_txn_ctrl(km003c_dev_t *d, uint8_t type, uint16_t attr, int expect_reply) {
    d->txn_kind = KM_TXN_CTRL;
    d->txn_tid = next_tid(d);
    d->txn_attr = attr;
    d->txn_expect_reply = expect_reply ? 1u : 0u;
    d->txn_retried_out = 0;
    km_ctrl_pack(d->tx_buf, type, d->txn_tid, attr);
    d->txn_tx_ptr = d->tx_buf;
    d->txn_tx_len = 4u;
    txn_submit_out(d, KM_CTRL_TIMEOUT_MS);
}

static void dev_start_txn_memread(km003c_dev_t *d, uint32_t addr, uint32_t size,
                                  uint8_t *dst, size_t cap, int honour_enc) {
    d->txn_kind = KM_TXN_MEMREAD;
    d->txn_tid = next_tid(d);
    d->txn_mem_addr = addr;
    d->txn_mem_size = size;
    d->txn_mem_dst = dst;
    d->txn_mem_cap = cap;
    d->txn_mem_honour_enc = honour_enc ? 1u : 0u;
    d->txn_mem_encrypted = 1u;
    d->txn_retried_out = 0;
    km_build_memory_read(d->tx_buf, addr, size, d->txn_tid);
    d->txn_tx_ptr = d->tx_buf;
    d->txn_tx_len = 36u;
    txn_submit_out(d, KM_CTRL_TIMEOUT_MS);
}

static void dev_start_txn_auth(km003c_dev_t *d) {
    uint8_t nonce[12];
    for (int i = 0; i < 3; i++) {
        km_put_u32le(nonce + i * 4, km003c_rand32());
    }
    d->txn_kind = KM_TXN_AUTH;
    d->txn_tid = next_tid(d);
    d->txn_retried_out = 0;
    km_build_streaming_auth(d->tx_buf, d->hwid, d->txn_tid, pex_us() / 1000ull, nonce);
    d->txn_tx_ptr = d->tx_buf;
    d->txn_tx_len = 36u;
    txn_submit_out(d, KM_CTRL_TIMEOUT_MS);
}

static void dev_start_txn_getdata(km003c_dev_t *d, uint16_t attr) {
    d->txn_kind = KM_TXN_GETDATA;
    d->txn_tid = next_tid(d);
    d->txn_attr = attr;
    d->txn_retried_out = 0;
    km_ctrl_pack(d->tx_buf, KM_PKT_GET_DATA, d->txn_tid, attr);
    d->txn_tx_ptr = d->tx_buf;
    d->txn_tx_len = 4u;
    txn_submit_out(d, KM_CTRL_TIMEOUT_MS);
}

static void dev_start_txn_setdata(km003c_dev_t *d, const uint8_t *pkt, uint16_t len) {
    d->txn_kind = KM_TXN_SETDATA;
    d->txn_tid = pkt[1];
    d->txn_retried_out = 0;
    d->txn_tx_ptr = pkt;
    d->txn_tx_len = len;
    txn_submit_out(d, KM_CTRL_TIMEOUT_MS);
}

static void dev_start_txn_drain(km003c_dev_t *d, uint8_t count) {
    d->txn_kind = KM_TXN_DRAIN;
    d->txn_phase = KM_PH_RECV;
    d->txn_drain_left = count ? count : 1u;
    txn_submit_in(d, KM_BULK_MPS, 25u);
}

static void dev_start_txn_delay(km003c_dev_t *d, uint32_t ms) {
    d->txn_kind = KM_TXN_DELAY;
    d->txn_phase = KM_PH_IDLE;
    d->txn_deadline_us = pex_us() + (uint64_t)ms * 1000ull;
}

static void txn_on_out_done(km003c_dev_t *d, int8_t status) {
    d->diag.last_usb_status = status;
    if (status != PEX_USB_OK) {
        d->diag.out_err++;
        dev_note_err(d, status == PEX_USB_ETIMEDOUT ? "out timeout" : "out err");
        dev_log_evt(d, pex_us(), KM_EVT_USB_ERR, d->txn_kind, (uint16_t)(int16_t)status);
        /* If Bulk OUT failed/timed out once (e.g. unread stale IN packet), drain & retry once */
        if (!d->txn_retried_out && status == PEX_USB_ETIMEDOUT) {
            d->txn_retried_out = 1;
            d->txn_phase = KM_PH_DRAIN_RETRY;
            txn_submit_in(d, KM_BULK_MPS, 40u);
            return;
        }
        txn_finish(d, 0, NULL);
        return;
    }

    switch (d->txn_kind) {
    case KM_TXN_CTRL:
        if (!d->txn_expect_reply) {
            txn_finish(d, 1, NULL);
            return;
        }
        d->txn_phase = KM_PH_RECV;
        d->txn_drain_left = 4u;
        txn_submit_in(d, KM_BULK_MPS, KM_CTRL_TIMEOUT_MS);
        break;
    case KM_TXN_MEMREAD:
    case KM_TXN_AUTH:
        d->txn_phase = KM_PH_RECV;
        d->txn_drain_left = 4u;
        txn_submit_in(d, KM_BULK_MPS, KM_CTRL_TIMEOUT_MS);
        break;
    case KM_TXN_GETDATA:
        d->txn_phase = KM_PH_RECV;
        d->txn_drain_left = 4u;
        txn_submit_in(d, (uint16_t)KM_RX_BUF_CAP, KM_CTRL_TIMEOUT_MS);
        break;
    case KM_TXN_SETDATA:
        d->txn_phase = KM_PH_RECV;
        d->txn_drain_left = 2u;
        txn_submit_in(d, KM_BULK_MPS, 60u);
        break;
    default:
        txn_finish(d, 0, NULL);
        break;
    }
}

static void txn_on_in_done(km003c_dev_t *d, int8_t status, const uint8_t *data, uint32_t actual_len) {
    uint64_t now_us = pex_us();
    d->diag.last_usb_status = status;

    /* Drain before retrying a stalled Bulk OUT */
    if (d->txn_phase == KM_PH_DRAIN_RETRY) {
        txn_submit_out(d, KM_CTRL_TIMEOUT_MS);
        return;
    }

    /* Pure drain transaction */
    if (d->txn_kind == KM_TXN_DRAIN) {
        if (status == PEX_USB_OK && actual_len > 0u && d->txn_drain_left > 1u) {
            d->txn_drain_left--;
            txn_submit_in(d, KM_BULK_MPS, 25u);
            return;
        }
        txn_finish(d, 1, NULL);
        return;
    }

    /* SET_DATA reply / post-write drain */
    if (d->txn_kind == KM_TXN_SETDATA) {
        if (status == PEX_USB_OK && actual_len >= 4u) {
            struct km_raw_pkt pkt;
            size_t used = 0;
            if (km_pkt_parse(data, actual_len, &used, &pkt) == KM_PARSE_OK) {
                if (pkt.type == KM_PKT_REJECTED || pkt.type == KM_PKT_ERROR) {
                    txn_finish(d, 0, &pkt);
                    return;
                }
                if (pkt.id == d->txn_tid) {
                    d->last_valid_reply_us = now_us;
                    km003c_notify_heartbeat(d);
                    txn_finish(d, 1, &pkt);
                    return;
                }
            }
        }
        /* KM003C SET_DATA may not emit an explicit ACCEPT on all firmware builds */
        txn_finish(d, 1, NULL);
        return;
    }

    /* MEMORY_READ data phase + exact trailing ZLP drain */
    if (d->txn_kind == KM_TXN_MEMREAD && d->txn_phase == KM_PH_MEM_DATA) {
        if (status != PEX_USB_OK) {
            /* Graceful ZLP timeout fallback if full payload was already received */
            if (status == PEX_USB_ETIMEDOUT &&
                d->txn_zlp.got == d->txn_zlp.expected && d->txn_zlp.need_zlp) {
                d->txn_zlp.done = true;
            } else {
                d->diag.in_err++;
                if (status == PEX_USB_ETIMEDOUT) { d->diag.in_timeouts++; }
                dev_note_err(d, "memread in err");
                txn_finish(d, 0, NULL);
                return;
            }
        } else {
            int zrc = km_zlp_on_chunk(&d->txn_zlp, d->txn_mem_dst, data, actual_len);
            if (zrc < 0) {
                txn_finish(d, 0, NULL);
                return;
            }
        }

        if (!d->txn_zlp.done) {
            size_t req = km_zlp_next_req_len(&d->txn_zlp);
            uint32_t tmo = (d->txn_zlp.got == d->txn_zlp.expected) ? 100u : KM_CTRL_TIMEOUT_MS;
            txn_submit_in(d, (uint16_t)req, tmo);
            return;
        }

        /* Full encrypted/raw payload received and trailing ZLP drained */
        if (!d->txn_mem_honour_enc || d->txn_mem_encrypted) {
            size_t plen = 0;
            if (km_decrypt_memory(d->txn_mem_dst, d->txn_zlp.expected,
                                  d->txn_mem_size, d->txn_mem_dst, &plen) != 0) {
                txn_finish(d, 0, NULL);
                return;
            }
        }
        d->last_valid_reply_us = now_us;
        km003c_notify_heartbeat(d);
        txn_finish(d, 1, NULL);
        return;
    }

    /* Normal reply phase (CTRL / MEMREAD confirm / AUTH / GETDATA) */
    if (status != PEX_USB_OK) {
        d->diag.in_err++;
        if (status == PEX_USB_ETIMEDOUT) {
            d->diag.in_timeouts++;
            dev_note_err(d, "in timeout");
            dev_log_evt(d, now_us, KM_EVT_TXN_TMO, d->txn_kind, (uint16_t)(int16_t)status);
        } else {
            dev_note_err(d, "in err");
            dev_log_evt(d, now_us, KM_EVT_USB_ERR, d->txn_kind, (uint16_t)(int16_t)status);
        }
        txn_finish(d, 0, NULL);
        return;
    }

    /* Ignore stray 0-byte ZLPs while awaiting a real reply packet */
    if (actual_len == 0u) {
        if (d->txn_drain_left > 0u) {
            d->txn_drain_left--;
            uint16_t rlen = (d->txn_kind == KM_TXN_GETDATA) ? (uint16_t)KM_RX_BUF_CAP : KM_BULK_MPS;
            txn_submit_in(d, rlen, KM_CTRL_TIMEOUT_MS);
            return;
        }
        txn_finish(d, 0, NULL);
        return;
    }

    struct km_raw_pkt pkt;
    size_t used = 0;
    if (km_pkt_parse(data, actual_len, &used, &pkt) != KM_PARSE_OK) {
        if (d->txn_drain_left > 0u) {
            d->txn_drain_left--;
            uint16_t rlen = (d->txn_kind == KM_TXN_GETDATA) ? (uint16_t)KM_RX_BUF_CAP : KM_BULK_MPS;
            txn_submit_in(d, rlen, KM_CTRL_TIMEOUT_MS);
            return;
        }
        txn_finish(d, 0, NULL);
        return;
    }

    /* Skip stale packets whose transaction ID does not match ours.
     * Note: KM003C STREAMING_AUTH (0x4C) replies always carry id == 0. */
    int id_ok = (d->txn_kind == KM_TXN_AUTH)
                ? (pkt.type == KM_PKT_STREAMING_AUTH && pkt.id == 0u)
                : (pkt.id == d->txn_tid);
    if (!id_ok) {
        if (d->txn_drain_left > 0u) {
            d->txn_drain_left--;
            uint16_t rlen = (d->txn_kind == KM_TXN_GETDATA) ? (uint16_t)KM_RX_BUF_CAP : KM_BULK_MPS;
            txn_submit_in(d, rlen, KM_CTRL_TIMEOUT_MS);
            return;
        }
        txn_finish(d, 0, NULL);
        return;
    }

    /* Matched our TID: device is alive */
    d->last_valid_reply_us = now_us;
    d->diag.last_pkt_type = pkt.type;
    km003c_notify_heartbeat(d);

    if (d->txn_kind == KM_TXN_CTRL) {
        int ok = (pkt.type == KM_PKT_ACCEPT || pkt.type == KM_PKT_FINISHED ||
                  pkt.type < 0x40u) &&
                 pkt.type != KM_PKT_REJECTED && pkt.type != KM_PKT_ERROR &&
                 pkt.type != KM_PKT_NOT_READABLE;
        if (!ok) {
            d->diag.pkt_rejected++;
            dev_note_err(d, "ctrl rejected");
            dev_log_evt(d, now_us, KM_EVT_PKT_REJECT, pkt.type, d->txn_attr);
        }
        txn_finish(d, ok, &pkt);
        return;
    }

    if (d->txn_kind == KM_TXN_MEMREAD) {
        if (km_validate_memory_confirm(data, actual_len, d->txn_tid,
                                       d->txn_mem_addr, d->txn_mem_size) != 0) {
            txn_finish(d, 0, &pkt);
            return;
        }
        d->txn_mem_encrypted = pkt.encrypted ? 1u : 0u;
        size_t wire_len = ((size_t)d->txn_mem_size + KM_AES_BLOCK - 1u) & ~(size_t)(KM_AES_BLOCK - 1u);
        if (wire_len > d->txn_mem_cap) {
            txn_finish(d, 0, NULL);
            return;
        }
        km_zlp_init(&d->txn_zlp, wire_len, KM_BULK_MPS);
        d->txn_phase = KM_PH_MEM_DATA;
        txn_submit_in(d, (uint16_t)km_zlp_next_req_len(&d->txn_zlp), KM_CTRL_TIMEOUT_MS);
        return;
    }

    if (d->txn_kind == KM_TXN_AUTH) {
        int lvl = 0;
        if (km_parse_streaming_auth_response(data, actual_len, &lvl) == 0) {
            d->auth_level = lvl;
            d->last_auth_us = now_us;
            d->diag.auth_ok++;
            dev_log_evt(d, now_us, KM_EVT_AUTH_OK, (uint8_t)lvl, 0);
            txn_finish(d, 1, &pkt);
        } else {
            d->diag.auth_err++;
            dev_note_err(d, "auth rejected");
            dev_log_evt(d, now_us, KM_EVT_AUTH_FAIL, pkt.type, 0);
            txn_finish(d, 0, &pkt);
        }
        return;
    }

    if (d->txn_kind == KM_TXN_GETDATA) {
        if (pkt.type == KM_PKT_PUTDATA) {
            txn_finish(d, 1, &pkt);
        } else {
            d->diag.pkt_rejected++;
            dev_note_err(d, "getdata rejected");
            dev_log_evt(d, now_us, KM_EVT_PKT_REJECT, pkt.type, d->txn_attr);
            txn_finish(d, 0, &pkt);
        }
        return;
    }

    txn_finish(d, 0, NULL);
}

/* ---- Handshake state machine --------------------------------------------- */

static void dev_enter_cooldown(km003c_dev_t *d, uint64_t now_us, const char *why) {
    d->st = KM_ST_COOLDOWN;
    d->open_failures++;
    dev_note_err(d, why ? why : "hs err");
    dev_log_evt(d, now_us, KM_EVT_HS_FAIL, d->hs_step, d->open_failures);
    uint32_t backoff_ms = KM_RECONNECT_RETRY_MS;
    for (uint8_t i = 1; i < d->open_failures && backoff_ms < 4000u; i++) {
        backoff_ms <<= 1;
    }
    d->cooldown_until_us = now_us + (uint64_t)backoff_ms * 1000ull;
    pex_log(PEX_LOG_WARN, "slot=%u handshake failed (%s), retry in %u ms",
            (unsigned)d->slot, why ? why : "err", (unsigned)backoff_ms);
}

static void dev_start_hs(km003c_dev_t *d) {
    d->st = KM_ST_HS;
    d->hs_step = KM_HS_CONNECT;
    d->hs_tries = 0;
    dev_start_txn_ctrl(d, KM_PKT_CONNECT, 0u, 1);
}

static void dev_advance_hs(km003c_dev_t *d, uint8_t prev_kind, int prev_ok,
                           const struct km_raw_pkt *pkt) {
    uint64_t now_us = pex_us();
    static uint8_t s_info_blk[KM_INFO_BLOCK];

    switch (d->hs_step) {
    case KM_HS_CONNECT:
        if (prev_kind == KM_TXN_DELAY) {
            dev_start_txn_ctrl(d, KM_PKT_CONNECT, 0u, 1);
            return;
        }
        if (!prev_ok) {
            d->hs_tries++;
            if (d->hs_tries < 3u) {
                dev_start_txn_delay(d, 100u);
                return;
            }
            dev_enter_cooldown(d, now_us, "CONNECT");
            return;
        }
        d->hs_tries = 0;
        if (!d->fetched_static) {
            d->hs_step = KM_HS_DEVINFO;
            dev_start_txn_memread(d, KM_ADDR_DEVICE_INFO, KM_INFO_BLOCK,
                                  s_info_blk, sizeof(s_info_blk), 0);
        } else if (!d->have_hwid) {
            d->hs_step = KM_HS_HWID;
            dev_start_txn_memread(d, KM_ADDR_HARDWARE_ID, KM_HWID_SIZE,
                                  s_info_blk, sizeof(s_info_blk), 0);
        } else {
            d->hs_step = KM_HS_AUTH;
            dev_start_txn_auth(d);
        }
        break;

    case KM_HS_DEVINFO:
        if (prev_ok) {
            char mfg[24];
            km_parse_device_info(s_info_blk, d->model, sizeof(d->model),
                                 d->hw, sizeof(d->hw), mfg, sizeof(mfg));
        }
        d->hs_step = KM_HS_FW;
        dev_start_txn_memread(d, KM_ADDR_FIRMWARE, KM_INFO_BLOCK,
                              s_info_blk, sizeof(s_info_blk), 0);
        break;

    case KM_HS_FW:
        if (prev_ok) {
            char dt[24];
            km_parse_firmware_info(s_info_blk, d->fw, sizeof(d->fw), dt, sizeof(dt));
        }
        d->hs_step = KM_HS_CAL;
        dev_start_txn_memread(d, KM_ADDR_CALIBRATION, KM_INFO_BLOCK,
                              s_info_blk, sizeof(s_info_blk), 0);
        break;

    case KM_HS_CAL:
        if (prev_ok) {
            char uuid[40];
            km_parse_calibration(s_info_blk, d->serial, sizeof(d->serial), uuid, sizeof(uuid));
        }
        d->fetched_static = 1;
        d->hs_step = KM_HS_HWID;
        dev_start_txn_memread(d, KM_ADDR_HARDWARE_ID, KM_HWID_SIZE,
                              s_info_blk, sizeof(s_info_blk), 0);
        break;

    case KM_HS_HWID:
        if (!prev_ok) {
            dev_enter_cooldown(d, now_us, "HWID");
            return;
        }
        memcpy(d->hwid, s_info_blk, KM_HWID_SIZE);
        d->have_hwid = 1;
        d->hs_step = KM_HS_AUTH;
        dev_start_txn_auth(d);
        break;

    case KM_HS_AUTH:
        if (!prev_ok) {
            dev_enter_cooldown(d, now_us, "AUTH");
            return;
        }
        d->hs_step = KM_HS_SETTINGS;
        dev_start_txn_getdata(d, KM_ATTR_SETTINGS);
        break;

    case KM_HS_SETTINGS:
        if (prev_ok && pkt) {
            for (int i = 0; i < pkt->n_logical; i++) {
                if (pkt->logical[i].attribute == KM_ATTR_SETTINGS &&
                    pkt->logical[i].payload_len >= 1u) {
                    uint8_t rbyte = pkt->logical[i].payload[0];
                    if (rbyte <= KM_RATE_1000) {
                        d->settings_rate = (int)rbyte;
                    }
                    break;
                }
            }
        }
        d->hs_step = KM_HS_STOP_GRAPH;
        dev_start_txn_ctrl(d, KM_PKT_STOP_GRAPH, 0u, 1);
        break;

    case KM_HS_STOP_GRAPH:
        d->hs_step = KM_HS_DRAIN;
        dev_start_txn_drain(d, 2u);
        break;

    case KM_HS_DRAIN:
    default:
        d->st = KM_ST_READY;
        d->open_failures = 0;
        d->last_valid_reply_us = now_us;
        d->last_keepalive_us = now_us;
        d->streaming = 0;
        d->pd_on = 0;
        dev_log_evt(d, now_us, KM_EVT_HS_OK, (uint8_t)d->auth_level, d->rate);
        dev_register_coord(d);
        if (d->want_streaming) {
            d->op = KM_OP_START;
            d->op_step = 0;
            d->op_retries = 0;
        } else if (d->want_pd) {
            d->op = KM_OP_PD_ON;
            d->op_step = 0;
        }
        break;
    }
}

/* ---- Queued high-level operations (while st == KM_ST_READY) -------------- */

static void dev_on_start_failed(km003c_dev_t *d, uint64_t now_us, const char *reason) {
    d->streaming = 0;
    d->op = KM_OP_NONE;
    d->op_step = 0;
    d->op_retries = 0;
    dev_note_err(d, reason);
    if (d->want_streaming) {
        d->start_failures++;
        dev_log_evt(d, now_us, KM_EVT_START_FAIL, d->start_failures,
                    (uint16_t)(int16_t)d->diag.last_usb_status);
        if (d->start_failures >= 3u) {
            d->start_failures = 0;
            d->start_retry_until_us = now_us + 10000000ull;
            (void)try_usb_reset(d, now_us, "start failed");
        } else {
            uint64_t backoff_us = (d->start_failures == 1u) ? 2000000ull
                                : (d->start_failures == 2u) ? 5000000ull
                                                            : 10000000ull;
            d->start_retry_until_us = now_us + backoff_us;
        }
    }
    km003c_notify_state(d);
}

static void dev_on_pd_failed(km003c_dev_t *d, uint64_t now_us, const char *reason) {
    d->pd_on = 0;
    d->diag.pd_err++;
    d->pd_failures++;
    uint64_t backoff_us = (d->pd_failures <= 1u) ? 2000000ull : 5000000ull;
    d->pd_retry_until_us = now_us + backoff_us;
    d->op = KM_OP_NONE;
    d->op_step = 0;
    d->op_retries = 0;
    dev_note_err(d, reason);
    dev_log_evt(d, now_us, KM_EVT_PD_FAIL, d->pd_failures,
                (uint16_t)(int16_t)d->diag.last_usb_status);
    km003c_notify_state(d);
}

static void dev_start_op(km003c_dev_t *d) {
    switch (d->op) {
    case KM_OP_START:
        if (d->op_step == 0u) {
            /* Firmware may reset PD analyzer on STOP_GRAPH; clear pd_on so step 3
             * chains KM_OP_PD_ON cleanly after START_GRAPH succeeds. */
            d->pd_on = 0;
            d->pd_retry_until_us = 0;
            d->op_step = 1u;
            d->txn_for_op = 1;
            dev_start_txn_ctrl(d, KM_PKT_STOP_GRAPH, 0u, 1);
        } else if (d->op_step == 1u) {
            d->op_step = 2u;
            d->txn_for_op = 1;
            dev_start_txn_drain(d, 2u);
        } else if (d->op_step == 2u) {
            uint64_t now_us = pex_us();
            int auth_stale = (d->auth_level == 0 || d->last_auth_us == 0ull ||
                              now_us < d->last_auth_us ||
                              (now_us - d->last_auth_us) > KM_AUTH_STALE_US);
            if (d->have_hwid && auth_stale) {
                dev_log_evt(d, now_us, KM_EVT_AUTH_STALE, (uint8_t)d->auth_level, 0);
                d->op_step = 4u;
                d->txn_for_op = 1;
                dev_start_txn_auth(d);
            } else {
                d->op_step = 3u;
                d->txn_for_op = 1;
                dev_start_txn_ctrl(d, KM_PKT_START_GRAPH, (uint16_t)d->rate, 1);
            }
        } else if (d->op_step == 4u) {
            /* Retry after 150 ms pause or re-auth */
            d->op_step = 3u;
            d->txn_for_op = 1;
            dev_start_txn_ctrl(d, KM_PKT_START_GRAPH, (uint16_t)d->rate, 1);
        } else if (d->op_step == 5u) {
            d->op_step = 4u;
            d->txn_for_op = 1;
            dev_start_txn_auth(d);
        }
        break;

    case KM_OP_STOP:
        if (d->op_step == 0u) {
            d->pd_on = 0;
            d->pd_retry_until_us = 0;
            d->op_step = 1u;
            d->txn_for_op = 1;
            dev_start_txn_ctrl(d, KM_PKT_STOP_GRAPH, 0u, 1);
        } else {
            d->op_step = 2u;
            d->txn_for_op = 1;
            dev_start_txn_drain(d, 2u);
        }
        break;

    case KM_OP_PD_ON:
        if (d->op_step == 0u) {
            uint64_t now_us = pex_us();
            int auth_stale = (d->auth_level == 0 || d->last_auth_us == 0ull ||
                              now_us < d->last_auth_us ||
                              (now_us - d->last_auth_us) > KM_AUTH_STALE_US);
            if (d->have_hwid && auth_stale) {
                dev_log_evt(d, now_us, KM_EVT_AUTH_STALE, (uint8_t)d->auth_level, 0);
                d->op_step = 1u;
                d->txn_for_op = 1;
                dev_start_txn_auth(d);
            } else {
                d->op_step = 2u;
                d->txn_for_op = 1;
                /* KM003C firmware requires attr=1 on ENABLE_PD (0x10); attr=0 is rejected. */
                dev_start_txn_ctrl(d, KM_PKT_ENABLE_PD, 1u, 1);
            }
        } else if (d->op_step == 1u) {
            d->op_step = 2u;
            d->txn_for_op = 1;
            dev_start_txn_ctrl(d, KM_PKT_ENABLE_PD, 1u, 1);
        } else if (d->op_step == 3u) {
            /* Firmware rejects a second ENABLE_PD if its PD flag is already set:
             * send DISABLE_PD(0) -> (CONNECT when idle / re-auth) -> ENABLE_PD(1). */
            d->op_step = 4u;
            d->txn_for_op = 1;
            dev_start_txn_ctrl(d, KM_PKT_DISABLE_PD, 0u, 1);
        } else if (d->op_step == 4u) {
            if (!d->streaming) {
                d->op_step = 5u;
                d->txn_for_op = 1;
                dev_start_txn_ctrl(d, KM_PKT_CONNECT, 0u, 1);
            } else if (d->have_hwid) {
                d->op_step = 1u;
                d->txn_for_op = 1;
                dev_start_txn_auth(d);
            } else {
                d->op_step = 2u;
                d->txn_for_op = 1;
                dev_start_txn_ctrl(d, KM_PKT_ENABLE_PD, 1u, 1);
            }
        } else if (d->op_step == 5u) {
            if (d->have_hwid) {
                d->op_step = 1u;
                d->txn_for_op = 1;
                dev_start_txn_auth(d);
            } else {
                d->op_step = 2u;
                d->txn_for_op = 1;
                dev_start_txn_ctrl(d, KM_PKT_ENABLE_PD, 1u, 1);
            }
        }
        break;

    case KM_OP_PD_OFF:
        d->txn_for_op = 1;
        dev_start_txn_ctrl(d, KM_PKT_DISABLE_PD, 0u, 1);
        break;

    case KM_OP_REBOOT:
        d->txn_for_op = 1;
        dev_start_txn_ctrl(d, KM_PKT_RESET, 0u, 0);
        break;

    case KM_OP_OFFLINE_LIST:
        d->dir.refreshing = 1;
        d->txn_for_op = 1;
        dev_start_txn_getdata(d, KM_ATTR_LOGMETADATA);
        break;

    case KM_OP_OFFLINE_DEL: {
        uint8_t del_idx = d->op_arg;
        if (d->op_step == 0u) {
            if (!d->dir.valid || del_idx >= d->dir.count) {
                d->op = KM_OP_NONE;
                return;
            }
            /* Build raw directory minus del_idx + 4-byte zero terminator */
            uint8_t tmp_dir[KM_DIR_MAX * KM_RECORD_ENTRY + 4u];
            size_t out_n = 0;
            for (uint8_t i = 0; i < d->dir.count; i++) {
                if (i == del_idx) {
                    continue;
                }
                memcpy(tmp_dir + out_n, d->dir.raw + (size_t)i * KM_RECORD_ENTRY, KM_RECORD_ENTRY);
                out_n += KM_RECORD_ENTRY;
            }
            memset(tmp_dir + out_n, 0, 4u);
            out_n += 4u;

            uint8_t tid = next_tid(d);
            size_t pkt_len = km_build_set_data(s_shared_tx, sizeof(s_shared_tx),
                                               KM_ATTR_RECORD_DIR_W, tmp_dir, out_n, tid);
            if (pkt_len == 0u) {
                d->op = KM_OP_NONE;
                return;
            }
            d->op_step = 1u;
            d->txn_for_op = 1;
            dev_start_txn_setdata(d, s_shared_tx, (uint16_t)pkt_len);
        } else {
            /* Refresh directory after delete */
            d->op = KM_OP_OFFLINE_LIST;
            d->op_step = 0;
            d->dir.refreshing = 1;
            d->txn_for_op = 1;
            dev_start_txn_getdata(d, KM_ATTR_LOGMETADATA);
        }
        break;
    }

    case KM_OP_SOFT_RESUME:
        if (d->streaming) {
            d->op = KM_OP_START;
            d->op_step = 0;
            d->op_retries = 0;
            dev_start_op(d);
        } else {
            d->txn_for_op = 1;
            dev_start_txn_ctrl(d, KM_PKT_CONNECT, 0u, 1);
        }
        break;

    default:
        d->op = KM_OP_NONE;
        break;
    }
}

static void dev_advance_op(km003c_dev_t *d, uint8_t prev_kind, int prev_ok,
                           const struct km_raw_pkt *pkt) {
    uint64_t now_us = pex_us();

    switch (d->op) {
    case KM_OP_START:
        if (prev_kind == KM_TXN_AUTH && !prev_ok) {
            dev_on_start_failed(d, now_us, "start auth failed");
            return;
        }
        if (d->op_step == 1u || d->op_step == 2u) {
            dev_start_op(d);
            return;
        }
        if (d->op_step == 3u) {
            if (prev_ok) {
                d->streaming = 1;
                d->want_streaming = 1;
                d->have_seq = 0;
                d->ts_pll.anchored = 0u;
                d->sample_seq = 0u;
                d->stream_start_us = now_us;
                d->last_adc_rx_us = now_us;
                d->start_retry_until_us = 0;
                d->op = KM_OP_NONE;
                d->op_step = 0;
                dev_log_evt(d, now_us, KM_EVT_START_OK, d->rate, (uint16_t)d->auth_level);
                km003c_notify_state(d);
                if (d->want_pd && !d->pd_on) {
                    d->op = KM_OP_PD_ON;
                    d->op_step = 0;
                }
                return;
            }
            d->op_retries++;
            if (d->op_retries == 1u) {
                d->op_step = 4u;
                d->txn_for_op = 1;
                dev_start_txn_delay(d, 150u);
                return;
            }
            if (d->op_retries == 2u && d->have_hwid) {
                d->op_step = 5u;
                d->txn_for_op = 1;
                dev_start_txn_delay(d, 150u);
                return;
            }
            dev_on_start_failed(d, now_us, "start graph failed");
            return;
        }
        /* Completed delay or re-auth */
        dev_start_op(d);
        return;

    case KM_OP_STOP:
        if (d->op_step == 1u) {
            dev_start_op(d);
            return;
        }
        d->streaming = 0;
        d->want_streaming = 0;
        d->op = KM_OP_NONE;
        d->op_step = 0;
        km003c_notify_state(d);
        return;

    case KM_OP_PD_ON:
        if (d->op_step == 1u) {
            if (!prev_ok) {
                dev_on_pd_failed(d, now_us, "pd auth failed");
                return;
            }
            dev_start_op(d); /* now sends KM_PKT_ENABLE_PD(1) */
            return;
        }
        if (d->op_step == 4u || d->op_step == 5u) {
            /* Proceed regardless of DISABLE_PD / CONNECT reply */
            dev_start_op(d);
            return;
        }
        if (prev_ok) {
            d->pd_on = 1;
            d->pd_failures = 0;
            d->pd_retry_until_us = 0;
            d->diag.pd_ok++;
            d->op = KM_OP_NONE;
            d->op_step = 0;
            d->op_retries = 0;
            dev_log_evt(d, now_us, KM_EVT_PD_OK, (uint8_t)d->auth_level, 0);
            km003c_notify_state(d);
            return;
        }
        if (d->op_retries == 0u && pkt && pkt->type == KM_PKT_REJECTED) {
            d->op_retries = 1u;
            d->op_step = 3u;
            dev_start_op(d); /* DISABLE_PD(0) -> CONNECT/re-auth -> ENABLE_PD(1) */
            return;
        }
        dev_on_pd_failed(d, now_us, "enable pd failed");
        return;

    case KM_OP_PD_OFF:
        if (prev_ok) {
            d->pd_on = 0;
            d->pd_failures = 0;
            d->pd_retry_until_us = 0;
        } else {
            d->pd_retry_until_us = now_us + 2000000ull;
        }
        d->op = KM_OP_NONE;
        d->op_step = 0;
        d->op_retries = 0;
        km003c_notify_state(d);
        return;

    case KM_OP_REBOOT:
        d->op = KM_OP_NONE;
        d->op_step = 0;
        d->streaming = 0;
        d->pd_on = 0;
        km003c_notify_state(d);
        return;

    case KM_OP_OFFLINE_LIST: {
        int found = 0;
        if (prev_ok && pkt) {
            for (int i = 0; i < pkt->n_logical; i++) {
                if (pkt->logical[i].attribute == KM_ATTR_LOGMETADATA) {
                    parse_logmetadata_dir(d, pkt->logical[i].payload,
                                          pkt->logical[i].payload_len);
                    found = 1;
                    break;
                }
            }
        }
        if (!found) {
            /* Some firmware builds need one retry on empty LOGMETADATA */
            if (!d->dir_empty_retried) {
                d->dir_empty_retried = 1;
                d->txn_for_op = 1;
                dev_start_txn_getdata(d, KM_ATTR_LOGMETADATA);
                return;
            }
            d->dir.count = 0;
            d->dir.valid = prev_ok ? 1u : 0u;
            d->dir.refreshing = 0;
            if (!prev_ok) {
                km003c_copy_str(d->dir.err, sizeof(d->dir.err), "logmetadata failed");
            }
        }
        d->dir_empty_retried = 0;
        d->op = KM_OP_NONE;
        d->op_step = 0;
        return;
    }

    case KM_OP_OFFLINE_DEL:
        if (s_dl.active && s_dl.slot == d->slot) {
            s_dl.active = 0;
            s_dl.pending = 0;
            s_dl.ready = 0;
        }
        d->dir.valid = 0;
        dev_start_op(d); /* chains KM_OP_OFFLINE_LIST */
        return;

    case KM_OP_SOFT_RESUME:
    default:
        d->op = KM_OP_NONE;
        d->op_step = 0;
        return;
    }
}

/* ---- Attach / Detach / Probe-Product-String ------------------------------ */

static km003c_dev_t *find_dev_by_handle(uint32_t handle) {
    for (int i = 0; i < KM_MAX_DEVS; i++) {
        if (s_devs[i].st != KM_ST_FREE && s_devs[i].handle == handle) {
            return &s_devs[i];
        }
    }
    return NULL;
}

static km003c_dev_t *alloc_dev_slot(void) {
    for (int i = 0; i < KM_MAX_DEVS; i++) {
        if (s_devs[i].st == KM_ST_FREE) {
            memset(&s_devs[i], 0, sizeof(s_devs[i]));
            s_devs[i].slot = (uint8_t)i;
            return &s_devs[i];
        }
    }
    return NULL;
}

static void finish_boot_probe(km003c_dev_t *d) {
    /* Bootloader detection: num_itf == 1 OR product string contains "BOOT" */
    if (d->num_itf == 1u || contains_boot_ci(d->prod_str)) {
        d->is_boot = 1;
        d->want_pd = 0u;
        d->st = KM_ST_BOOT;
        km003c_copy_str(d->model, sizeof(d->model), "KM003C");
        km003c_copy_str(d->fw, sizeof(d->fw), "BOOT");
        pex_log(PEX_LOG_INFO, "slot=%u attached in DFU BOOTLOADER mode (itf=%u prod=\"%s\")",
                (unsigned)d->slot, (unsigned)d->num_itf, d->prod_str);
        dev_register_coord(d);
        km003c_dfu_on_attach(d);
    } else {
        d->is_boot = 0;
        d->want_pd = 1u;
        pex_log(PEX_LOG_INFO, "slot=%u attached in APP mode (itf=%u prod=\"%s\" cdc=%u)",
                (unsigned)d->slot, (unsigned)d->num_itf, d->prod_str, (unsigned)d->has_cdc);
        km003c_dfu_on_attach(d);
        dev_start_hs(d);
    }
}

static void handle_attach(uint32_t dev_handle) {
    if (find_dev_by_handle(dev_handle)) {
        return;
    }

    pex_usb_dev_info_t info;
    memset(&info, 0, sizeof(info));
    if (pex_usb_dev_info(dev_handle, &info) != PEX_USB_OK) {
        return;
    }
    if (info.vid != KM_VID || info.pid != KM_PID) {
        return;
    }

    km003c_dev_t *d = alloc_dev_slot();
    if (!d) {
        pex_log(PEX_LOG_WARN, "no free KM003C slot for handle=%u", (unsigned)dev_handle);
        return;
    }

    d->handle = dev_handle;
    d->vid = info.vid;
    d->pid = info.pid;
    d->hub_addr = info.hub_addr;
    d->hub_port = info.hub_port;
    d->num_itf = info.num_itf;
    d->idx_prod = info.idx_prod;
    d->rate = KM_RATE_10;
    d->want_pd = 1u;
    d->bound_us = pex_us();
    {
        km_saved_pref_t *pref = saved_pref_find(d->hub_addr, d->hub_port, 0);
        if (pref) {
            if (pref->rate <= KM_RATE_1000) {
                d->rate = pref->rate;
            }
            if (pref->auto_resume && d->bound_us <= pref->auto_resume_until_us) {
                d->want_streaming = 1;
            }
            pref->auto_resume = 0;
        }
    }
    d->last_valid_reply_us = d->bound_us;
    d->last_keepalive_us = d->bound_us;
    dev_log_evt(d, d->bound_us, KM_EVT_ATTACH, d->hub_addr, d->hub_port);
    km003c_trigger_reset(d);

    int clen = pex_usb_get_config_desc(dev_handle, s_cfg_desc_buf, sizeof(s_cfg_desc_buf));
    if (clen <= 0 || parse_config_desc(s_cfg_desc_buf, (size_t)clen, d) != 0) {
        pex_log(PEX_LOG_WARN, "failed to parse KM003C config desc (len=%d)", clen);
        d->st = KM_ST_FREE;
        return;
    }

    int rc = pex_usb_claim_interface(dev_handle, d->vend_itf);
    if (rc != PEX_USB_OK) {
        pex_log(PEX_LOG_WARN, "claim vend_itf=%u failed rc=%d", (unsigned)d->vend_itf, rc);
        d->st = KM_ST_FREE;
        return;
    }

    /* Inspect product string BEFORE sending any handshake so bootloader mode
     * (num_itf == 1 or "BOOT" product string) never receives app handshake traffic. */
    if (d->idx_prod != 0u) {
        d->st = KM_ST_PROBE_STR;
        d->txn_gen++;
        d->txn_deadline_us = pex_us() + (uint64_t)KM_PRODUCT_WAIT_MS * 1000ull;
        uintptr_t tag = km_make_tag(TAG_KIND_STR, d->slot, d->txn_gen);
        if (pex_usb_get_string(dev_handle, d->idx_prod, 0x0409u, tag) == PEX_USB_OK) {
            return;
        }
    }
    finish_boot_probe(d);
}

static void handle_detach(uint32_t dev_handle) {
    km003c_dev_t *d = find_dev_by_handle(dev_handle);
    if (!d) {
        return;
    }

    km003c_dfu_on_detach(d);

    if (s_dl.active && s_dl.slot == d->slot) {
        s_dl.active = 0;
        s_dl.pending = 0;
        s_dl.ready = 0;
    }

    if (d->cdc_claimed) {
        pex_usb_release_interface(d->handle, d->cdc_data_itf);
        if (d->cdc_comm_itf != d->cdc_data_itf) {
            pex_usb_release_interface(d->handle, d->cdc_comm_itf);
        }
        d->cdc_claimed = 0;
    }
    pex_usb_release_interface(d->handle, d->vend_itf);

    /* Preserve user's selected rate across USB resets / detach-reattach cycles */
    if (!d->is_boot && d->rate <= KM_RATE_1000) {
        km_saved_pref_t *pref = saved_pref_find(d->hub_addr, d->hub_port, 1);
        if (pref) {
            pref->rate = d->rate;
            pref->want_pd = d->want_pd;
        }
    }

    uint8_t reason = d->is_boot ? METER_DETACH_BOOTLOADER : METER_DETACH_UNPLUG;
    dev_unregister_coord(d, reason);

    pex_log(PEX_LOG_INFO, "slot=%u detached (handle=%u)", (unsigned)d->slot, (unsigned)dev_handle);
    d->st = KM_ST_FREE;
    d->handle = 0;
}

/* ---- USB Event Callback (Group 20) --------------------------------------- */

static void on_usb_event(const pex_usb_event_t *ev, const uint8_t *data, void *arg) {
    (void)arg;
    if (!ev || !s_running) {
        return;
    }

    if (ev->kind == PEX_USB_EV_ATTACH) {
        handle_attach(ev->dev_handle);
        return;
    }
    if (ev->kind == PEX_USB_EV_DETACH) {
        handle_detach(ev->dev_handle);
        return;
    }
    if (ev->kind != PEX_USB_EV_XFER_DONE && ev->kind != PEX_USB_EV_CTRL_DONE) {
        return;
    }

    uint8_t kind = km_tag_kind(ev->tag);
    uint8_t slot = km_tag_slot(ev->tag);
    uint16_t gen = km_tag_gen(ev->tag);

    if (slot >= KM_MAX_DEVS) {
        return;
    }
    km003c_dev_t *d = &s_devs[slot];
    if (d->st == KM_ST_FREE || d->handle != ev->dev_handle) {
        return;
    }

    /* Route DFU transfers to km003c_dfu.c */
    if (kind == TAG_KIND_DFU_OUT || kind == TAG_KIND_DFU_IN) {
        km003c_dfu_on_xfer_done(d, kind, ev->status, data, ev->actual_len);
        return;
    }

    /* Route Protocol Trigger CDC transfers to km003c_trigger.c */
    if (kind == TAG_KIND_CDC_CTRL || kind == TAG_KIND_CDC_OUT || kind == TAG_KIND_CDC_IN) {
        km003c_trigger_on_usb_event(d, ev, data);
        return;
    }

    /* Product string probe before handshake */
    if (kind == TAG_KIND_STR) {
        if (d->st != KM_ST_PROBE_STR || gen != d->txn_gen) {
            return;
        }
        if (ev->status == PEX_USB_OK && data && ev->actual_len > 0u) {
            size_t n = ev->actual_len;
            if (n >= sizeof(d->prod_str)) {
                n = sizeof(d->prod_str) - 1u;
            }
            memcpy(d->prod_str, data, n);
            d->prod_str[n] = '\0';
        }
        finish_boot_probe(d);
        return;
    }

    /* Ignore stale-generation completions */
    if (gen != d->txn_gen || d->txn_kind == KM_TXN_NONE) {
        return;
    }

    if (kind == TAG_KIND_OUT) {
        txn_on_out_done(d, ev->status);
    } else if (kind == TAG_KIND_IN) {
        txn_on_in_done(d, ev->status, data, ev->actual_len);
    }
}

/* ---- Control command handlers (METER_CMD_*) ------------------------------ */

static int parse_int_param(const char *params_json, const char *key, int64_t *out) {
    if (!params_json || !params_json[0]) {
        return 0;
    }
    return pex_json_int(params_json, key, out);
}

static int cmd_offline_list(km003c_dev_t *d, const char *params_json,
                            char *out_json, size_t out_cap) {
    int want_refresh = 0;
    if (params_json && params_json[0]) {
        (void)pex_json_bool(params_json, "refresh", &want_refresh);
    }
    if ((!d->dir.valid || want_refresh) && !d->dir.refreshing &&
        d->st == KM_ST_READY && d->op == KM_OP_NONE && !km003c_dfu_is_active_for(d)) {
        dev_queue_op(d, KM_OP_OFFLINE_LIST, 0u);
        d->dir.refreshing = 1;
    }

    pex_jw_t w;
    pex_jw_init(&w, out_json, out_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_bool(&w, "valid", d->dir.valid);
    pex_jw_bool(&w, "refreshing", d->dir.refreshing);
    pex_jw_bool(&w, "truncated", d->dir.truncated);
    pex_jw_int(&w, "generation", (int64_t)d->dir.generation);
    pex_jw_arr(&w, "entries");
    for (uint8_t i = 0; i < d->dir.count; i++) {
        km_offline_entry_t e;
        uint32_t foff = 0;
        if (km_parse_record_entry(d->dir.raw + (size_t)i * KM_RECORD_ENTRY, &e, &foff) == 0) {
            pex_jw_obj(&w, NULL);
            pex_jw_int(&w, "id", (int64_t)i);
            pex_jw_str(&w, "name", e.name);
            pex_jw_int(&w, "points", (int64_t)e.points);
            pex_jw_int(&w, "interval_ms", (int64_t)e.interval_ms);
            pex_jw_int(&w, "duration_s", (int64_t)e.duration_s);
            pex_jw_int(&w, "charge_uah", (int64_t)e.charge_uah);
            pex_jw_int(&w, "energy_uwh", (int64_t)e.energy_uwh);
            pex_jw_int(&w, "bytes", (int64_t)e.native_bytes);
            pex_jw_end(&w);
        }
    }
    pex_jw_end(&w);
    if (d->dir.err[0]) {
        pex_jw_str(&w, "error", d->dir.err);
    }
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int cmd_offline_read(km003c_dev_t *d, uint32_t arg0, const char *params_json,
                            char *out_json, size_t out_cap) {
    if (km003c_dfu_is_active_for(d)) {
        return km003c_write_err_json(out_json, out_cap, "dfu active");
    }
    if (!d->dir.valid) {
        if (!d->dir.refreshing && d->op == KM_OP_NONE) {
            dev_queue_op(d, KM_OP_OFFLINE_LIST, 0u);
            d->dir.refreshing = 1;
        }
        pex_jw_t w;
        pex_jw_init(&w, out_json, out_cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_bool(&w, "pending", 1);
        pex_jw_str(&w, "state", "loading_dir");
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    int64_t id_v = (int64_t)arg0;
    int64_t off_v = 0;
    int64_t cnt_v = (int64_t)KM_OFFLINE_MAX_JSON_N;
    (void)parse_int_param(params_json, "id", &id_v);
    (void)parse_int_param(params_json, "offset", &off_v);
    (void)parse_int_param(params_json, "count", &cnt_v);

    if (id_v < 0 || id_v >= (int64_t)d->dir.count) {
        return km003c_write_err_json(out_json, out_cap, "invalid recording id");
    }
    if (off_v < 0) {
        off_v = 0;
    }
    if (cnt_v <= 0 || cnt_v > (int64_t)KM_OFFLINE_MAX_JSON_N) {
        cnt_v = (int64_t)KM_OFFLINE_MAX_JSON_N;
    }

    km_offline_entry_t entry;
    uint32_t foff = 0;
    if (km_parse_record_entry(d->dir.raw + (size_t)id_v * KM_RECORD_ENTRY, &entry, &foff) != 0) {
        return km003c_write_err_json(out_json, out_cap, "corrupt recording entry");
    }
    if ((uint32_t)off_v >= (uint32_t)entry.points) {
        pex_jw_t w;
        pex_jw_init(&w, out_json, out_cap);
        pex_jw_obj(&w, NULL);
        pex_jw_bool(&w, "ok", 1);
        pex_jw_bool(&w, "pending", 0);
        pex_jw_bool(&w, "done", 1);
        pex_jw_int(&w, "id", id_v);
        pex_jw_int(&w, "offset", off_v);
        pex_jw_int(&w, "total", (int64_t)entry.points);
        pex_jw_arr(&w, "samples");
        pex_jw_end(&w);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    uint32_t byte_off = (uint32_t)off_v * KM_RECORD_SAMPLE;
    uint32_t win_off = (byte_off / KM_MEMORY_WINDOW_MAX) * KM_MEMORY_WINDOW_MAX;
    uint32_t rem_bytes = entry.native_bytes - win_off;
    uint32_t win_len = (rem_bytes > KM_MEMORY_WINDOW_MAX) ? KM_MEMORY_WINDOW_MAX : rem_bytes;

    /* Check if this exact window is already cached */
    if (s_dl.active && s_dl.slot == d->slot && s_dl.dev_handle == d->handle &&
        s_dl.dir_gen == d->dir.generation && s_dl.rec_id == (uint8_t)id_v &&
        s_dl.win_off == win_off) {
        if (s_dl.err) {
            int rc = km003c_write_err_json(out_json, out_cap, s_dl.err_msg);
            s_dl.err = 0;
            return rc;
        }
        if (s_dl.ready) {
            uint32_t start_in_win = (byte_off - win_off) / KM_RECORD_SAMPLE;
            uint32_t avail_in_win = (s_dl.win_len / KM_RECORD_SAMPLE) - start_in_win;
            uint32_t emit_n = (uint32_t)cnt_v;
            if (emit_n > avail_in_win) {
                emit_n = avail_in_win;
            }
            if ((uint32_t)off_v + emit_n > (uint32_t)entry.points) {
                emit_n = (uint32_t)entry.points - (uint32_t)off_v;
            }

            pex_jw_t w;
            pex_jw_init(&w, out_json, out_cap);
            pex_jw_obj(&w, NULL);
            pex_jw_bool(&w, "ok", 1);
            pex_jw_bool(&w, "pending", 0);
            pex_jw_int(&w, "id", id_v);
            pex_jw_int(&w, "offset", off_v);
            pex_jw_int(&w, "count", (int64_t)emit_n);
            pex_jw_int(&w, "next_offset", off_v + (int64_t)emit_n);
            pex_jw_int(&w, "total", (int64_t)entry.points);
            pex_jw_bool(&w, "done", ((uint32_t)off_v + emit_n >= (uint32_t)entry.points) ? 1 : 0);
            pex_jw_arr(&w, "samples");
            for (uint32_t k = 0; k < emit_n; k++) {
                km_offline_sample_t samp;
                km_offline_sample_from_km003c(
                    s_dl.buf + (size_t)(start_in_win + k) * KM_RECORD_SAMPLE, &samp);
                pex_jw_arr(&w, NULL);
                pex_jw_int(&w, NULL, samp.vbus_uv);
                pex_jw_int(&w, NULL, samp.ibus_ua);
                pex_jw_int(&w, NULL, samp.charge_uah);
                pex_jw_int(&w, NULL, samp.energy_uwh);
                pex_jw_end(&w);
            }
            pex_jw_end(&w);
            pex_jw_end(&w);
            return pex_jw_finish(&w);
        }
    } else {
        /* Queue async pull of this 1 KB window */
        uint8_t keep_legacy = (s_dl.active && s_dl.slot == d->slot &&
                               s_dl.dev_handle == d->handle &&
                               s_dl.rec_id == (uint8_t)id_v) ? s_dl.use_legacy : 0u;
        s_dl.active = 1;
        s_dl.pending = 1;
        s_dl.ready = 0;
        s_dl.err = 0;
        s_dl.slot = d->slot;
        s_dl.dev_handle = d->handle;
        s_dl.dir_gen = d->dir.generation;
        s_dl.rec_id = (uint8_t)id_v;
        s_dl.win_off = win_off;
        s_dl.win_len = win_len;
        s_dl.use_legacy = keep_legacy;
        s_dl.err_msg[0] = '\0';
    }

    pex_jw_t w;
    pex_jw_init(&w, out_json, out_cap);
    pex_jw_obj(&w, NULL);
    pex_jw_bool(&w, "ok", 1);
    pex_jw_bool(&w, "pending", 1);
    pex_jw_str(&w, "state", "reading");
    pex_jw_int(&w, "id", id_v);
    pex_jw_int(&w, "offset", off_v);
    pex_jw_int(&w, "total", (int64_t)entry.points);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int cmd_offline_del(km003c_dev_t *d, uint32_t arg0, const char *params_json,
                           char *out_json, size_t out_cap) {
    if (km003c_dfu_is_active_for(d)) {
        return km003c_write_err_json(out_json, out_cap, "dfu active");
    }
    if (!d->dir.valid) {
        return km003c_write_err_json(out_json, out_cap, "directory not loaded");
    }
    int64_t id_v = (int64_t)arg0;
    (void)parse_int_param(params_json, "id", &id_v);
    if (id_v < 0 || id_v >= (int64_t)d->dir.count) {
        return km003c_write_err_json(out_json, out_cap, "invalid recording id");
    }
    dev_queue_op(d, KM_OP_OFFLINE_DEL, (uint8_t)id_v);
    return km003c_write_ok_json(out_json, out_cap);
}

static int meter_ctrl_dispatch(void *ctx, uint32_t dev_id, uint32_t cmd,
                               uint32_t arg0, const char *params_json,
                               char *out_json, size_t out_cap) {
    (void)dev_id;
    km003c_dev_t *d = (km003c_dev_t *)ctx;
    if (!d || d->st == KM_ST_FREE) {
        return km003c_write_err_json(out_json, out_cap, "device detached");
    }

    /* DFU commands work in both App and Bootloader modes */
    if (cmd == METER_CMD_DFU_START) {
        return km003c_dfu_cmd_start(d, params_json, out_json, out_cap);
    }
    if (cmd == METER_CMD_DFU_STATUS) {
        return km003c_dfu_cmd_status(out_json, out_cap);
    }
    if (cmd == METER_CMD_DFU_BOOT_APP) {
        return km003c_dfu_cmd_boot_app(d, params_json, out_json, out_cap);
    }

    if (d->is_boot || d->st == KM_ST_BOOT) {
        return km003c_write_err_json(out_json, out_cap, "device in bootloader mode");
    }

    switch (cmd) {
    case METER_CMD_START: {
        int sps = (int)arg0;
        if (sps == 0) {
            int64_t v = 0;
            if (parse_int_param(params_json, "sps", &v)) {
                sps = (int)v;
            }
        }
        enum km_rate r = (enum km_rate)d->rate;
        if (sps > 0 && km_rate_from_sps(sps, &r) != 0) {
            return km003c_write_err_json(out_json, out_cap, "unsupported sps (2/10/50/1000)");
        }
        uint8_t prev_rate = d->rate;
        d->rate = (uint8_t)r;
        d->want_streaming = 1;
        d->silent_restarts = 0;
        d->start_failures = 0;
        d->start_retry_until_us = 0;
        saved_pref_save(d, 0, pex_us());
        if (!km003c_dfu_is_active_for(d)) {
            if (d->op != KM_OP_START || prev_rate != d->rate) {
                dev_queue_op(d, KM_OP_START, 0u);
            }
        }
        km003c_notify_state(d);
        return km003c_write_ok_json(out_json, out_cap);
    }

    case METER_CMD_STOP:
        d->want_streaming = 0;
        d->silent_restarts = 0;
        d->start_failures = 0;
        d->start_retry_until_us = 0;
        saved_pref_save(d, 0, pex_us());
        if (!km003c_dfu_is_active_for(d)) {
            dev_queue_op(d, KM_OP_STOP, 0u);
        }
        return km003c_write_ok_json(out_json, out_cap);

    case METER_CMD_SET_RATE: {
        int sps = (int)arg0;
        if (sps == 0) {
            int64_t v = 0;
            if (parse_int_param(params_json, "sps", &v)) {
                sps = (int)v;
            }
        }
        enum km_rate r;
        if (km_rate_from_sps(sps, &r) != 0) {
            return km003c_write_err_json(out_json, out_cap, "unsupported sps (2/10/50/1000)");
        }
        d->rate = (uint8_t)r;
        d->silent_restarts = 0;
        saved_pref_save(d, 0, pex_us());
        if ((d->streaming || d->want_streaming) && !km003c_dfu_is_active_for(d)) {
            dev_queue_op(d, KM_OP_START, 0u);
        }
        km003c_notify_state(d);
        return km003c_write_ok_json(out_json, out_cap);
    }

    case METER_CMD_PD_ENABLE: {
        int on = (arg0 != 0u) ? 1 : 0;
        if (params_json && params_json[0]) {
            int b = on;
            if (pex_json_bool(params_json, "enable", &b)) {
                on = b ? 1 : 0;
            }
        }
        km003c_set_pd_wanted(d, on);
        return km003c_write_ok_json(out_json, out_cap);
    }

    case METER_CMD_ENERGY_RESET:
        memset(&d->energy_accum, 0, sizeof(d->energy_accum));
        memset(&d->charge_accum, 0, sizeof(d->charge_accum));
        d->energy_nwh = 0;
        d->charge_nah = 0;
        d->have_energy_t = 0;
        km003c_notify_state(d);
        return km003c_write_ok_json(out_json, out_cap);

    case METER_CMD_REBOOT:
        d->want_streaming = 0;
        d->streaming = 0;
        saved_pref_save(d, 0, pex_us());
        dev_queue_op(d, KM_OP_REBOOT, 0u);
        return km003c_write_ok_json(out_json, out_cap);

    case METER_CMD_OFFLINE_LIST:
        return cmd_offline_list(d, params_json, out_json, out_cap);

    case METER_CMD_OFFLINE_READ:
        return cmd_offline_read(d, arg0, params_json, out_json, out_cap);

    case METER_CMD_OFFLINE_DEL:
        return cmd_offline_del(d, arg0, params_json, out_json, out_cap);

    case METER_CMD_PDTEST:
        return km003c_trigger_cmd_pdtest(d, params_json, out_json, out_cap);

    case METER_CMD_QCTEST:
        return km003c_trigger_cmd_qctest(d, params_json, out_json, out_cap);

    default:
        return km003c_write_err_json(out_json, out_cap, "unsupported command");
    }
}

/* ---- Cooperative 10 ms periodic tick ------------------------------------- */

static void dev_tick(km003c_dev_t *d, uint64_t now_us) {
    if (d->st == KM_ST_FREE) {
        return;
    }

    /* Product string probe timeout -> proceed using num_itf fallback */
    if (d->st == KM_ST_PROBE_STR) {
        if (now_us >= d->txn_deadline_us) {
            finish_boot_probe(d);
        }
        return;
    }

    /* Bootloader mode: driven exclusively by km003c_dfu.c */
    if (d->st == KM_ST_BOOT) {
        if (!d->registered) {
            dev_register_coord(d);
        }
        return;
    }

    /* Handshake cooldown retry */
    if (d->st == KM_ST_COOLDOWN) {
        if (!km003c_dfu_is_active_for(d) && now_us >= d->cooldown_until_us) {
            dev_start_hs(d);
        }
        return;
    }

    /* Non-blocking delay transaction expiry */
    if (d->txn_kind == KM_TXN_DELAY) {
        if (now_us >= d->txn_deadline_us) {
            txn_finish(d, 1, NULL);
        }
        return;
    }

    /* Protocol trigger CDC tick */
    km003c_trigger_tick(d, now_us);

    /* If DFU owns this device, suspend normal polling & watchdogs */
    if (km003c_dfu_is_active_for(d)) {
        return;
    }

    /* Safety timeout on in-flight USB transaction */
    if (d->txn_kind != KM_TXN_NONE) {
        if (now_us >= d->txn_deadline_us + 500000ull) {
            d->diag.in_timeouts++;
            d->diag.in_err++;
            dev_note_err(d, "txn safety timeout");
            dev_log_evt(d, now_us, KM_EVT_TXN_TMO, d->txn_kind, d->txn_phase);
            pex_usb_cancel(d->handle, d->ep_in, km_make_tag(TAG_KIND_IN, d->slot, d->txn_gen));
            pex_usb_cancel(d->handle, d->ep_out, km_make_tag(TAG_KIND_OUT, d->slot, d->txn_gen));
            txn_finish(d, 0, NULL);
        }
        return;
    }

    if (d->st != KM_ST_READY) {
        return;
    }

    /* Lazy coordinator registration if usb_meter loaded after us */
    if (!d->registered) {
        dev_register_coord(d);
    }

    /* 1. Execute any queued high-level op */
    if (d->op != KM_OP_NONE) {
        dev_start_op(d);
        return;
    }

    /* 1b. Never abandon want_streaming: retry after bounded backoff */
    if (!d->streaming && d->want_streaming &&
        (d->start_retry_until_us == 0ull || now_us >= d->start_retry_until_us)) {
        d->start_retry_until_us = 0;
        d->op = KM_OP_START;
        d->op_step = 0;
        d->op_retries = 0;
        dev_start_op(d);
        return;
    }

    /* 1c. Reconcile passive USB PD sniffer state (always-on with bounded retry) */
    if (d->op == KM_OP_NONE && d->want_pd != d->pd_on &&
        (d->pd_retry_until_us == 0ull || now_us >= d->pd_retry_until_us)) {
        d->pd_retry_until_us = 0;
        d->op = d->want_pd ? KM_OP_PD_ON : KM_OP_PD_OFF;
        d->op_step = 0;
        d->op_retries = 0;
        dev_start_op(d);
        return;
    }

    /* 2. 9 s liveness watchdog -> soft resume, then rate-limited USB reset */
    if (now_us > d->last_valid_reply_us &&
        (now_us - d->last_valid_reply_us) >= (uint64_t)KM_LIVENESS_MS * 1000ull) {
        if ((now_us - d->last_soft_us) >= (uint64_t)KM_LIVENESS_MS * 1000ull) {
            d->last_soft_us = now_us;
            dev_log_evt(d, now_us, KM_EVT_LIVE_WD, d->streaming, 0);
            if ((now_us - d->last_valid_reply_us) >= (uint64_t)KM_LIVENESS_MS * 2000ull) {
                (void)try_usb_reset(d, now_us, "liveness timeout");
                d->last_valid_reply_us = now_us;
                return;
            }
            d->op = KM_OP_SOFT_RESUME;
            d->op_step = 0;
            dev_start_op(d);
            return;
        }
    }

    /* 3. 5 s streaming silence watchdog */
    if (d->streaming &&
        now_us > d->last_adc_rx_us &&
        (now_us - d->last_adc_rx_us) >= (uint64_t)KM_STREAM_WD_MS * 1000ull &&
        (now_us - d->stream_start_us) >= (uint64_t)KM_STREAM_WD_MS * 1000ull) {
        d->silent_restarts++;
        d->stream_start_us = now_us;
        dev_note_err(d, "streaming silence");
        dev_log_evt(d, now_us, KM_EVT_SILENCE_WD, d->silent_restarts, (uint16_t)d->auth_level);
        if (d->silent_restarts >= 3u) {
            d->silent_restarts = 0;
            (void)try_usb_reset(d, now_us, "streaming silence");
            return;
        }
        d->op = KM_OP_START;
        d->op_step = (d->silent_restarts == 2u && d->have_hwid) ? 5u : 0u;
        d->op_retries = 0;
        dev_start_op(d);
        return;
    }

    /* 4. Interleaved 1 KB offline window pull (alternates 1:1 with GET_DATA when streaming) */
    if (s_dl.active && s_dl.pending && s_dl.slot == d->slot &&
        s_dl.dev_handle == d->handle && d->dir.valid && s_dl.rec_id < d->dir.count) {
        if (!d->streaming || d->offline_turn) {
            d->offline_turn = 0;
            uint32_t base = (s_dl.use_legacy ? 0u : KM_ADDR_QSPI_XIP) + KM_ADDR_RECORD_BASE;
            uint32_t addr = base + d->dir.off[s_dl.rec_id] + s_dl.win_off;
            dev_start_txn_memread(d, addr, s_dl.win_len, s_dl.buf, sizeof(s_dl.buf), 1);
            return;
        }
        d->offline_turn = 1;
    }

    /* 5. Active streaming or PD-only polling (rate-aware cadence) */
    if (d->streaming) {
        uint64_t poll_iv_us = (d->rate == KM_RATE_1000) ? 0ull
                            : (d->rate == KM_RATE_50)   ? 10000ull
                                                        : 20000ull;
        if (poll_iv_us == 0ull || now_us >= d->last_poll_us + poll_iv_us) {
            uint16_t attr = (uint16_t)(KM_ATTR_ADCQUEUE | (d->pd_on ? KM_ATTR_PDPACKET : 0u));
            d->last_poll_us = now_us;
            dev_start_txn_getdata(d, attr);
        }
        return;
    }
    if (d->pd_on) {
        if (now_us >= d->last_keepalive_us + KM_PD_IDLE_POLL_US) {
            d->last_keepalive_us = now_us;
            dev_start_txn_getdata(d, KM_ATTR_PDPACKET);
            return;
        }
    }

    /* 6. 5 s idle CONNECT keepalive */
    if (now_us >= d->last_keepalive_us + (uint64_t)KM_KEEPALIVE_MS * 1000ull) {
        d->last_keepalive_us = now_us;
        dev_start_txn_ctrl(d, KM_PKT_CONNECT, 0u, 1);
    }
}

static int km003c_tick_task(void *arg) {
    (void)arg;
    if (!s_running) {
        return PEX_TASK_DONE;
    }
    uint64_t now_us = pex_us();
    coord_try_bind();
    km003c_dfu_tick(now_us);
    for (int i = 0; i < KM_MAX_DEVS; i++) {
        dev_tick(&s_devs[i], now_us);
    }
    return PEX_TASK_AGAIN;
}

/* ---- Module lifecycle (pex_main) ----------------------------------------- */

static void stop_driver(void) {
    if (!s_running) {
        return;
    }
    s_running = 0;

    if (s_tick_task_id > 0) {
        pex_sched_cancel(s_tick_task_id);
        s_tick_task_id = -1;
    }
    if (s_listener_id >= 0 && pex_avail(pex_usb_unlisten)) {
        pex_usb_unlisten(s_listener_id);
        s_listener_id = -1;
    }

    km003c_dfu_deinit();

    for (int i = 0; i < KM_MAX_DEVS; i++) {
        km003c_dev_t *d = &s_devs[i];
        if (d->st != KM_ST_FREE) {
            if (d->cdc_claimed && pex_avail(pex_usb_release_interface)) {
                pex_usb_release_interface(d->handle, d->cdc_data_itf);
                if (d->cdc_comm_itf != d->cdc_data_itf) {
                    pex_usb_release_interface(d->handle, d->cdc_comm_itf);
                }
            }
            if (pex_avail(pex_usb_release_interface)) {
                pex_usb_release_interface(d->handle, d->vend_itf);
            }
            dev_unregister_coord(d, METER_DETACH_DRIVER_STOP);
            d->st = KM_ST_FREE;
        }
    }

    coord_unbind();
    memset(&s_dl, 0, sizeof(s_dl));
}

static int op_km003c_dfu_status(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    (void)params;
    int n = km003c_dfu_cmd_status(reply, cap);
    return n < 0 ? PEX_ENOSPC : n;
}

static int64_t age_ms_or_neg1(uint64_t now_us, uint64_t then_us) {
    if (then_us == 0ull || now_us < then_us) {
        return -1;
    }
    return (int64_t)((now_us - then_us) / 1000ull);
}

static int op_km003c_diag(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    (void)params;
    uint64_t now_us = pex_us();
    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_int(&w, "uptime_ms", (int64_t)(now_us / 1000ull));
    pex_jw_arr(&w, "devices");
    for (int i = 0; i < KM_MAX_DEVS; i++) {
        const km003c_dev_t *d = &s_devs[i];
        if (d->st == KM_ST_FREE) {
            continue;
        }
        pex_jw_obj(&w, NULL);
        pex_jw_int(&w, "slot", (int64_t)d->slot);
        pex_jw_int(&w, "handle", (int64_t)d->handle);
        pex_jw_str(&w, "serial", d->serial);
        pex_jw_str(&w, "model", d->model[0] ? d->model : "KM003C");
        pex_jw_str(&w, "fw", d->fw);
        pex_jw_str(&w, "st", dev_state_name(d->st));
        pex_jw_int(&w, "hs_step", (int64_t)d->hs_step);
        pex_jw_str(&w, "op", op_name(d->op));
        pex_jw_int(&w, "op_step", (int64_t)d->op_step);
        pex_jw_str(&w, "txn_kind", txn_kind_name(d->txn_kind));
        pex_jw_int(&w, "txn_phase", (int64_t)d->txn_phase);
        pex_jw_bool(&w, "want_streaming", d->want_streaming);
        pex_jw_bool(&w, "streaming", d->streaming);
        pex_jw_bool(&w, "want_pd", d->want_pd);
        pex_jw_bool(&w, "pd_on", d->pd_on);
        pex_jw_int(&w, "rate_sps", (int64_t)km_rate_sps((enum km_rate)d->rate));
        pex_jw_int(&w, "auth_level", (int64_t)d->auth_level);
        pex_jw_int(&w, "silent_restarts", (int64_t)d->silent_restarts);
        pex_jw_int(&w, "start_failures", (int64_t)d->start_failures);
        pex_jw_int(&w, "last_valid_reply_age_ms", age_ms_or_neg1(now_us, d->last_valid_reply_us));
        pex_jw_int(&w, "last_adc_rx_age_ms", age_ms_or_neg1(now_us, d->last_adc_rx_us));
        pex_jw_int(&w, "last_auth_age_ms", age_ms_or_neg1(now_us, d->last_auth_us));
        pex_jw_obj(&w, "counters");
        pex_jw_int(&w, "getdata_ok", (int64_t)d->diag.getdata_ok);
        pex_jw_int(&w, "getdata_err", (int64_t)d->diag.getdata_err);
        pex_jw_int(&w, "getdata_empty", (int64_t)d->diag.getdata_empty);
        pex_jw_int(&w, "adc_batches", (int64_t)d->diag.adc_batches);
        pex_jw_int(&w, "adc_samples", (int64_t)d->diag.adc_samples);
        pex_jw_int(&w, "out_err", (int64_t)d->diag.out_err);
        pex_jw_int(&w, "in_err", (int64_t)d->diag.in_err);
        pex_jw_int(&w, "in_timeouts", (int64_t)d->diag.in_timeouts);
        pex_jw_int(&w, "pkt_rejected", (int64_t)d->diag.pkt_rejected);
        pex_jw_int(&w, "auth_ok", (int64_t)d->diag.auth_ok);
        pex_jw_int(&w, "auth_err", (int64_t)d->diag.auth_err);
        pex_jw_int(&w, "pd_ok", (int64_t)d->diag.pd_ok);
        pex_jw_int(&w, "pd_err", (int64_t)d->diag.pd_err);
        pex_jw_int(&w, "pd_events", (int64_t)d->diag.pd_events);
        pex_jw_int(&w, "usb_resets", (int64_t)d->diag.usb_resets);
        pex_jw_end(&w);
        pex_jw_int(&w, "last_pkt_type", (int64_t)d->diag.last_pkt_type);
        pex_jw_int(&w, "last_usb_status", (int64_t)d->diag.last_usb_status);
        pex_jw_str(&w, "last_err_reason", d->diag.last_err_reason);
        pex_jw_arr(&w, "events");
        uint8_t cnt = d->diag.ring_count;
        uint8_t start = (uint8_t)((d->diag.ring_head + KM_DIAG_RING_CAP - cnt) % KM_DIAG_RING_CAP);
        for (uint8_t k = 0; k < cnt; k++) {
            const km_diag_evt_t *ev = &d->diag.ring[(start + k) % KM_DIAG_RING_CAP];
            pex_jw_obj(&w, NULL);
            pex_jw_int(&w, "ms", (int64_t)ev->ms);
            pex_jw_str(&w, "evt", diag_evt_name(ev->evt));
            pex_jw_int(&w, "arg0", (int64_t)ev->arg0);
            pex_jw_int(&w, "arg1", (int64_t)ev->arg1);
            pex_jw_end(&w);
        }
        pex_jw_end(&w);
        pex_jw_end(&w);
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    int n = pex_jw_finish(&w);
    return n < 0 ? PEX_ENOSPC : n;
}

int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host;
    (void)arg;

    switch (reason) {
    case PEX_INIT:
        memset(s_devs, 0, sizeof(s_devs));
        memset(&s_dl, 0, sizeof(s_dl));
        memset(s_saved_prefs, 0, sizeof(s_saved_prefs));
        s_prng_state ^= (uint32_t)pex_us() ^ 0x5FC90063u;
        km003c_dfu_init();
        pex_bus_op("km003c.dfu_status", op_km003c_dfu_status, NULL);
        pex_bus_op("km003c.diag", op_km003c_diag, NULL);
        return PEX_OK;

    case PEX_APP_RUN:
        if (s_running) {
            return PEX_OK;
        }
        if (!pex_has(PEX_GROUP_USB) || !pex_avail(pex_usb_listen)) {
            pex_log(PEX_LOG_ERR, "USB host group (20) unavailable");
            return PEX_ENOTSUP;
        }
        s_running = 1;
        coord_try_bind();

        s_listener_id = pex_usb_listen(KM_VID, KM_PID, on_usb_event, NULL);
        if (s_listener_id < 0) {
            pex_log(PEX_LOG_ERR, "pex_usb_listen failed rc=%d", s_listener_id);
            stop_driver();
            return s_listener_id;
        }

        /* Enumerate any already-attached KM003C devices */
        {
            pex_usb_dev_info_t list[8];
            int n = pex_usb_list(list, 8u);
            for (int i = 0; i < n; i++) {
                if (list[i].vid == KM_VID && list[i].pid == KM_PID) {
                    handle_attach(list[i].handle);
                }
            }
        }

        s_tick_task_id = pex_sched_every(KM_TICK_MS, km003c_tick_task, NULL);
        if (s_tick_task_id < 0) {
            pex_log(PEX_LOG_ERR, "pex_sched_every failed rc=%d", s_tick_task_id);
            stop_driver();
            return s_tick_task_id;
        }
        pex_log(PEX_LOG_INFO, "km003c driver started");
        return PEX_OK;

    case PEX_APP_STOP:
    case PEX_DEINIT:
        stop_driver();
        return PEX_OK;

    default:
        return PEX_OK;
    }
}

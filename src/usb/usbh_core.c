/*
 * Generic USB Host Core (platform-independent; tested on host via
 * test/host/usbh_core_test.c).
 */
#include "usb/usbh_core.h"

#include <stdio.h>
#include <string.h>

#ifdef USBH_HOST_TEST
#ifndef CONFIG_USBH_MAX_DEVICES
#define CONFIG_USBH_MAX_DEVICES 4
#endif
#else
#include "autoconf.h"
#include "util/crashlog.h"
#endif

#ifndef CONFIG_USBH_MAX_DEVICES
#define CONFIG_USBH_MAX_DEVICES 4
#endif

/* USB descriptor constants (kept self-contained so host tests need no tusb.h). */
#define USB_DESC_INTERFACE  0x04u
#define USB_DESC_ENDPOINT   0x05u
#define USB_DESC_STRING     0x03u

#define USB_REQ_CLEAR_FEATURE   0x01u
#define USB_REQ_GET_DESCRIPTOR  0x06u
#define USB_REQ_SET_INTERFACE   0x0Bu
#define USB_FEAT_ENDPOINT_HALT  0x00u

/* ---- Device registry --------------------------------------------------- */

typedef struct {
    bool     used;
    uint8_t  daddr;
    uint32_t mount_gen;
    uint32_t handle;
    usbh_dev_info_t info;
    uint16_t cfg_desc_len;
    uint8_t  cfg_desc[USBH_CFG_DESC_MAX];

    /* Per-interface ownership & active alt setting. */
    void    *itf_owner[USBH_MAX_ITF_PER_DEV];
    uint8_t  itf_alt[USBH_MAX_ITF_PER_DEV];
    /* Maps ep_num (1..15) & dir (0=OUT,1=IN) -> owning interface (0xFF=none). */
    uint8_t  ep_itf[16][2];

    uint32_t consec_fail;
    bool     ep_dead;

    /* Per-device diagnostic stats */
    uint32_t tx_ok;
    uint32_t tx_err;
    uint32_t rx_ok;
    uint32_t rx_err;
    uint32_t timeouts;
    uint32_t stalls;
    uint32_t consecutive_timeouts;
    uint32_t last_ok_ms;
    uint32_t last_err_ms;
    int8_t   last_err_code;
    uint8_t  last_err_ep;
    uint8_t  has_ok;
} dev_slot_t;

/* ---- Serialized global EP0 control queue ------------------------------- */

typedef enum {
    CTRL_OP_RAW = 0,
    CTRL_OP_STRING,
    CTRL_OP_SET_ITF,
    CTRL_OP_CLEAR_HALT,
} ctrl_op_t;

typedef struct {
    bool      used;
    uint8_t   op;
    void     *owner;
    uint32_t  dev_handle;
    uint8_t   daddr;
    uint8_t   itf_num;
    uint8_t   alt_setting;
    uint8_t   ep_addr;
    uint8_t   setup[8];
    uint16_t  wlength;
    bool      dir_in;
    uint32_t  timeout_ms;
    uintptr_t tag;
    uint8_t   out_data[USBH_CTRL_BUF_MAX];
} ctrl_req_t;

/* ---- Static Bulk/Interrupt transfer slots ------------------------------ */

typedef struct {
    bool      used;
    bool      aborting;
    uint32_t  gen;
    void     *owner;
    uint32_t  dev_handle;
    uint8_t   daddr;
    uint8_t   ep_addr;
    uint8_t  *user_buf;     /* non-NULL on IN if caller supplied a destination */
    uint16_t  req_len;
    uintptr_t tag;
    uint64_t  deadline_us;
    uint64_t  abort_at_us;
    uint8_t   buf[USBH_XFER_BUF_MAX];
} xfer_slot_t;

/* ---- Auto-rearming Interrupt IN stream slots --------------------------- */

typedef struct {
    bool      active;
    bool      inflight;
    bool      need_arm;
    bool      aborting;
    uint32_t  gen;
    void     *owner;
    uint32_t  dev_handle;
    uint8_t   daddr;
    uint8_t   ep_in;
    uint16_t  max_len;
    uintptr_t tag;
    uint32_t  consec_dead;
    uint64_t  backoff_until_us;
    uint64_t  abort_at_us;
    uint8_t   buf[USBH_INTR_BUF_MAX];
} stream_slot_t;

/* Token tagging so xfer_done separates bulk/intr slots from stream slots. */
#define TOKEN_IS_STREAM  ((uintptr_t)1u << 7)
#define TOKEN_SLOT_MASK  0x7Fu

static dev_slot_t    s_devs[CONFIG_USBH_MAX_DEVICES];
static uint32_t      s_next_mount_gen = 1;

static ctrl_req_t    s_ctrl_q[USBH_CTRL_Q_LEN];
static uint8_t       s_ctrl_head, s_ctrl_tail, s_ctrl_count;
static bool          s_ctrl_active;
static ctrl_req_t    s_ctrl_cur;
static uint32_t      s_ctrl_gen = 1;
static uint64_t      s_ctrl_deadline_us;
static uint64_t      s_ctrl_retry_us;
static uint8_t       s_ctrl_buf[USBH_CTRL_BUF_MAX];

static xfer_slot_t   s_xfers[USBH_XFER_SLOTS];
static stream_slot_t s_streams[USBH_MAX_STREAMS];

static usbh_event_sink_fn s_sink;
static usbh_core_stats_t  s_stats;

static usbh_log_entry_t   s_log[USBH_LOG_CAP];
static uint32_t           s_log_seq;
static uint8_t            s_log_count;
#ifdef USBH_HOST_TEST
static usbh_crashlog_hook_fn s_crashlog_hook;
#endif

_Static_assert(sizeof(s_log) <= 1024u, "USB debug ring must stay <= 1 KB");

static bool     s_vbus_cycle_pending;
static uint64_t s_vbus_on_at_us;

/* ---- Diagnostics & debug ring helpers ---------------------------------- */

static uint32_t us_to_ms(uint64_t us) {
    return (uint32_t)(us / 1000ull);
}

static void usbh_log_push(uint8_t kind, uint32_t handle, uint8_t ep,
                          int8_t status, uint32_t actual_len, uintptr_t tag,
                          uint64_t now_us) {
    usbh_log_entry_t *e = &s_log[s_log_seq % USBH_LOG_CAP];
    e->uptime_ms  = us_to_ms(now_us);
    e->handle     = handle;
    e->actual_len = (uint16_t)(actual_len > 0xFFFFu ? 0xFFFFu : actual_len);
    e->tag_lo     = (uint16_t)(tag & 0xFFFFu);
    e->kind       = kind;
    e->ep         = ep;
    e->status     = status;
    e->_pad       = 0;
    s_log_seq++;
    if (s_log_count < USBH_LOG_CAP) {
        s_log_count++;
    }
}

static void note_err(dev_slot_t *d, uint32_t handle, uint8_t ep,
                     int8_t status, uint64_t now_us) {
    uint32_t ms = us_to_ms(now_us);
    s_stats.last_err_code   = status;
    s_stats.last_err_handle = handle;
    s_stats.last_err_ep     = ep;
    s_stats.last_err_ms     = ms;
    if (d) {
        d->last_err_code = status;
        d->last_err_ep   = ep;
        d->last_err_ms   = ms;
    }
}

static void usbh_crashlog(const char *reason, const char *detail) {
#ifdef USBH_HOST_TEST
    if (s_crashlog_hook) {
        s_crashlog_hook(reason, detail);
    }
#else
    (void)crashlog_record(CRASHLOG_CAT_USB, reason, detail);
#endif
}

const char *usbh_log_kind_name(uint8_t kind) {
    switch (kind) {
        case USBH_LOG_ATTACH:      return "ATTACH";
        case USBH_LOG_DETACH:      return "DETACH";
        case USBH_LOG_OVER_LIMIT:  return "OVER_LIMIT";
        case USBH_LOG_TIMEOUT:     return "TIMEOUT";
        case USBH_LOG_ABORT:       return "ABORT";
        case USBH_LOG_STALL:       return "STALL";
        case USBH_LOG_XFER_ERR:    return "XFER_ERR";
        case USBH_LOG_CTRL_ERR:    return "CTRL_ERR";
        case USBH_LOG_RESET:       return "RESET";
        case USBH_LOG_VBUS:        return "VBUS";
        case USBH_LOG_DEAD_CUTOFF: return "DEAD_CUTOFF";
        default:                   return "NONE";
    }
}

/* ---- Helpers ----------------------------------------------------------- */

static dev_slot_t *dev_by_handle(uint32_t handle) {
    if (handle == 0) { return NULL; }
    for (int i = 0; i < CONFIG_USBH_MAX_DEVICES; i++) {
        if (s_devs[i].used && s_devs[i].handle == handle) {
            return &s_devs[i];
        }
    }
    return NULL;
}

static dev_slot_t *dev_by_daddr(uint8_t daddr) {
    if (daddr == 0) { return NULL; }
    for (int i = 0; i < CONFIG_USBH_MAX_DEVICES; i++) {
        if (s_devs[i].used && s_devs[i].daddr == daddr) {
            return &s_devs[i];
        }
    }
    return NULL;
}

static void emit_ev(void *owner, uint16_t vid, uint16_t pid,
                    uint8_t kind, uint32_t dev_handle, uint8_t ep_addr,
                    int8_t status, uintptr_t tag, uint32_t actual_len,
                    uint64_t ts_us, const uint8_t *data, size_t data_len) {
    if (!s_sink) { return; }
    usbh_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.kind         = kind;
    ev.ep_addr      = ep_addr;
    ev.status       = status;
    ev.dev_handle   = dev_handle;
    ev.tag          = tag;
    ev.actual_len   = actual_len;
    ev.timestamp_us = ts_us;
    s_sink(owner, vid, pid, &ev, data, data_len);
}

/* Walk cached raw config descriptor to verify interface/alt exists and
 * optionally open all endpoint descriptors belonging to (itf_num, alt). */
static bool parse_and_open_itf(dev_slot_t *d, uint8_t itf_num, uint8_t alt_setting,
                               bool do_open) {
    const uint8_t *p = d->cfg_desc;
    const uint8_t *end = d->cfg_desc + d->cfg_desc_len;
    bool found_itf = false;
    bool in_target = false;

    if (do_open) {
        for (int ep = 1; ep < 16; ep++) {
            for (int dir = 0; dir < 2; dir++) {
                if (d->ep_itf[ep][dir] == itf_num) {
                    d->ep_itf[ep][dir] = 0xFFu;
                }
            }
        }
    }

    while (p + 2 <= end) {
        uint8_t blen = p[0];
        uint8_t btype = p[1];
        if (blen < 2 || p + blen > end) { break; }

        if (btype == USB_DESC_INTERFACE && blen >= 9) {
            uint8_t num = p[2];
            uint8_t alt = p[3];
            if (num == itf_num && alt == alt_setting) {
                found_itf = true;
                in_target = true;
            } else {
                in_target = false;
            }
        } else if (btype == USB_DESC_ENDPOINT && blen >= 7 && in_target) {
            uint8_t ep_addr = p[2];
            uint8_t ep_num = ep_addr & 0x0Fu;
            uint8_t ep_dir = (ep_addr & 0x80u) ? 1u : 0u;
            if (do_open && ep_num > 0) {
                if (!usbh_ll_open_ep(d->daddr, p)) {
                    return false;
                }
                d->ep_itf[ep_num][ep_dir] = itf_num;
            }
        }
        p += blen;
    }
    return found_itf;
}

static bool ep_owned_by(const dev_slot_t *d, uint8_t ep_addr, void *owner) {
    uint8_t ep_num = ep_addr & 0x0Fu;
    uint8_t ep_dir = (ep_addr & 0x80u) ? 1u : 0u;
    if (ep_num == 0) { return false; }
    uint8_t itf = d->ep_itf[ep_num][ep_dir];
    if (itf >= USBH_MAX_ITF_PER_DEV) { return false; }
    return d->itf_owner[itf] == owner;
}

static size_t decode_utf16le_to_utf8(const uint8_t *raw, size_t raw_len,
                                     uint8_t *out, size_t out_cap) {
    if (raw_len < 2 || out_cap == 0) { return 0; }
    uint8_t blen = raw[0];
    size_t avail = blen < raw_len ? (size_t)blen : raw_len;
    if (avail < 2) { return 0; }
    size_t n_units = (avail - 2u) / 2u;
    size_t w = 0;
    for (size_t i = 0; i < n_units; i++) {
        uint16_t cp = (uint16_t)(raw[2u + 2u * i] | ((uint16_t)raw[3u + 2u * i] << 8));
        if (cp < 0x80u) {
            if (w + 1 >= out_cap) { break; }
            out[w++] = (uint8_t)cp;
        } else if (cp < 0x800u) {
            if (w + 2 >= out_cap) { break; }
            out[w++] = (uint8_t)(0xC0u | (cp >> 6));
            out[w++] = (uint8_t)(0x80u | (cp & 0x3Fu));
        } else {
            if (w + 3 >= out_cap) { break; }
            out[w++] = (uint8_t)(0xE0u | (cp >> 12));
            out[w++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
            out[w++] = (uint8_t)(0x80u | (cp & 0x3Fu));
        }
    }
    out[w] = '\0';
    return w;
}

/* ---- Abort / teardown helpers ------------------------------------------ */

static void abort_xfer_slot(xfer_slot_t *x, int8_t notify_status, bool notify, bool log_abort) {
    uint8_t daddr = x->daddr;
    uint8_t ep_addr = x->ep_addr;
    void *owner = x->owner;
    uint32_t dh = x->dev_handle;
    uintptr_t tag = x->tag;
    dev_slot_t *d = dev_by_handle(dh);
    uint16_t vid = d ? d->info.vid : 0;
    uint16_t pid = d ? d->info.pid : 0;
    uint64_t now = usbh_ll_now_us();

    x->gen++;
    x->user_buf = NULL;
    x->aborting = true;
    x->abort_at_us = now;
    s_stats.aborts++;
    if (log_abort) {
        usbh_log_push(USBH_LOG_ABORT, dh, ep_addr, notify_status, 0, tag, now);
    }
    (void)usbh_ll_abort_xfer(daddr, ep_addr);

    if (notify) {
        emit_ev(owner, vid, pid, USBH_EV_XFER_DONE, dh, ep_addr,
                notify_status, tag, 0, now, NULL, 0);
    }
}

static void stop_stream_slot(stream_slot_t *st, bool abort_hw) {
    uint8_t daddr = st->daddr;
    uint8_t ep_in = st->ep_in;
    bool was_inflight = st->inflight;
    uint32_t dh = st->dev_handle;
    uintptr_t tag = st->tag;
    st->active = false;
    st->need_arm = false;
    st->inflight = false;
    st->gen++;
    if (abort_hw && was_inflight) {
        uint64_t now = usbh_ll_now_us();
        st->aborting = true;
        st->abort_at_us = now;
        s_stats.aborts++;
        usbh_log_push(USBH_LOG_ABORT, dh, ep_in, USBH_ECANCEL, 0, tag, now);
        (void)usbh_ll_abort_xfer(daddr, ep_in);
    } else {
        st->aborting = false;
    }
}

static void abort_matching_for_itf(dev_slot_t *d, uint8_t itf_num, bool notify) {
    for (uint32_t i = 0; i < USBH_XFER_SLOTS; i++) {
        xfer_slot_t *x = &s_xfers[i];
        if (!x->used || x->aborting || x->dev_handle != d->handle) { continue; }
        uint8_t epn = x->ep_addr & 0x0Fu;
        uint8_t epd = (x->ep_addr & 0x80u) ? 1u : 0u;
        if (d->ep_itf[epn][epd] == itf_num) {
            abort_xfer_slot(x, USBH_ECANCEL, notify, true);
        }
    }
    for (uint32_t i = 0; i < USBH_MAX_STREAMS; i++) {
        stream_slot_t *st = &s_streams[i];
        if (!st->active || st->dev_handle != d->handle) { continue; }
        uint8_t epn = st->ep_in & 0x0Fu;
        if (d->ep_itf[epn][1] == itf_num) {
            stop_stream_slot(st, true);
        }
    }
}

static void abort_all_for_dev(dev_slot_t *d, bool notify) {
    uint16_t vid = d->info.vid;
    uint16_t pid = d->info.pid;
    uint32_t dh  = d->handle;

    for (uint32_t i = 0; i < USBH_XFER_SLOTS; i++) {
        xfer_slot_t *x = &s_xfers[i];
        if (!x->used || x->dev_handle != dh) { continue; }
        if (!x->aborting) {
            void *owner = x->owner;
            uint8_t ep = x->ep_addr;
            uintptr_t tag = x->tag;
            x->gen++;
            x->used = false;
            x->aborting = false;
            x->user_buf = NULL;
            if (notify) {
                emit_ev(owner, vid, pid, USBH_EV_XFER_DONE, dh, ep,
                        USBH_ENODEV, tag, 0, usbh_ll_now_us(), NULL, 0);
            }
        } else {
            x->used = false;
            x->aborting = false;
        }
    }

    for (uint32_t i = 0; i < USBH_MAX_STREAMS; i++) {
        stream_slot_t *st = &s_streams[i];
        if (st->dev_handle == dh) {
            st->active = false;
            st->inflight = false;
            st->aborting = false;
            st->need_arm = false;
            st->gen++;
        }
    }

    if (s_ctrl_active && s_ctrl_cur.dev_handle == dh) {
        s_ctrl_gen++;
        s_ctrl_active = false;
        if (notify) {
            uint8_t kind = (s_ctrl_cur.op == CTRL_OP_RAW) ? USBH_EV_XFER_DONE : USBH_EV_CTRL_DONE;
            emit_ev(s_ctrl_cur.owner, vid, pid, kind, dh, 0,
                    USBH_ENODEV, s_ctrl_cur.tag, 0, usbh_ll_now_us(), NULL, 0);
        }
    }
    /* Cancel queued control items targeting this device. */
    uint8_t n = s_ctrl_count;
    for (uint8_t k = 0; k < n; k++) {
        uint8_t idx = (uint8_t)((s_ctrl_tail + k) % USBH_CTRL_Q_LEN);
        if (s_ctrl_q[idx].used && s_ctrl_q[idx].dev_handle == dh) {
            ctrl_req_t q = s_ctrl_q[idx];
            s_ctrl_q[idx].used = false;
            if (notify) {
                uint8_t kind = (q.op == CTRL_OP_RAW) ? USBH_EV_XFER_DONE : USBH_EV_CTRL_DONE;
                emit_ev(q.owner, vid, pid, kind, dh, 0,
                        USBH_ENODEV, q.tag, 0, usbh_ll_now_us(), NULL, 0);
            }
        }
    }
}

/* ---- Control queue pump ------------------------------------------------ */

static int ctrl_enqueue(const ctrl_req_t *req) {
    if (s_ctrl_count >= USBH_CTRL_Q_LEN) {
        return USBH_ENOMEM;
    }
    s_ctrl_q[s_ctrl_head] = *req;
    s_ctrl_q[s_ctrl_head].used = true;
    s_ctrl_head = (uint8_t)((s_ctrl_head + 1u) % USBH_CTRL_Q_LEN);
    s_ctrl_count++;
    return USBH_OK;
}

static void ctrl_pump(uint64_t now) {
    if (s_ctrl_active) {
        if (now >= s_ctrl_deadline_us) {
            ctrl_req_t cur = s_ctrl_cur;
            s_ctrl_gen++;
            s_ctrl_active = false;
            s_stats.timeouts++;
            s_stats.aborts++;
            s_stats.ctrl_err++;
            (void)usbh_ll_abort_xfer(cur.daddr, 0);
            dev_slot_t *d = dev_by_handle(cur.dev_handle);
            note_err(d, cur.dev_handle, 0, USBH_ETIMEDOUT, now);
            usbh_log_push(USBH_LOG_TIMEOUT, cur.dev_handle, 0, USBH_ETIMEDOUT, 0, cur.tag, now);
            if (d) {
                d->timeouts++;
                d->consecutive_timeouts++;
                if (d->consecutive_timeouts >= 3u) {
                    char det[64];
                    snprintf(det, sizeof(det), "h=%lu ep=0x00 consec=%lu vid=%04x pid=%04x",
                             (unsigned long)cur.dev_handle, (unsigned long)d->consecutive_timeouts,
                             (unsigned)d->info.vid, (unsigned)d->info.pid);
                    usbh_crashlog("timeout_burst", det);
                }
            }
            uint8_t kind = (cur.op == CTRL_OP_RAW) ? USBH_EV_XFER_DONE : USBH_EV_CTRL_DONE;
            emit_ev(cur.owner, d ? d->info.vid : 0, d ? d->info.pid : 0,
                    kind, cur.dev_handle, 0, USBH_ETIMEDOUT, cur.tag, 0, now, NULL, 0);
        }
        return;
    }

    if (now < s_ctrl_retry_us) {
        return;
    }

    while (s_ctrl_count > 0) {
        ctrl_req_t *front = &s_ctrl_q[s_ctrl_tail];
        if (!front->used) {
            s_ctrl_tail = (uint8_t)((s_ctrl_tail + 1u) % USBH_CTRL_Q_LEN);
            s_ctrl_count--;
            continue;
        }
        dev_slot_t *d = dev_by_handle(front->dev_handle);
        if (!d) {
            ctrl_req_t stale = *front;
            front->used = false;
            s_ctrl_tail = (uint8_t)((s_ctrl_tail + 1u) % USBH_CTRL_Q_LEN);
            s_ctrl_count--;
            uint8_t kind = (stale.op == CTRL_OP_RAW) ? USBH_EV_XFER_DONE : USBH_EV_CTRL_DONE;
            emit_ev(stale.owner, 0, 0, kind, stale.dev_handle, 0,
                    USBH_ENODEV, stale.tag, 0, now, NULL, 0);
            continue;
        }

        uint8_t *buf = NULL;
        if (front->wlength > 0) {
            buf = s_ctrl_buf;
            if (!front->dir_in) {
                memcpy(s_ctrl_buf, front->out_data, front->wlength);
            } else {
                memset(s_ctrl_buf, 0, front->wlength);
            }
        }

        uint32_t gen = ++s_ctrl_gen;
        if (!usbh_ll_submit_ctrl(d->daddr, front->setup, buf, (uintptr_t)gen)) {
            /* Control pipe busy (e.g. hub enumerating); back off 20 ms. */
            s_ctrl_retry_us = now + 20000ull;
            return;
        }
        s_ctrl_cur = *front;
        front->used = false;
        s_ctrl_tail = (uint8_t)((s_ctrl_tail + 1u) % USBH_CTRL_Q_LEN);
        s_ctrl_count--;
        s_ctrl_active = true;
        uint32_t tmo = s_ctrl_cur.timeout_ms ? s_ctrl_cur.timeout_ms : USBH_DEFAULT_TIMEOUT_MS;
        s_ctrl_deadline_us = now + (uint64_t)tmo * 1000ull;
        return;
    }
}

/* ---- Public lifecycle -------------------------------------------------- */

void usbh_core_init(void) {
    memset(s_devs, 0, sizeof(s_devs));
    memset(s_ctrl_q, 0, sizeof(s_ctrl_q));
    memset(s_xfers, 0, sizeof(s_xfers));
    memset(s_streams, 0, sizeof(s_streams));
    memset(&s_stats, 0, sizeof(s_stats));
    memset(s_log, 0, sizeof(s_log));
    s_log_seq = 0;
    s_log_count = 0;
    s_next_mount_gen = 1;
    s_ctrl_head = s_ctrl_tail = s_ctrl_count = 0;
    s_ctrl_active = false;
    s_ctrl_gen = 1;
    s_ctrl_retry_us = 0;
    s_vbus_cycle_pending = false;
    s_vbus_on_at_us = 0;
}

void usbh_core_set_event_sink(usbh_event_sink_fn fn) {
    s_sink = fn;
}

void usbh_core_poll(void) {
    usbh_ll_poll();

    uint64_t now = usbh_ll_now_us();

    /* 1. Scheduled non-blocking VBUS cycle completion. */
    if (s_vbus_cycle_pending && now >= s_vbus_on_at_us) {
        s_vbus_cycle_pending = false;
        (void)usbh_ll_vbus_set(true);
    }

    /* 2. Check Bulk/Interrupt transfer deadlines and abort cleanup. */
    for (uint32_t i = 0; i < USBH_XFER_SLOTS; i++) {
        xfer_slot_t *x = &s_xfers[i];
        if (!x->used) { continue; }
        if (x->aborting) {
            if (now - x->abort_at_us >= 100000ull) {
                x->used = false;
                x->aborting = false;
            }
            continue;
        }
        if (x->deadline_us != 0 && now >= x->deadline_us) {
            dev_slot_t *d = dev_by_handle(x->dev_handle);
            bool is_in = (x->ep_addr & 0x80u) != 0;
            s_stats.timeouts++;
            s_stats.xfer_err++;
            note_err(d, x->dev_handle, x->ep_addr, USBH_ETIMEDOUT, now);
            usbh_log_push(USBH_LOG_TIMEOUT, x->dev_handle, x->ep_addr, USBH_ETIMEDOUT, 0, x->tag, now);
            if (d) {
                d->timeouts++;
                d->consecutive_timeouts++;
                if (is_in) { d->rx_err++; } else { d->tx_err++; }
                if (d->consecutive_timeouts >= 3u) {
                    char det[64];
                    snprintf(det, sizeof(det), "h=%lu ep=0x%02x consec=%lu vid=%04x pid=%04x",
                             (unsigned long)x->dev_handle, (unsigned)x->ep_addr,
                             (unsigned long)d->consecutive_timeouts,
                             (unsigned)d->info.vid, (unsigned)d->info.pid);
                    usbh_crashlog("timeout_burst", det);
                }
            }
            abort_xfer_slot(x, USBH_ETIMEDOUT, true, false);
        }
    }

    /* 3. Re-arm Interrupt IN streams (outside callbacks!). */
    for (uint32_t i = 0; i < USBH_MAX_STREAMS; i++) {
        stream_slot_t *st = &s_streams[i];
        if (st->aborting) {
            if (now - st->abort_at_us >= 100000ull) {
                st->aborting = false;
            }
            continue;
        }
        if (!st->active || st->inflight) { continue; }
        if (st->backoff_until_us != 0) {
            if (now < st->backoff_until_us) { continue; }
            st->backoff_until_us = 0;
            st->consec_dead = 0;
            st->need_arm = true;
        }
        if (!st->need_arm) { continue; }
        dev_slot_t *d = dev_by_handle(st->dev_handle);
        if (!d || d->ep_dead) {
            st->active = false;
            continue;
        }
        st->need_arm = false;
        uint32_t gen = ++st->gen;
        uintptr_t tok = ((uintptr_t)gen << 8) | TOKEN_IS_STREAM | (uintptr_t)i;
        if (usbh_ll_submit_xfer(st->daddr, st->ep_in, st->buf, st->max_len, tok)) {
            st->inflight = true;
        } else {
            /* Back off briefly before retry. */
            st->backoff_until_us = now + 50000ull;
        }
    }

    /* 4. Pump serialized EP0 control queue. */
    ctrl_pump(now);
}

/* ---- Backend -> Core callbacks ----------------------------------------- */

void usbh_core_on_mount(const usbh_raw_dev_info_t *info) {
    if (!info || info->daddr == 0) { return; }

    /* If a stale entry for this daddr exists, tear it down cleanly first. */
    dev_slot_t *existing = dev_by_daddr(info->daddr);
    if (existing) {
        usbh_core_on_umount(info->daddr);
    }

    dev_slot_t *slot = NULL;
    for (int i = 0; i < CONFIG_USBH_MAX_DEVICES; i++) {
        if (!s_devs[i].used) { slot = &s_devs[i]; break; }
    }
    if (!slot) {
        uint64_t now = usbh_ll_now_us();
        s_stats.over_limit++;
        note_err(NULL, 0, 0, USBH_ENOMEM, now);
        usbh_log_push(USBH_LOG_OVER_LIMIT, 0, 0, USBH_ENOMEM, info->vid, info->pid, now);
        {
            char det[64];
            snprintf(det, sizeof(det), "vid=%04x pid=%04x daddr=%u max=%u",
                     (unsigned)info->vid, (unsigned)info->pid,
                     (unsigned)info->daddr, (unsigned)CONFIG_USBH_MAX_DEVICES);
            usbh_crashlog("over_limit", det);
        }
        emit_ev(NULL, info->vid, info->pid, USBH_EV_OVER_LIMIT, 0, 0,
                USBH_ENOMEM, 0, 0, now, NULL, 0);
        return;
    }

    uint32_t mg = s_next_mount_gen++;
    if (s_next_mount_gen == 0 || s_next_mount_gen >= 0x00FFFFFFu) {
        s_next_mount_gen = 1;
    }

    memset(slot, 0, sizeof(*slot));
    memset(slot->ep_itf, 0xFF, sizeof(slot->ep_itf));
    slot->used      = true;
    slot->daddr     = info->daddr;
    slot->mount_gen = mg;
    slot->handle    = (mg << 8) | (uint32_t)info->daddr;

    slot->info.handle       = slot->handle;
    slot->info.vid          = info->vid;
    slot->info.pid          = info->pid;
    slot->info.bcd_device   = info->bcd_device;
    slot->info.dev_class    = info->dev_class;
    slot->info.dev_subclass = info->dev_subclass;
    slot->info.dev_proto    = info->dev_proto;
    slot->info.speed        = info->speed;
    slot->info.num_itf      = info->num_itf;
    slot->info.hub_addr     = info->hub_addr;
    slot->info.hub_port     = info->hub_port;
    slot->info.idx_mfr      = info->idx_mfr;
    slot->info.idx_prod     = info->idx_prod;
    slot->info.idx_serial   = info->idx_serial;

    uint16_t clen = info->cfg_desc_len > USBH_CFG_DESC_MAX ? USBH_CFG_DESC_MAX : info->cfg_desc_len;
    slot->cfg_desc_len = clen;
    if (clen > 0) {
        memcpy(slot->cfg_desc, info->cfg_desc, clen);
    }

    uint64_t now = usbh_ll_now_us();
    s_stats.mounts++;
    usbh_log_push(USBH_LOG_ATTACH, slot->handle, 0, USBH_OK, slot->info.vid, slot->info.pid, now);
    emit_ev(NULL, slot->info.vid, slot->info.pid, USBH_EV_ATTACH,
            slot->handle, 0, USBH_OK, 0, 0, now, NULL, 0);
}

void usbh_core_on_umount(uint8_t daddr) {
    dev_slot_t *d = dev_by_daddr(daddr);
    if (!d) { return; }

    uint32_t dh  = d->handle;
    uint16_t vid = d->info.vid;
    uint16_t pid = d->info.pid;

    abort_all_for_dev(d, true);
    d->used = false;
    d->daddr = 0;
    d->handle = 0;

    uint64_t now = usbh_ll_now_us();
    s_stats.umounts++;
    usbh_log_push(USBH_LOG_DETACH, dh, 0, USBH_ENODEV, vid, pid, now);
    emit_ev(NULL, vid, pid, USBH_EV_DETACH, dh, 0, USBH_ENODEV, 0, 0,
            now, NULL, 0);
}

void usbh_core_on_abort_done(uint8_t daddr, uint8_t ep_addr) {
    for (uint32_t i = 0; i < USBH_XFER_SLOTS; i++) {
        xfer_slot_t *x = &s_xfers[i];
        if (x->used && x->aborting && x->daddr == daddr && x->ep_addr == ep_addr) {
            x->used = false;
            x->aborting = false;
        }
    }
    for (uint32_t i = 0; i < USBH_MAX_STREAMS; i++) {
        stream_slot_t *st = &s_streams[i];
        if (st->aborting && st->daddr == daddr && st->ep_in == ep_addr) {
            st->aborting = false;
        }
    }
}

void usbh_core_on_xfer_done(uintptr_t token, uint8_t daddr, uint8_t ep_addr,
                            int8_t status, uint32_t actual_len, uint64_t timestamp_us) {
    (void)daddr;
    uint32_t gen = (uint32_t)(token >> 8);
    uint32_t idx = (uint32_t)(token & TOKEN_SLOT_MASK);

    if (token & TOKEN_IS_STREAM) {
        if (idx >= USBH_MAX_STREAMS) { return; }
        stream_slot_t *st = &s_streams[idx];
        if (!st->active || !st->inflight || st->gen != gen) { return; }
        st->inflight = false;

        dev_slot_t *d = dev_by_handle(st->dev_handle);
        if (!d) {
            st->active = false;
            return;
        }
        if (status != USBH_OK || actual_len == 0) {
            if (status != USBH_OK) {
                s_stats.xfer_err++;
                d->rx_err++;
                note_err(d, st->dev_handle, st->ep_in, status, timestamp_us);
                if (status == USBH_EPIPE) {
                    s_stats.stalls++;
                    d->stalls++;
                    usbh_log_push(USBH_LOG_STALL, st->dev_handle, st->ep_in, status, 0, st->tag, timestamp_us);
                } else {
                    usbh_log_push(USBH_LOG_XFER_ERR, st->dev_handle, st->ep_in, status, 0, st->tag, timestamp_us);
                }
            }
            if (++st->consec_dead >= USBH_DEAD_XFER_LIMIT) {
                st->backoff_until_us = timestamp_us + USBH_INTR_BACKOFF_US;
                return;
            }
            st->need_arm = true;
            return;
        }
        st->consec_dead = 0;
        st->backoff_until_us = 0;
        st->need_arm = true;
        s_stats.xfer_ok++;
        d->rx_ok++;
        d->consecutive_timeouts = 0;
        d->last_ok_ms = us_to_ms(timestamp_us);
        d->has_ok = 1;
        uint32_t copy_len = actual_len > st->max_len ? st->max_len : actual_len;
        emit_ev(st->owner, d->info.vid, d->info.pid, USBH_EV_XFER_DONE,
                st->dev_handle, st->ep_in, USBH_OK, st->tag, copy_len,
                timestamp_us, st->buf, copy_len);
        return;
    }

    if (idx >= USBH_XFER_SLOTS) { return; }
    xfer_slot_t *x = &s_xfers[idx];
    if (!x->used || x->aborting || x->gen != gen) {
        return; /* Stale completion from an aborted/timed-out transfer. */
    }

    dev_slot_t *d = dev_by_handle(x->dev_handle);
    void *owner = x->owner;
    uint32_t dh = x->dev_handle;
    uintptr_t tag = x->tag;
    bool is_in = (x->ep_addr & 0x80u) != 0;
    uint32_t copy_len = 0;
    if (status == USBH_OK && is_in) {
        copy_len = actual_len > x->req_len ? x->req_len : actual_len;
        if (x->user_buf && copy_len > 0) {
            memcpy(x->user_buf, x->buf, copy_len);
        }
    }

    if (status == USBH_OK) {
        s_stats.xfer_ok++;
        if (d) {
            if (is_in) { d->rx_ok++; } else { d->tx_ok++; }
            d->consec_fail = 0;
            d->consecutive_timeouts = 0;
            d->last_ok_ms = us_to_ms(timestamp_us);
            d->has_ok = 1;
        }
    } else {
        s_stats.xfer_err++;
        note_err(d, dh, ep_addr, status, timestamp_us);
        if (d) {
            if (is_in) { d->rx_err++; } else { d->tx_err++; }
        }
        if (status == USBH_EPIPE) {
            s_stats.stalls++;
            if (d) { d->stalls++; }
            usbh_log_push(USBH_LOG_STALL, dh, ep_addr, status, 0, tag, timestamp_us);
        } else {
            usbh_log_push(USBH_LOG_XFER_ERR, dh, ep_addr, status, 0, tag, timestamp_us);
        }
        if (d && (status == USBH_EIO || status == USBH_EPIPE)) {
            if (++d->consec_fail >= USBH_DEAD_XFER_LIMIT && !d->ep_dead) {
                d->ep_dead = true;
                s_stats.dead_cutoffs++;
                usbh_log_push(USBH_LOG_DEAD_CUTOFF, dh, ep_addr, status, d->consec_fail, tag, timestamp_us);
                {
                    char det[64];
                    snprintf(det, sizeof(det), "h=%lu ep=0x%02x st=%d fails=%lu vid=%04x pid=%04x",
                             (unsigned long)dh, (unsigned)ep_addr, (int)status,
                             (unsigned long)d->consec_fail,
                             (unsigned)d->info.vid, (unsigned)d->info.pid);
                    usbh_crashlog("dead_cutoff", det);
                }
            }
        }
    }

    const uint8_t *ev_data = (status == USBH_OK && is_in) ? x->buf : NULL;
    size_t ev_data_len = (status == USBH_OK && is_in) ? copy_len : 0;

    /* Copy into stack staging only if needed? No — slot stays untouched until
     * we free it right after emit_ev (sink copies into its own event ring). */
    emit_ev(owner, d ? d->info.vid : 0, d ? d->info.pid : 0,
            USBH_EV_XFER_DONE, dh, ep_addr, status, tag,
            (status == USBH_OK) ? actual_len : 0, timestamp_us,
            ev_data, ev_data_len);

    x->used = false;
    x->user_buf = NULL;
}

void usbh_core_on_ctrl_done(uintptr_t token, uint8_t daddr,
                            int8_t status, uint32_t actual_len, uint64_t timestamp_us) {
    (void)daddr;
    if (!s_ctrl_active || (uint32_t)token != s_ctrl_gen) {
        return; /* Stale completion after timeout/umount. */
    }
    ctrl_req_t cur = s_ctrl_cur;
    s_ctrl_active = false;

    dev_slot_t *d = dev_by_handle(cur.dev_handle);
    uint16_t vid = d ? d->info.vid : 0;
    uint16_t pid = d ? d->info.pid : 0;

    if (cur.op == CTRL_OP_STRING) {
        uint8_t utf8[USBH_CTRL_BUF_MAX];
        size_t ulen = 0;
        if (status == USBH_OK) {
            s_stats.ctrl_ok++;
            if (d) {
                d->consecutive_timeouts = 0;
                d->last_ok_ms = us_to_ms(timestamp_us);
                d->has_ok = 1;
            }
            size_t cl = actual_len > sizeof(s_ctrl_buf) ? sizeof(s_ctrl_buf) : actual_len;
            ulen = decode_utf16le_to_utf8(s_ctrl_buf, cl, utf8, sizeof(utf8));
        } else {
            s_stats.ctrl_err++;
            note_err(d, cur.dev_handle, 0, status, timestamp_us);
            if (status == USBH_EPIPE) {
                s_stats.stalls++;
                if (d) { d->stalls++; }
                usbh_log_push(USBH_LOG_STALL, cur.dev_handle, 0, status, 0, cur.tag, timestamp_us);
            } else {
                usbh_log_push(USBH_LOG_CTRL_ERR, cur.dev_handle, 0, status, 0, cur.tag, timestamp_us);
            }
        }
        emit_ev(cur.owner, vid, pid, USBH_EV_CTRL_DONE, cur.dev_handle, 0,
                status, cur.tag, (uint32_t)ulen, timestamp_us,
                status == USBH_OK ? utf8 : NULL, ulen);
        return;
    }

    if (cur.op == CTRL_OP_SET_ITF) {
        if (status == USBH_OK && d) {
            if (parse_and_open_itf(d, cur.itf_num, cur.alt_setting, true)) {
                d->itf_alt[cur.itf_num] = cur.alt_setting;
            } else {
                status = USBH_EIO;
            }
        }
        if (status == USBH_OK) {
            s_stats.ctrl_ok++;
            if (d) {
                d->consecutive_timeouts = 0;
                d->last_ok_ms = us_to_ms(timestamp_us);
                d->has_ok = 1;
            }
        } else {
            s_stats.ctrl_err++;
            note_err(d, cur.dev_handle, 0, status, timestamp_us);
            if (status == USBH_EPIPE) {
                s_stats.stalls++;
                if (d) { d->stalls++; }
                usbh_log_push(USBH_LOG_STALL, cur.dev_handle, 0, status, 0, cur.tag, timestamp_us);
            } else {
                usbh_log_push(USBH_LOG_CTRL_ERR, cur.dev_handle, 0, status, 0, cur.tag, timestamp_us);
            }
        }
        emit_ev(cur.owner, vid, pid, USBH_EV_CTRL_DONE, cur.dev_handle, 0,
                status, cur.tag, 0, timestamp_us, NULL, 0);
        return;
    }

    if (cur.op == CTRL_OP_CLEAR_HALT) {
        if (status == USBH_OK) {
            s_stats.ctrl_ok++;
            if (d) {
                d->consec_fail = 0;
                d->ep_dead = false;
                d->consecutive_timeouts = 0;
                d->last_ok_ms = us_to_ms(timestamp_us);
                d->has_ok = 1;
            }
        } else {
            s_stats.ctrl_err++;
            note_err(d, cur.dev_handle, cur.ep_addr, status, timestamp_us);
            if (status == USBH_EPIPE) {
                s_stats.stalls++;
                if (d) { d->stalls++; }
                usbh_log_push(USBH_LOG_STALL, cur.dev_handle, cur.ep_addr, status, 0, cur.tag, timestamp_us);
            } else {
                usbh_log_push(USBH_LOG_CTRL_ERR, cur.dev_handle, cur.ep_addr, status, 0, cur.tag, timestamp_us);
            }
        }
        emit_ev(cur.owner, vid, pid, USBH_EV_CTRL_DONE, cur.dev_handle, cur.ep_addr,
                status, cur.tag, 0, timestamp_us, NULL, 0);
        return;
    }

    /* CTRL_OP_RAW -> completes with USBH_EV_XFER_DONE */
    if (status == USBH_OK) {
        s_stats.ctrl_ok++;
        if (d) {
            d->consecutive_timeouts = 0;
            d->last_ok_ms = us_to_ms(timestamp_us);
            d->has_ok = 1;
        }
    } else {
        s_stats.ctrl_err++;
        note_err(d, cur.dev_handle, 0, status, timestamp_us);
        if (status == USBH_EPIPE) {
            s_stats.stalls++;
            if (d) { d->stalls++; }
            usbh_log_push(USBH_LOG_STALL, cur.dev_handle, 0, status, 0, cur.tag, timestamp_us);
        } else {
            usbh_log_push(USBH_LOG_CTRL_ERR, cur.dev_handle, 0, status, 0, cur.tag, timestamp_us);
        }
    }
    size_t dlen = (status == USBH_OK && cur.dir_in) ?
                  (actual_len > sizeof(s_ctrl_buf) ? sizeof(s_ctrl_buf) : actual_len) : 0;
    emit_ev(cur.owner, vid, pid, USBH_EV_XFER_DONE, cur.dev_handle, 0,
            status, cur.tag, (status == USBH_OK) ? actual_len : 0, timestamp_us,
            dlen ? s_ctrl_buf : NULL, dlen);
}

/* ---- Public Host Core API ---------------------------------------------- */

int usbh_core_list(usbh_dev_info_t *out, size_t max_n) {
    int count = 0;
    for (int i = 0; i < CONFIG_USBH_MAX_DEVICES; i++) {
        if (!s_devs[i].used) { continue; }
        if (out && (size_t)count < max_n) {
            out[count] = s_devs[i].info;
        }
        count++;
    }
    return count;
}

int usbh_core_dev_info(uint32_t dev_handle, usbh_dev_info_t *out) {
    if (!out) { return USBH_EINVAL; }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    *out = d->info;
    return USBH_OK;
}

int usbh_core_get_config_desc(uint32_t dev_handle, uint8_t *buf, size_t cap) {
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    if (!buf || cap == 0) { return (int)d->cfg_desc_len; }
    size_t n = d->cfg_desc_len < cap ? d->cfg_desc_len : cap;
    memcpy(buf, d->cfg_desc, n);
    return (int)n;
}

uint16_t usbh_core_claimed_mask(uint32_t dev_handle) {
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return 0; }
    uint16_t m = 0;
    for (uint8_t i = 0; i < USBH_MAX_ITF_PER_DEV; i++) {
        if (d->itf_owner[i] != NULL) { m |= (uint16_t)(1u << i); }
    }
    return m;
}

int usbh_core_reset_device(uint32_t dev_handle) {
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    uint8_t daddr = d->daddr;
    uint8_t hub_addr = d->info.hub_addr;
    uint8_t hub_port = d->info.hub_port;
    uint64_t now = usbh_ll_now_us();
    int rc = usbh_ll_reset_device(daddr, hub_addr, hub_port) ? USBH_OK : USBH_EIO;
    s_stats.resets++;
    usbh_log_push(USBH_LOG_RESET, dev_handle, 0, (int8_t)rc,
                  (uint32_t)(((uint32_t)hub_addr << 8) | hub_port),
                  (uintptr_t)d->info.vid, now);
    {
        char det[64];
        snprintf(det, sizeof(det), "h=%lu vid=%04x pid=%04x hub=%u.%u rc=%d",
                 (unsigned long)dev_handle, (unsigned)d->info.vid, (unsigned)d->info.pid,
                 (unsigned)hub_addr, (unsigned)hub_port, rc);
        usbh_crashlog("usb_reset", det);
    }
    return rc;
}

int usbh_core_vbus_set(bool on) {
    if (!usbh_ll_vbus_has_ctrl()) { return USBH_EINVAL; }
    s_vbus_cycle_pending = false;
    int rc = usbh_ll_vbus_set(on) == 0 ? USBH_OK : USBH_EIO;
    usbh_log_push(USBH_LOG_VBUS, 0, 0, (int8_t)rc, on ? 1u : 0u, 0, usbh_ll_now_us());
    return rc;
}

int usbh_core_vbus_cycle(uint32_t off_ms) {
    if (!usbh_ll_vbus_has_ctrl()) { return USBH_EINVAL; }
    if (off_ms == 0 || off_ms > 30000u) { return USBH_EINVAL; }
    if (usbh_ll_vbus_set(false) != 0) { return USBH_EIO; }
    uint64_t now = usbh_ll_now_us();
    s_vbus_cycle_pending = true;
    s_vbus_on_at_us = now + (uint64_t)off_ms * 1000ull;
    s_stats.vbus_cycles++;
    usbh_log_push(USBH_LOG_VBUS, 0, 0, USBH_OK, off_ms, 1u, now);
    {
        char det[48];
        snprintf(det, sizeof(det), "off_ms=%lu", (unsigned long)off_ms);
        usbh_crashlog("vbus_cycle", det);
    }
    return USBH_OK;
}

int usbh_core_claim_interface(void *owner, uint32_t dev_handle, uint8_t itf_num) {
    if (!owner || itf_num >= USBH_MAX_ITF_PER_DEV) { return USBH_EINVAL; }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    if (d->itf_owner[itf_num] != NULL) {
        return (d->itf_owner[itf_num] == owner) ? USBH_OK : USBH_EBUSY;
    }
    if (!parse_and_open_itf(d, itf_num, 0, true)) {
        return USBH_EINVAL;
    }
    d->itf_owner[itf_num] = owner;
    d->itf_alt[itf_num] = 0;
    return USBH_OK;
}

int usbh_core_release_interface(void *owner, uint32_t dev_handle, uint8_t itf_num) {
    if (!owner || itf_num >= USBH_MAX_ITF_PER_DEV) { return USBH_EINVAL; }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    if (d->itf_owner[itf_num] != owner) { return USBH_EBUSY; }
    abort_matching_for_itf(d, itf_num, false);
    d->itf_owner[itf_num] = NULL;
    d->itf_alt[itf_num] = 0;
    for (int ep = 1; ep < 16; ep++) {
        for (int dir = 0; dir < 2; dir++) {
            if (d->ep_itf[ep][dir] == itf_num) {
                d->ep_itf[ep][dir] = 0xFFu;
            }
        }
    }
    return USBH_OK;
}

int usbh_core_control_xfer(void *owner, uint32_t dev_handle,
                           const usbh_setup_t *setup, const uint8_t *out_data,
                           uint32_t timeout_ms, uintptr_t tag) {
    if (!owner || !setup) { return USBH_EINVAL; }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    if (setup->wLength > USBH_CTRL_BUF_MAX) { return USBH_EINVAL; }
    bool dir_in = (setup->bmRequestType & 0x80u) != 0;
    if (!dir_in && setup->wLength > 0 && !out_data) { return USBH_EINVAL; }

    ctrl_req_t r;
    memset(&r, 0, sizeof(r));
    r.op         = CTRL_OP_RAW;
    r.owner      = owner;
    r.dev_handle = dev_handle;
    r.daddr      = d->daddr;
    r.wlength    = setup->wLength;
    r.dir_in     = dir_in;
    r.timeout_ms = timeout_ms;
    r.tag        = tag;
    r.setup[0]   = setup->bmRequestType;
    r.setup[1]   = setup->bRequest;
    r.setup[2]   = (uint8_t)(setup->wValue & 0xFFu);
    r.setup[3]   = (uint8_t)(setup->wValue >> 8);
    r.setup[4]   = (uint8_t)(setup->wIndex & 0xFFu);
    r.setup[5]   = (uint8_t)(setup->wIndex >> 8);
    r.setup[6]   = (uint8_t)(setup->wLength & 0xFFu);
    r.setup[7]   = (uint8_t)(setup->wLength >> 8);
    if (!dir_in && setup->wLength > 0) {
        memcpy(r.out_data, out_data, setup->wLength);
    }
    return ctrl_enqueue(&r);
}

int usbh_core_get_string(void *owner, uint32_t dev_handle,
                         uint8_t str_idx, uint16_t langid, uintptr_t tag) {
    if (!owner || str_idx == 0) { return USBH_EINVAL; }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    if (langid == 0) { langid = 0x0409u; }

    ctrl_req_t r;
    memset(&r, 0, sizeof(r));
    r.op         = CTRL_OP_STRING;
    r.owner      = owner;
    r.dev_handle = dev_handle;
    r.daddr      = d->daddr;
    r.wlength    = 128u;
    r.dir_in     = true;
    r.timeout_ms = USBH_DEFAULT_TIMEOUT_MS;
    r.tag        = tag;
    r.setup[0]   = 0x80u; /* IN, Standard, Device */
    r.setup[1]   = USB_REQ_GET_DESCRIPTOR;
    r.setup[2]   = str_idx;
    r.setup[3]   = USB_DESC_STRING;
    r.setup[4]   = (uint8_t)(langid & 0xFFu);
    r.setup[5]   = (uint8_t)(langid >> 8);
    r.setup[6]   = (uint8_t)(r.wlength & 0xFFu);
    r.setup[7]   = (uint8_t)(r.wlength >> 8);
    return ctrl_enqueue(&r);
}

int usbh_core_set_interface(void *owner, uint32_t dev_handle,
                            uint8_t itf_num, uint8_t alt_setting, uintptr_t tag) {
    if (!owner || itf_num >= USBH_MAX_ITF_PER_DEV) { return USBH_EINVAL; }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    if (d->itf_owner[itf_num] != owner) { return USBH_EBUSY; }
    if (!parse_and_open_itf(d, itf_num, alt_setting, false)) {
        return USBH_EINVAL;
    }

    ctrl_req_t r;
    memset(&r, 0, sizeof(r));
    r.op          = CTRL_OP_SET_ITF;
    r.owner       = owner;
    r.dev_handle  = dev_handle;
    r.daddr       = d->daddr;
    r.itf_num     = itf_num;
    r.alt_setting = alt_setting;
    r.wlength     = 0;
    r.dir_in      = false;
    r.timeout_ms  = USBH_DEFAULT_TIMEOUT_MS;
    r.tag         = tag;
    r.setup[0]    = 0x01u; /* OUT, Standard, Interface */
    r.setup[1]    = USB_REQ_SET_INTERFACE;
    r.setup[2]    = alt_setting;
    r.setup[3]    = 0;
    r.setup[4]    = itf_num;
    r.setup[5]    = 0;
    r.setup[6]    = 0;
    r.setup[7]    = 0;
    return ctrl_enqueue(&r);
}

int usbh_core_clear_halt(void *owner, uint32_t dev_handle,
                         uint8_t ep_addr, uintptr_t tag) {
    if (!owner || (ep_addr & 0x0Fu) == 0) { return USBH_EINVAL; }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    if (!ep_owned_by(d, ep_addr, owner)) { return USBH_EBUSY; }

    ctrl_req_t r;
    memset(&r, 0, sizeof(r));
    r.op         = CTRL_OP_CLEAR_HALT;
    r.owner      = owner;
    r.dev_handle = dev_handle;
    r.daddr      = d->daddr;
    r.ep_addr    = ep_addr;
    r.wlength    = 0;
    r.dir_in     = false;
    r.timeout_ms = USBH_DEFAULT_TIMEOUT_MS;
    r.tag        = tag;
    r.setup[0]   = 0x02u; /* OUT, Standard, Endpoint */
    r.setup[1]   = USB_REQ_CLEAR_FEATURE;
    r.setup[2]   = USB_FEAT_ENDPOINT_HALT;
    r.setup[3]   = 0;
    r.setup[4]   = ep_addr;
    r.setup[5]   = 0;
    r.setup[6]   = 0;
    r.setup[7]   = 0;
    return ctrl_enqueue(&r);
}

int usbh_core_xfer(void *owner, uint32_t dev_handle, uint8_t ep_addr,
                   uint8_t *buf, uint16_t len, uint32_t timeout_ms, uintptr_t tag) {
    if (!owner || (ep_addr & 0x0Fu) == 0 || len > USBH_XFER_BUF_MAX) {
        return USBH_EINVAL;
    }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d || d->ep_dead) { return USBH_ENODEV; }
    if (!ep_owned_by(d, ep_addr, owner)) { return USBH_EBUSY; }

    bool is_in = (ep_addr & 0x80u) != 0;
    if (!is_in && len > 0 && !buf) { return USBH_EINVAL; }

    /* One in-flight transfer per (daddr, ep_addr) at a time. */
    int free_idx = -1;
    for (uint32_t i = 0; i < USBH_XFER_SLOTS; i++) {
        if (s_xfers[i].used) {
            if (s_xfers[i].daddr == d->daddr && s_xfers[i].ep_addr == ep_addr) {
                return USBH_EBUSY;
            }
        } else if (free_idx < 0) {
            free_idx = (int)i;
        }
    }
    if (free_idx < 0) { return USBH_ENOMEM; }

    xfer_slot_t *x = &s_xfers[free_idx];
    uint32_t gen = x->gen + 1u;
    if (gen == 0) { gen = 1u; }
    x->used       = true;
    x->aborting   = false;
    x->gen        = gen;
    x->owner      = owner;
    x->dev_handle = dev_handle;
    x->daddr      = d->daddr;
    x->ep_addr    = ep_addr;
    x->user_buf   = is_in ? buf : NULL;
    x->req_len    = len;
    x->tag        = tag;
    uint32_t tmo  = timeout_ms ? timeout_ms : USBH_DEFAULT_TIMEOUT_MS;
    x->deadline_us = usbh_ll_now_us() + (uint64_t)tmo * 1000ull;

    if (!is_in && len > 0) {
        memcpy(x->buf, buf, len);
    }

    uintptr_t tok = ((uintptr_t)gen << 8) | (uintptr_t)free_idx;
    if (!usbh_ll_submit_xfer(d->daddr, ep_addr, x->buf, len, tok)) {
        x->used = false;
        x->user_buf = NULL;
        return USBH_EIO;
    }
    return USBH_OK;
}

int usbh_core_intr_stream(void *owner, uint32_t dev_handle, uint8_t ep_in,
                          uint16_t max_len, bool enable, uintptr_t tag) {
    if (!owner || (ep_in & 0x80u) == 0 || (ep_in & 0x0Fu) == 0) {
        return USBH_EINVAL;
    }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    if (!ep_owned_by(d, ep_in, owner)) { return USBH_EBUSY; }

    int match = -1, free_idx = -1;
    for (uint32_t i = 0; i < USBH_MAX_STREAMS; i++) {
        if (s_streams[i].active && s_streams[i].dev_handle == dev_handle &&
            s_streams[i].ep_in == ep_in) {
            match = (int)i;
            break;
        }
        if (!s_streams[i].active && !s_streams[i].aborting && free_idx < 0) {
            free_idx = (int)i;
        }
    }

    if (!enable) {
        if (match < 0) { return USBH_OK; }
        stop_stream_slot(&s_streams[match], true);
        return USBH_OK;
    }

    if (max_len == 0 || max_len > USBH_INTR_BUF_MAX) { return USBH_EINVAL; }
    if (d->ep_dead) { return USBH_ENODEV; }

    int idx = (match >= 0) ? match : free_idx;
    if (idx < 0) { return USBH_ENOMEM; }

    stream_slot_t *st = &s_streams[idx];
    if (match >= 0 && st->inflight) {
        st->tag = tag;
        return USBH_OK;
    }
    st->active           = true;
    st->inflight         = false;
    st->need_arm         = true;
    st->aborting         = false;
    st->owner            = owner;
    st->dev_handle       = dev_handle;
    st->daddr            = d->daddr;
    st->ep_in            = ep_in;
    st->max_len          = max_len;
    st->tag              = tag;
    st->consec_dead      = 0;
    st->backoff_until_us = 0;
    return USBH_OK;
}

int usbh_core_cancel(void *owner, uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag) {
    if (!owner) { return USBH_EINVAL; }
    int cancelled = 0;
    for (uint32_t i = 0; i < USBH_XFER_SLOTS; i++) {
        xfer_slot_t *x = &s_xfers[i];
        if (!x->used || x->aborting || x->owner != owner || x->dev_handle != dev_handle) {
            continue;
        }
        if (ep_addr != 0 && x->ep_addr != ep_addr) { continue; }
        if (tag != 0 && x->tag != tag) { continue; }
        abort_xfer_slot(x, USBH_ECANCEL, true, true);
        cancelled++;
    }
    if (ep_addr == 0) {
        uint8_t n = s_ctrl_count;
        for (uint8_t k = 0; k < n; k++) {
            uint8_t idx = (uint8_t)((s_ctrl_tail + k) % USBH_CTRL_Q_LEN);
            if (s_ctrl_q[idx].used && s_ctrl_q[idx].owner == owner &&
                s_ctrl_q[idx].dev_handle == dev_handle &&
                (tag == 0 || s_ctrl_q[idx].tag == tag)) {
                ctrl_req_t q = s_ctrl_q[idx];
                s_ctrl_q[idx].used = false;
                uint8_t kind = (q.op == CTRL_OP_RAW) ? USBH_EV_XFER_DONE : USBH_EV_CTRL_DONE;
                dev_slot_t *d = dev_by_handle(dev_handle);
                emit_ev(owner, d ? d->info.vid : 0, d ? d->info.pid : 0,
                        kind, dev_handle, 0, USBH_ECANCEL, q.tag, 0,
                        usbh_ll_now_us(), NULL, 0);
                cancelled++;
            }
        }
    }
    return cancelled;
}

void usbh_core_release_owner(void *owner) {
    if (!owner) { return; }

    /* Abort all in-flight transfers belonging to owner (without notifying). */
    for (uint32_t i = 0; i < USBH_XFER_SLOTS; i++) {
        xfer_slot_t *x = &s_xfers[i];
        if (x->used && !x->aborting && x->owner == owner) {
            abort_xfer_slot(x, USBH_ECANCEL, false, true);
        }
    }

    /* Stop all Interrupt IN streams belonging to owner. */
    for (uint32_t i = 0; i < USBH_MAX_STREAMS; i++) {
        if (s_streams[i].active && s_streams[i].owner == owner) {
            stop_stream_slot(&s_streams[i], true);
        }
    }

    /* Cancel active & queued control requests belonging to owner. */
    if (s_ctrl_active && s_ctrl_cur.owner == owner) {
        uint8_t daddr = s_ctrl_cur.daddr;
        s_ctrl_gen++;
        s_ctrl_active = false;
        s_stats.aborts++;
        (void)usbh_ll_abort_xfer(daddr, 0);
    }
    uint8_t n = s_ctrl_count;
    for (uint8_t k = 0; k < n; k++) {
        uint8_t idx = (uint8_t)((s_ctrl_tail + k) % USBH_CTRL_Q_LEN);
        if (s_ctrl_q[idx].used && s_ctrl_q[idx].owner == owner) {
            s_ctrl_q[idx].used = false;
        }
    }

    /* Release every interface owned by owner across all devices. */
    for (int i = 0; i < CONFIG_USBH_MAX_DEVICES; i++) {
        dev_slot_t *d = &s_devs[i];
        if (!d->used) { continue; }
        for (uint8_t itf = 0; itf < USBH_MAX_ITF_PER_DEV; itf++) {
            if (d->itf_owner[itf] == owner) {
                d->itf_owner[itf] = NULL;
                d->itf_alt[itf] = 0;
                for (int ep = 1; ep < 16; ep++) {
                    for (int dir = 0; dir < 2; dir++) {
                        if (d->ep_itf[ep][dir] == itf) {
                            d->ep_itf[ep][dir] = 0xFFu;
                        }
                    }
                }
            }
        }
    }
}

void usbh_core_stats(usbh_core_stats_t *out) {
    if (out) { *out = s_stats; }
}

void usbh_core_note_event_drop(void) {
    s_stats.event_drops++;
}

int usbh_core_dev_stats(uint32_t dev_handle, usbh_dev_stats_t *out) {
    if (!out) { return USBH_EINVAL; }
    dev_slot_t *d = dev_by_handle(dev_handle);
    if (!d) { return USBH_ENODEV; }
    memset(out, 0, sizeof(*out));
    out->tx_ok                = d->tx_ok;
    out->tx_err               = d->tx_err;
    out->rx_ok                = d->rx_ok;
    out->rx_err               = d->rx_err;
    out->timeouts             = d->timeouts;
    out->stalls               = d->stalls;
    out->consecutive_timeouts = d->consecutive_timeouts;
    out->last_ok_ms           = d->last_ok_ms;
    out->last_err_ms          = d->last_err_ms;
    out->last_err_code        = d->last_err_code;
    out->last_err_ep          = d->last_err_ep;
    out->ep_dead              = d->ep_dead ? 1u : 0u;
    out->has_ok               = d->has_ok;

    uint32_t mask = 0;
    for (uint32_t i = 0; i < USBH_XFER_SLOTS; i++) {
        if (s_xfers[i].used && !s_xfers[i].aborting && s_xfers[i].dev_handle == dev_handle) {
            uint8_t epn = s_xfers[i].ep_addr & 0x0Fu;
            uint8_t shift = (s_xfers[i].ep_addr & 0x80u) ? (uint8_t)(epn + 16u) : epn;
            mask |= (1u << shift);
        }
    }
    for (uint32_t i = 0; i < USBH_MAX_STREAMS; i++) {
        if (s_streams[i].active && s_streams[i].inflight && s_streams[i].dev_handle == dev_handle) {
            uint8_t epn = s_streams[i].ep_in & 0x0Fu;
            mask |= (1u << (epn + 16u));
        }
    }
    if (s_ctrl_active && s_ctrl_cur.dev_handle == dev_handle) {
        mask |= 1u;
    }
    out->in_flight_ep_mask = mask;
    return USBH_OK;
}

size_t usbh_core_log_read(usbh_log_entry_t *out, size_t max_n,
                          uint32_t *total_seq, bool clear) {
    if (total_seq) { *total_seq = s_log_seq; }
    size_t cnt = s_log_count;
    if (cnt > max_n) { cnt = max_n; }
    if (out && cnt > 0) {
        /* Read oldest-to-newest (most recent `cnt` entries if max_n < s_log_count). */
        uint32_t start = s_log_seq - (uint32_t)cnt;
        for (size_t i = 0; i < cnt; i++) {
            out[i] = s_log[(start + (uint32_t)i) % USBH_LOG_CAP];
        }
    }
    if (clear) {
        s_log_count = 0;
    }
    return cnt;
}

#ifdef USBH_HOST_TEST
void usbh_core_set_crashlog_hook(usbh_crashlog_hook_fn fn) {
    s_crashlog_hook = fn;
}
#endif

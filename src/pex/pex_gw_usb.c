/*
 * PEX Host ABI Group 20 ("usb" v1.0): libusb-equivalent async USB Host API.
 *
 * Mirrors src/pex/pex_gw_bt.c:
 *   - Buffers USB events in a static ring, protecting ATTACH/DETACH/OVER_LIMIT
 *     control events over data events on overflow.
 *   - Dispatches callbacks strictly from pex_gw_usb_poll() (called inside
 *     pex_gw_poll() on core0) via pex_call().
 *   - Auto-cancels all transfers, stops streams, removes listeners, and
 *     releases claimed interfaces on module stop/unload/slice!
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "autoconf.h"
#if CONFIG_PSRAM
#include "mem/psram.h"
#endif
#include "pex/pex_gw.h"
#include "usb/usb_role.h"
#include "usb/usbh_core.h"

#define USB_LISTENERS  8
#if defined(PICO_RP2040) && PICO_RP2040
#define USB_QDEPTH     8
#define USB_QDATA      256u
#else
#define USB_QDEPTH     16
#define USB_QDATA      1088u
#endif

typedef struct {
    int        id;
    pex_mod_t *mod;
    pex_usb_fn fn;
    void      *arg;
    uint16_t   vid;
    uint16_t   pid;
} usb_listener_t;

typedef struct {
    void           *owner; /* NULL = broadcast hotplug; else target pex_mod_t * */
    uint16_t        vid;
    uint16_t        pid;
    pex_usb_event_t ev;
    uint16_t        data_len;
    uint8_t         data[USB_QDATA];
} usb_qent_t;

static usb_listener_t s_l[USB_LISTENERS];
static int            s_next_id = 1;
#if CONFIG_PSRAM
static usb_qent_t    *s_q;
#else
static usb_qent_t     s_q[USB_QDEPTH];
#endif
static uint32_t       s_qhead, s_qtail, s_dropped;
static bool           s_sink_installed;

static bool usb_q_ready(void) {
#if CONFIG_PSRAM
    if (!s_q) {
        size_t sz = sizeof(usb_qent_t) * (size_t)USB_QDEPTH;
        s_q = (usb_qent_t *)psram_alloc(sz, (void *)&s_q);
        if (!s_q) { s_q = (usb_qent_t *)calloc(USB_QDEPTH, sizeof(usb_qent_t)); }
    }
    return s_q != NULL;
#else
    return true;
#endif
}

uint32_t pex_gw_usb_dropped(void) {
    return s_dropped;
}

static bool is_ctrl_event(uint8_t kind) {
    return kind == PEX_USB_EV_ATTACH ||
           kind == PEX_USB_EV_DETACH ||
           kind == PEX_USB_EV_OVER_LIMIT;
}

static bool listener_matches(const usb_listener_t *l, void *owner,
                             uint16_t vid, uint16_t pid, uint8_t kind) {
    if (!l->fn) { return false; }
    if (!is_ctrl_event(kind) && owner != NULL && l->mod != (pex_mod_t *)owner) {
        return false;
    }
    if (l->vid == 0 && l->pid == 0) { return true; }
    if (l->vid != 0 && l->vid != vid) { return false; }
    if (l->pid != 0 && l->pid != pid) { return false; }
    return true;
}

static bool any_listener_matches(void *owner, uint16_t vid, uint16_t pid, uint8_t kind) {
    for (int i = 0; i < USB_LISTENERS; i++) {
        if (listener_matches(&s_l[i], owner, vid, pid, kind)) {
            return true;
        }
    }
    return false;
}

static void on_core_event(void *owner, uint16_t vid, uint16_t pid,
                          const usbh_event_t *ev, const uint8_t *data,
                          size_t data_len) {
    if (!ev || !any_listener_matches(owner, vid, pid, ev->kind)) {
        return;
    }
    if (!usb_q_ready()) {
        s_dropped++;
        usbh_core_note_event_drop();
        return;
    }
    if (s_qhead - s_qtail >= USB_QDEPTH) {
        /* Protect ATTACH/DETACH/OVER_LIMIT over data events on overflow. */
        uint32_t victim = s_qhead;
        for (uint32_t i = s_qtail; i != s_qhead; i++) {
            if (!is_ctrl_event(s_q[i % USB_QDEPTH].ev.kind)) {
                victim = i;
                break;
            }
        }
        if (victim == s_qhead) {
            if (!is_ctrl_event(ev->kind)) {
                s_dropped++;
                usbh_core_note_event_drop();
                return;
            }
            victim = s_qtail;
        }
        for (uint32_t i = victim; i != s_qtail; i--) {
            s_q[i % USB_QDEPTH] = s_q[(i - 1u) % USB_QDEPTH];
        }
        s_qtail++;
        s_dropped++;
        usbh_core_note_event_drop();
        if ((s_dropped & (s_dropped - 1u)) == 0) {
            printf("pex: usb event queue full, %lu dropped\n", (unsigned long)s_dropped);
        }
    }

    usb_qent_t *e = &s_q[s_qhead++ % USB_QDEPTH];
    e->owner = owner;
    e->vid   = vid;
    e->pid   = pid;
    e->ev.kind         = ev->kind;
    e->ev.ep_addr      = ev->ep_addr;
    e->ev.status       = ev->status;
    e->ev._pad         = 0;
    e->ev.dev_handle   = ev->dev_handle;
    e->ev.tag          = ev->tag;
    e->ev.actual_len   = ev->actual_len;
    e->ev.timestamp_us = ev->timestamp_us;
    size_t copy = data_len > USB_QDATA ? USB_QDATA : data_len;
    e->data_len = (uint16_t)copy;
    if (data && copy > 0) {
        memcpy(e->data, data, copy);
    }
}

static void ensure_sink(void) {
    if (!s_sink_installed) {
        usbh_core_set_event_sink(on_core_event);
        s_sink_installed = true;
    }
}

void pex_gw_usb_poll(void) {
    ensure_sink();
    if (!usb_q_ready()) { return; }
    /* Static dispatch staging buffer to keep core0 stack lean. */
    static uint8_t s_dispatch_buf[USB_QDATA];

    while (s_qtail != s_qhead) {
        usb_qent_t *e = &s_q[s_qtail++ % USB_QDEPTH];
        void *owner = e->owner;
        uint16_t vid = e->vid;
        uint16_t pid = e->pid;
        pex_usb_event_t ev = e->ev;
        uint16_t dlen = e->data_len;
        if (dlen > 0) {
            memcpy(s_dispatch_buf, e->data, dlen);
        }
        const uint8_t *dptr = dlen > 0 ? s_dispatch_buf : NULL;

        for (int i = 0; i < USB_LISTENERS; i++) {
            usb_listener_t *l = &s_l[i];
            if (!listener_matches(l, owner, vid, pid, ev.kind)) { continue; }
            if (!l->mod) {
                l->fn(&ev, dptr, l->arg);
                continue;
            }
            pex_call(l->mod, (uint32_t)(uintptr_t)l->fn,
                     (uint32_t)(uintptr_t)&ev,
                     (uint32_t)(uintptr_t)dptr,
                     (uint32_t)(uintptr_t)l->arg, 0);
        }
    }
}

void pex_gw_usb_unload(pex_mod_t *m) {
    if (!m) { return; }
    for (int i = 0; i < USB_LISTENERS; i++) {
        if (s_l[i].fn && s_l[i].mod == m) {
            memset(&s_l[i], 0, sizeof(s_l[i]));
        }
    }
    usbh_core_release_owner(m);
}

static int map_core_rc(int rc) {
    switch (rc) {
        case USBH_OK:        return PEX_USB_OK;
        case USBH_EPIPE:     return PEX_USB_EPIPE;
        case USBH_ETIMEDOUT: return PEX_USB_ETIMEDOUT;
        case USBH_ENODEV:    return PEX_USB_ENODEV;
        case USBH_EIO:       return PEX_USB_EIO;
        case USBH_ECANCEL:   return PEX_USB_ECANCEL;
        case USBH_EBUSY:     return PEX_USB_EBUSY;
        case USBH_EINVAL:    return PEX_USB_EINVAL;
        case USBH_ENOMEM:    return PEX_USB_ENOMEM;
        default:             return PEX_USB_EIO;
    }
}

static void *cur_owner(void) {
    pex_mod_t *m = pex_self();
    return m ? (void *)m : (void *)&s_next_id;
}

/* ---- PEX Group 20 (usb v1.0) API functions ----------------------------- */

int pex_usb_host_info(pex_usb_host_info_t *out) {
    if (!out) { return PEX_USB_EINVAL; }
    usb_host_info_t hi;
    usb_host_info(&hi);
    out->backend     = hi.backend;
    out->max_devices = hi.max_devices;
    out->max_hubs    = hi.max_hubs;
    out->vbus_ctrl   = hi.vbus_ctrl;
    out->vbus_on     = hi.vbus_on;
    out->dual_role   = hi.dual_role;
    out->flags       = hi.flags;
    return PEX_USB_OK;
}

int pex_usb_vbus_set(int on) {
    return map_core_rc(usbh_core_vbus_set(on != 0));
}

int pex_usb_vbus_cycle(uint32_t off_ms) {
    return map_core_rc(usbh_core_vbus_cycle(off_ms));
}

int pex_usb_list(pex_usb_dev_info_t *out, size_t max_n) {
    usbh_dev_info_t tmp[CONFIG_USBH_MAX_DEVICES];
    int n = usbh_core_list(tmp, CONFIG_USBH_MAX_DEVICES);
    if (out && max_n > 0) {
        size_t copy = (size_t)n < max_n ? (size_t)n : max_n;
        for (size_t i = 0; i < copy; i++) {
            out[i].handle       = tmp[i].handle;
            out[i].vid          = tmp[i].vid;
            out[i].pid          = tmp[i].pid;
            out[i].bcd_device   = tmp[i].bcd_device;
            out[i].dev_class    = tmp[i].dev_class;
            out[i].dev_subclass = tmp[i].dev_subclass;
            out[i].dev_proto    = tmp[i].dev_proto;
            out[i].speed        = tmp[i].speed;
            out[i].num_itf      = tmp[i].num_itf;
            out[i].hub_addr     = tmp[i].hub_addr;
            out[i].hub_port     = tmp[i].hub_port;
            out[i].idx_mfr      = tmp[i].idx_mfr;
            out[i].idx_prod     = tmp[i].idx_prod;
            out[i].idx_serial   = tmp[i].idx_serial;
            out[i]._pad         = 0;
        }
    }
    return n;
}

int pex_usb_dev_info(uint32_t dev_handle, pex_usb_dev_info_t *out) {
    if (!out) { return PEX_USB_EINVAL; }
    usbh_dev_info_t tmp;
    int rc = usbh_core_dev_info(dev_handle, &tmp);
    if (rc != USBH_OK) { return map_core_rc(rc); }
    out->handle       = tmp.handle;
    out->vid          = tmp.vid;
    out->pid          = tmp.pid;
    out->bcd_device   = tmp.bcd_device;
    out->dev_class    = tmp.dev_class;
    out->dev_subclass = tmp.dev_subclass;
    out->dev_proto    = tmp.dev_proto;
    out->speed        = tmp.speed;
    out->num_itf      = tmp.num_itf;
    out->hub_addr     = tmp.hub_addr;
    out->hub_port     = tmp.hub_port;
    out->idx_mfr      = tmp.idx_mfr;
    out->idx_prod     = tmp.idx_prod;
    out->idx_serial   = tmp.idx_serial;
    out->_pad         = 0;
    return PEX_USB_OK;
}

int pex_usb_get_config_desc(uint32_t dev_handle, uint8_t *buf, size_t cap) {
    int rc = usbh_core_get_config_desc(dev_handle, buf, cap);
    return rc < 0 ? map_core_rc(rc) : rc;
}

int pex_usb_reset_device(uint32_t dev_handle) {
    return map_core_rc(usbh_core_reset_device(dev_handle));
}

int pex_usb_claim_interface(uint32_t dev_handle, uint8_t itf_num) {
    return map_core_rc(usbh_core_claim_interface(cur_owner(), dev_handle, itf_num));
}

int pex_usb_release_interface(uint32_t dev_handle, uint8_t itf_num) {
    return map_core_rc(usbh_core_release_interface(cur_owner(), dev_handle, itf_num));
}

int pex_usb_set_interface(uint32_t dev_handle, uint8_t itf_num, uint8_t alt_setting, uintptr_t tag) {
    return map_core_rc(usbh_core_set_interface(cur_owner(), dev_handle, itf_num, alt_setting, tag));
}

int pex_usb_clear_halt(uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag) {
    return map_core_rc(usbh_core_clear_halt(cur_owner(), dev_handle, ep_addr, tag));
}

int pex_usb_listen(uint16_t vid, uint16_t pid, pex_usb_fn fn, void *arg) {
    if (!fn) { return PEX_USB_EINVAL; }
    ensure_sink();
    for (int i = 0; i < USB_LISTENERS; i++) {
        if (!s_l[i].fn) {
            s_l[i].id  = s_next_id++;
            s_l[i].mod = pex_self();
            s_l[i].fn  = fn;
            s_l[i].arg = arg;
            s_l[i].vid = vid;
            s_l[i].pid = pid;
            return s_l[i].id;
        }
    }
    return PEX_USB_ENOMEM;
}

int pex_usb_unlisten(int listener_id) {
    pex_mod_t *me = pex_self();
    for (int i = 0; i < USB_LISTENERS; i++) {
        if (s_l[i].fn && s_l[i].id == listener_id && s_l[i].mod == me) {
            memset(&s_l[i], 0, sizeof(s_l[i]));
            return PEX_USB_OK;
        }
    }
    return PEX_USB_EINVAL;
}

int pex_usb_control_xfer(uint32_t dev_handle, const pex_usb_setup_t *setup,
                         const uint8_t *out_data, uint32_t timeout_ms, uintptr_t tag) {
    if (!setup) { return PEX_USB_EINVAL; }
    usbh_setup_t s = {
        .bmRequestType = setup->bmRequestType,
        .bRequest      = setup->bRequest,
        .wValue        = setup->wValue,
        .wIndex        = setup->wIndex,
        .wLength       = setup->wLength,
    };
    return map_core_rc(usbh_core_control_xfer(cur_owner(), dev_handle, &s, out_data, timeout_ms, tag));
}

int pex_usb_get_string(uint32_t dev_handle, uint8_t str_idx, uint16_t langid, uintptr_t tag) {
    return map_core_rc(usbh_core_get_string(cur_owner(), dev_handle, str_idx, langid, tag));
}

int pex_usb_xfer(uint32_t dev_handle, uint8_t ep_addr, uint8_t *buf, uint16_t len,
                 uint32_t timeout_ms, uintptr_t tag) {
    return map_core_rc(usbh_core_xfer(cur_owner(), dev_handle, ep_addr, buf, len, timeout_ms, tag));
}

int pex_usb_intr_stream(uint32_t dev_handle, uint8_t ep_in, uint16_t max_len,
                        int enable, uintptr_t tag) {
    return map_core_rc(usbh_core_intr_stream(cur_owner(), dev_handle, ep_in, max_len, enable != 0, tag));
}

int pex_usb_cancel(uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag) {
    int rc = usbh_core_cancel(cur_owner(), dev_handle, ep_addr, tag);
    return rc < 0 ? map_core_rc(rc) : rc;
}

/*
 * Generic USB Host Core for ESP32-C5 / ESP32-C6 (MAX3421E backend).
 *
 * - Single catch-all TinyUSB class driver (usbh_app_driver_get_cb) capturing
 *   all non-hub devices while TinyUSB's built-in hub driver manages hubs.
 * - Monotonic dev_handle = (mount_gen << 8) | daddr.
 * - Cached device descriptor (18 B) + raw configuration descriptor (up to 512 B).
 * - Per-interface ownership table & alt-setting endpoint management.
 * - Serialized global EP0 control queue (never re-enters TinyUSB in callbacks).
 * - Internal-RAM DMA-safe bounce buffers for all control/bulk/interrupt xfers
 *   (essential when ESP32-C5 PEX pool lives in PSRAM).
 * - Host-enforced transfer deadlines with tuh_edpt_abort_xfer() + monotonic
 *   transfer generation validation.
 * - Dead-endpoint cutoff (DEAD_XFER_LIMIT = 8) & auto-rearming Interrupt IN
 *   streaming with 1 s dead-poll backoff.
 * - Lifecycle-preserving event ring buffer (ATTACH/DETACH/OVER_LIMIT evict
 *   oldest data event on overflow).
 * - Built-in JSON-RPC ops: usb.info, usb.devices, usb.vbus, usb.reset.
 */
#include "sdkconfig.h"

#if CONFIG_BTGW_USBH_MAX3421

#include "usb/usbh_esp_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "tusb.h"
#include "host/hcd.h"
#include "host/usbh_pvt.h"

static const char *TAG = "usbh_core";

int pex_json_int(const char *json, const char *path, int64_t *out);
int pex_json_bool(const char *json, const char *path, int *out);

/* ---- Limits & constants --------------------------------------------------- */

#define USBH_DEV_SLOTS        CFG_TUH_DEVICE_MAX /* CONFIG_BTGW_USBH_MAX_DEVICES + 1 */
#define USBH_CFG_DESC_MAX     512u
#define USBH_MAX_ITFS         8u
#define USBH_MAX_EPS          8u
#define USBH_CTRL_Q_LEN       8u
#define USBH_CTRL_BUF_SZ      256u
#define USBH_XFER_SLOTS       8u
#define USBH_XFER_INLINE_SZ   256u
#define USBH_XFER_MAX_SZ      2048u
#define USBH_INTR_STREAMS     4u
#define USBH_INTR_BUF_SZ      64u
#define USBH_EVQ_CAP          12u
#define USBH_DEAD_XFER_LIMIT  8u
#define USBH_INTR_BACKOFF_US  1000000ULL

/* ---- Device registry ------------------------------------------------------ */

typedef struct {
    bool               has_dev_desc;
    bool               mounted;
    bool               over_limit;
    uint8_t            daddr;
    uint32_t           handle;
    tusb_desc_device_t dev_desc;
    uint8_t            cfg_desc[USBH_CFG_DESC_MAX];
    uint16_t           cfg_len;
    uint8_t            num_itf;
    uint8_t            hub_addr;
    uint8_t            hub_port;
    uint8_t            speed;
    void              *itf_owner[USBH_MAX_ITFS];
    uint8_t            itf_alt[USBH_MAX_ITFS];
    uint8_t            ep_itf[USBH_MAX_EPS][2];
    uint8_t            ep_err[USBH_MAX_EPS][2];
} usbh_dev_slot_t;

typedef enum {
    CTRL_KIND_RAW = 0,
    CTRL_KIND_GET_STRING,
    CTRL_KIND_SET_ITF,
    CTRL_KIND_CLEAR_HALT,
} ctrl_kind_t;

typedef struct {
    bool                   used;
    bool                   in_flight;
    ctrl_kind_t            kind;
    uint32_t               gen;
    uint32_t               dev_handle;
    uint8_t                daddr;
    uint8_t                aux_a; /* itf_num or ep_addr */
    uint8_t                aux_b; /* alt_setting */
    void                  *owner;
    uintptr_t              tag;
    uint32_t               timeout_ms;
    uint64_t               deadline_us;
    tusb_control_request_t setup;
    uint8_t                buf[USBH_CTRL_BUF_SZ];
} ctrl_slot_t;

typedef struct {
    bool      active;
    uint32_t  gen;
    uint32_t  dev_handle;
    uint8_t   daddr;
    uint8_t   ep_addr;
    void     *owner;
    uintptr_t tag;
    uint8_t  *user_buf;
    uint16_t  len;
    uint64_t  deadline_us;
    uint8_t  *bounce;      /* points to inline_buf or internal heap bounce */
    uint8_t  *heap_bounce;
    uint8_t   inline_buf[USBH_XFER_INLINE_SZ];
} xfer_slot_t;

typedef struct {
    bool      active;
    bool      in_flight;
    uint32_t  gen;
    uint32_t  dev_handle;
    uint8_t   daddr;
    uint8_t   ep_in;
    uint16_t  max_len;
    void     *owner;
    uintptr_t tag;
    uint64_t  rearm_due_us;
    uint8_t   buf[USBH_INTR_BUF_SZ];
} intr_stream_t;

static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_ev_lock;

static usbh_dev_slot_t   s_devs[USBH_DEV_SLOTS];
static uint32_t          s_mount_gen;
static uint32_t          s_xfer_gen;
static uint32_t          s_ctrl_gen;

static ctrl_slot_t       s_ctrl_q[USBH_CTRL_Q_LEN];
static uint8_t           s_ctrl_head;
static uint8_t           s_ctrl_count;

static xfer_slot_t       s_xfers[USBH_XFER_SLOTS];
static intr_stream_t     s_streams[USBH_INTR_STREAMS];

static usbh_esp_ev_item_t s_evq[USBH_EVQ_CAP];
static uint8_t            s_ev_head;
static uint8_t            s_ev_count;
static uint32_t           s_ev_drops;

static inline uint64_t now_us(void) {
    return (uint64_t)esp_timer_get_time();
}

static uint32_t next_gen(uint32_t *counter) {
    uint32_t g = ++(*counter);
    if ((g & 0x00FFFFFFu) == 0u) {
        g = ++(*counter);
    }
    return g & 0x00FFFFFFu;
}

void usbh_esp_lock(void) {
    if (s_lock) { xSemaphoreTakeRecursive(s_lock, portMAX_DELAY); }
}

void usbh_esp_unlock(void) {
    if (s_lock) { xSemaphoreGiveRecursive(s_lock); }
}

/* ---- Event ring (lifecycle-protected) ------------------------------------- */

static bool is_lifecycle_ev(uint8_t kind) {
    return kind == PEX_USB_EV_ATTACH ||
           kind == PEX_USB_EV_DETACH ||
           kind == PEX_USB_EV_OVER_LIMIT;
}

static void ev_item_release_heap(usbh_esp_ev_item_t *it) {
    if (it->heap_data) {
        heap_caps_free(it->heap_data);
        it->heap_data = NULL;
    }
}

static void ev_push(const pex_usb_event_t *ev, void *owner, uint16_t vid, uint16_t pid,
                    const uint8_t *data, uint32_t data_len,
                    uint8_t *user_buf, uint16_t user_buf_cap) {
    if (!s_ev_lock) { return; }
    xSemaphoreTake(s_ev_lock, portMAX_DELAY);

    if (s_ev_count >= USBH_EVQ_CAP) {
        if (is_lifecycle_ev(ev->kind)) {
            /* Evict oldest non-lifecycle (data) event to preserve ATTACH/DETACH. */
            int victim = -1;
            for (uint8_t i = 0; i < s_ev_count; i++) {
                uint8_t idx = (uint8_t)((s_ev_head + i) % USBH_EVQ_CAP);
                if (!is_lifecycle_ev(s_evq[idx].ev.kind)) {
                    victim = (int)i;
                    break;
                }
            }
            if (victim < 0) { victim = 0; }
            uint8_t vidx = (uint8_t)((s_ev_head + (uint8_t)victim) % USBH_EVQ_CAP);
            ev_item_release_heap(&s_evq[vidx]);
            for (uint8_t i = (uint8_t)victim; i + 1u < s_ev_count; i++) {
                uint8_t dst = (uint8_t)((s_ev_head + i) % USBH_EVQ_CAP);
                uint8_t src = (uint8_t)((s_ev_head + i + 1u) % USBH_EVQ_CAP);
                s_evq[dst] = s_evq[src];
                if (s_evq[dst].data == s_evq[src].inline_data) {
                    s_evq[dst].data = s_evq[dst].inline_data;
                }
            }
            s_ev_count--;
            s_ev_drops++;
        } else {
            s_ev_drops++;
            xSemaphoreGive(s_ev_lock);
            return;
        }
    }

    uint8_t tail = (uint8_t)((s_ev_head + s_ev_count) % USBH_EVQ_CAP);
    usbh_esp_ev_item_t *slot = &s_evq[tail];
    memset(slot, 0, sizeof *slot);
    slot->ev           = *ev;
    slot->owner        = owner;
    slot->vid          = vid;
    slot->pid          = pid;
    slot->user_buf     = user_buf;
    slot->user_buf_cap = user_buf_cap;

    if (data && data_len > 0u) {
        if (data_len <= sizeof slot->inline_data) {
            memcpy(slot->inline_data, data, data_len);
            slot->data = slot->inline_data;
        } else {
            uint8_t *h = (uint8_t *)heap_caps_malloc(data_len, MALLOC_CAP_8BIT);
            if (h) {
                memcpy(h, data, data_len);
                slot->heap_data = h;
                slot->data = h;
            } else {
                uint32_t clamp = (uint32_t)sizeof slot->inline_data;
                memcpy(slot->inline_data, data, clamp);
                slot->data = slot->inline_data;
                slot->ev.actual_len = clamp;
            }
        }
    }

    s_ev_count++;
    xSemaphoreGive(s_ev_lock);
}

bool usbh_esp_ev_pop(usbh_esp_ev_item_t *out) {
    if (!s_ev_lock || !out) { return false; }
    xSemaphoreTake(s_ev_lock, portMAX_DELAY);
    if (s_ev_count == 0u) {
        xSemaphoreGive(s_ev_lock);
        return false;
    }
    usbh_esp_ev_item_t *src = &s_evq[s_ev_head];
    *out = *src;
    if (src->data == src->inline_data) {
        out->data = out->inline_data;
    }
    src->heap_data = NULL;
    s_ev_head = (uint8_t)((s_ev_head + 1u) % USBH_EVQ_CAP);
    s_ev_count--;
    xSemaphoreGive(s_ev_lock);
    return true;
}

void usbh_esp_ev_done(usbh_esp_ev_item_t *item) {
    if (!item) { return; }
    ev_item_release_heap(item);
}

static void ev_purge_owner(void *owner) {
    if (!s_ev_lock || !owner) { return; }
    xSemaphoreTake(s_ev_lock, portMAX_DELAY);
    for (uint8_t i = 0; i < s_ev_count; i++) {
        uint8_t idx = (uint8_t)((s_ev_head + i) % USBH_EVQ_CAP);
        if (s_evq[idx].owner == owner) {
            s_evq[idx].owner = NULL;
            s_evq[idx].user_buf = NULL;
            s_evq[idx].user_buf_cap = 0;
        }
    }
    xSemaphoreGive(s_ev_lock);
}

/* ---- Helpers -------------------------------------------------------------- */

static usbh_dev_slot_t *slot_by_daddr(uint8_t daddr) {
    if (daddr == 0u || daddr > USBH_DEV_SLOTS) { return NULL; }
    return &s_devs[daddr - 1u];
}

static usbh_dev_slot_t *slot_by_handle(uint32_t handle) {
    uint8_t daddr = (uint8_t)(handle & 0xFFu);
    usbh_dev_slot_t *d = slot_by_daddr(daddr);
    if (!d || !d->mounted || d->handle != handle) { return NULL; }
    return d;
}

static int8_t map_xfer_result(xfer_result_t r) {
    switch (r) {
        case XFER_RESULT_SUCCESS: return (int8_t)PEX_USB_OK;
        case XFER_RESULT_STALLED: return (int8_t)PEX_USB_EPIPE;
        case XFER_RESULT_TIMEOUT: return (int8_t)PEX_USB_ETIMEDOUT;
        default:                  return (int8_t)PEX_USB_EIO;
    }
}

static void fill_dev_info(const usbh_dev_slot_t *d, pex_usb_dev_info_t *out) {
    memset(out, 0, sizeof *out);
    out->handle       = d->handle;
    out->vid          = d->dev_desc.idVendor;
    out->pid          = d->dev_desc.idProduct;
    out->bcd_device   = d->dev_desc.bcdDevice;
    out->dev_class    = d->dev_desc.bDeviceClass;
    out->dev_subclass = d->dev_desc.bDeviceSubClass;
    out->dev_proto    = d->dev_desc.bDeviceProtocol;
    out->speed        = d->speed;
    out->num_itf      = d->num_itf;
    out->hub_addr     = d->hub_addr;
    out->hub_port     = d->hub_port;
    out->idx_mfr      = d->dev_desc.iManufacturer;
    out->idx_prod     = d->dev_desc.iProduct;
    out->idx_serial   = d->dev_desc.iSerialNumber;
}

static void dev_slot_reset(usbh_dev_slot_t *d) {
    memset(d, 0, sizeof *d);
    memset(d->ep_itf, 0xFF, sizeof d->ep_itf);
}

/* Walk cached raw configuration descriptor and open all endpoints for (itf_num, alt).
 * Returns true if the interface/alt descriptor exists and all endpoints opened. */
static bool open_itf_alt_eps(usbh_dev_slot_t *d, uint8_t itf_num, uint8_t alt) {
    if (d->cfg_len < sizeof(tusb_desc_configuration_t)) { return false; }
    const uint8_t *p   = d->cfg_desc;
    const uint8_t *end = d->cfg_desc + d->cfg_len;
    bool found = false;
    bool in_target = false;

    /* Clear previous endpoint bindings belonging to this interface. */
    for (uint8_t ep = 0; ep < USBH_MAX_EPS; ep++) {
        for (uint8_t dir = 0; dir < 2; dir++) {
            if (d->ep_itf[ep][dir] == itf_num) {
                d->ep_itf[ep][dir] = 0xFFu;
            }
        }
    }

    while (p + 2 <= end) {
        uint8_t dlen  = p[0];
        uint8_t dtype = p[1];
        if (dlen < 2u || p + dlen > end) { break; }

        if (dtype == TUSB_DESC_INTERFACE && dlen >= sizeof(tusb_desc_interface_t)) {
            const tusb_desc_interface_t *itf = (const tusb_desc_interface_t *)p;
            if (itf->bInterfaceNumber == itf_num && itf->bAlternateSetting == alt) {
                found = true;
                in_target = true;
            } else {
                in_target = false;
            }
        } else if (in_target && dtype == TUSB_DESC_ENDPOINT && dlen >= sizeof(tusb_desc_endpoint_t)) {
            const tusb_desc_endpoint_t *epd = (const tusb_desc_endpoint_t *)p;
            uint8_t epnum = tu_edpt_number(epd->bEndpointAddress);
            uint8_t dir   = (uint8_t)tu_edpt_dir(epd->bEndpointAddress);
            if (epnum > 0u && epnum < USBH_MAX_EPS) {
                if (!tuh_edpt_open(d->daddr, epd)) {
                    return false;
                }
                d->ep_itf[epnum][dir] = itf_num;
                d->ep_err[epnum][dir] = 0u;
            }
        }
        p += dlen;
    }
    return found;
}

static void xfer_free_bounce(xfer_slot_t *x) {
    if (x->heap_bounce) {
        heap_caps_free(x->heap_bounce);
        x->heap_bounce = NULL;
    }
    x->bounce = NULL;
}

static void abort_xfers_for_dev_ep(uint32_t dev_handle, uint8_t ep_addr, bool any_ep,
                                   void *owner, bool any_owner, uint8_t itf_filter,
                                   bool filter_by_itf, bool emit_cancel) {
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    for (uint8_t i = 0; i < USBH_XFER_SLOTS; i++) {
        xfer_slot_t *x = &s_xfers[i];
        if (!x->active) { continue; }
        if (dev_handle != 0u && x->dev_handle != dev_handle) { continue; }
        if (!any_owner && x->owner != owner) { continue; }
        if (!any_ep && x->ep_addr != ep_addr) { continue; }
        if (filter_by_itf && d) {
            uint8_t epnum = tu_edpt_number(x->ep_addr);
            uint8_t dir   = (uint8_t)tu_edpt_dir(x->ep_addr);
            if (epnum >= USBH_MAX_EPS || d->ep_itf[epnum][dir] != itf_filter) { continue; }
        }
        uint8_t daddr   = x->daddr;
        uint8_t xep     = x->ep_addr;
        uint32_t dh     = x->dev_handle;
        uintptr_t tag   = x->tag;
        void *xowner    = x->owner;
        uint16_t vid    = d ? d->dev_desc.idVendor : 0u;
        uint16_t pid    = d ? d->dev_desc.idProduct : 0u;

        x->active = false;
        x->gen = next_gen(&s_xfer_gen);
        (void)tuh_edpt_abort_xfer(daddr, xep);
        xfer_free_bounce(x);

        if (emit_cancel) {
            pex_usb_event_t ev = {
                .kind         = PEX_USB_EV_XFER_DONE,
                .ep_addr      = xep,
                .status       = (int8_t)PEX_USB_ECANCEL,
                .dev_handle   = dh,
                .tag          = tag,
                .actual_len   = 0u,
                .timestamp_us = now_us(),
            };
            ev_push(&ev, xowner, vid, pid, NULL, 0u, NULL, 0u);
        }
    }

    for (uint8_t i = 0; i < USBH_INTR_STREAMS; i++) {
        intr_stream_t *st = &s_streams[i];
        if (!st->active) { continue; }
        if (dev_handle != 0u && st->dev_handle != dev_handle) { continue; }
        if (!any_owner && st->owner != owner) { continue; }
        if (!any_ep && st->ep_in != ep_addr) { continue; }
        if (filter_by_itf && d) {
            uint8_t epnum = tu_edpt_number(st->ep_in);
            if (epnum >= USBH_MAX_EPS || d->ep_itf[epnum][1] != itf_filter) { continue; }
        }
        uint8_t daddr = st->daddr;
        uint8_t ep_in = st->ep_in;
        bool was_in_flight = st->in_flight;
        st->active = false;
        st->in_flight = false;
        st->gen = next_gen(&s_xfer_gen);
        if (was_in_flight) {
            (void)tuh_edpt_abort_xfer(daddr, ep_in);
        }
    }
}

static void abort_ctrl_for(uint32_t dev_handle, void *owner, bool any_owner) {
    uint8_t n = s_ctrl_count;
    for (uint8_t i = 0; i < n; i++) {
        uint8_t idx = (uint8_t)((s_ctrl_head + i) % USBH_CTRL_Q_LEN);
        ctrl_slot_t *c = &s_ctrl_q[idx];
        if (!c->used) { continue; }
        if (dev_handle != 0u && c->dev_handle != dev_handle) { continue; }
        if (!any_owner && c->owner != owner) { continue; }
        if (c->in_flight) {
            (void)tuh_edpt_abort_xfer(c->daddr, 0u);
            c->in_flight = false;
        }
        c->used = false;
        c->gen = next_gen(&s_ctrl_gen);
    }
    while (s_ctrl_count > 0u && !s_ctrl_q[s_ctrl_head].used) {
        s_ctrl_head = (uint8_t)((s_ctrl_head + 1u) % USBH_CTRL_Q_LEN);
        s_ctrl_count--;
    }
}

/* ---- UTF-16LE USB String Descriptor -> UTF-8 ------------------------------ */

static uint32_t utf16le_desc_to_utf8(const uint8_t *raw, uint32_t raw_len,
                                     uint8_t *out, uint32_t cap) {
    if (raw_len < 2u || cap == 0u) { return 0u; }
    uint32_t dlen = raw[0];
    if (dlen < 2u) { return 0u; }
    if (dlen > raw_len) { dlen = raw_len; }
    uint32_t o = 0u;
    for (uint32_t i = 2u; i + 1u < dlen; i += 2u) {
        uint16_t cp = (uint16_t)((uint16_t)raw[i] | ((uint16_t)raw[i + 1u] << 8));
        if (cp < 0x80u) {
            if (o + 1u > cap) { break; }
            out[o++] = (uint8_t)cp;
        } else if (cp < 0x800u) {
            if (o + 2u > cap) { break; }
            out[o++] = (uint8_t)(0xC0u | (cp >> 6));
            out[o++] = (uint8_t)(0x80u | (cp & 0x3Fu));
        } else {
            if (o + 3u > cap) { break; }
            out[o++] = (uint8_t)(0xE0u | (cp >> 12));
            out[o++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
            out[o++] = (uint8_t)(0x80u | (cp & 0x3Fu));
        }
    }
    return o;
}

/* ---- TinyUSB Generic Catch-All Class Driver & Mount Callbacks ------------- */

static bool gen_init(void) { return true; }
static bool gen_deinit(void) { return true; }

static bool gen_open(uint8_t rhport, uint8_t dev_addr,
                     tusb_desc_interface_t const *itf_desc, uint16_t max_len) {
    (void)rhport;
    (void)max_len;
    /* Let TinyUSB's built-in hub driver handle hubs. */
    if (itf_desc->bInterfaceClass == TUSB_CLASS_HUB) {
        return false;
    }
    usbh_dev_slot_t *d = slot_by_daddr(dev_addr);
    if (!d) { return false; }

    /* Cache the full raw configuration descriptor once per device from enum buf. */
    if (d->cfg_len == 0u) {
        const uint8_t *ebuf = usbh_get_enum_buf();
        if (ebuf && ebuf[0] >= sizeof(tusb_desc_configuration_t) &&
            ebuf[1] == TUSB_DESC_CONFIGURATION) {
            const tusb_desc_configuration_t *cfg = (const tusb_desc_configuration_t *)ebuf;
            uint16_t tot = tu_le16toh(cfg->wTotalLength);
            if (tot > USBH_CFG_DESC_MAX) { tot = USBH_CFG_DESC_MAX; }
            memcpy(d->cfg_desc, ebuf, tot);
            d->cfg_len = tot;
            d->num_itf = cfg->bNumInterfaces;
        }
    }
    d->daddr = dev_addr;
    return true;
}

static bool gen_set_config(uint8_t dev_addr, uint8_t itf_num) {
    usbh_driver_set_config_complete(dev_addr, itf_num);
    return true;
}

static bool gen_xfer_cb(uint8_t dev_addr, uint8_t ep_addr,
                        xfer_result_t result, uint32_t xferred_bytes) {
    (void)dev_addr; (void)ep_addr; (void)result; (void)xferred_bytes;
    return true;
}

static void gen_close(uint8_t dev_addr) {
    (void)dev_addr;
}

static const usbh_class_driver_t s_generic_drv = {
    .name       = "GEN",
    .init       = gen_init,
    .deinit     = gen_deinit,
    .open       = gen_open,
    .set_config = gen_set_config,
    .xfer_cb    = gen_xfer_cb,
    .close      = gen_close,
};

usbh_class_driver_t const *usbh_app_driver_get_cb(uint8_t *driver_count) {
    *driver_count = 1;
    return &s_generic_drv;
}

void tuh_device_desc_cb(uint8_t daddr, tusb_desc_device_t const *desc) {
    usbh_dev_slot_t *d = slot_by_daddr(daddr);
    if (!d || !desc) { return; }
    dev_slot_reset(d);
    d->daddr = daddr;
    d->dev_desc = *desc;
    d->has_dev_desc = true;
}

void tuh_mount_cb(uint8_t daddr) {
    usbh_dev_slot_t *d = slot_by_daddr(daddr);
    if (!d) { return; }

    /* Count currently mounted devices against configured limit. */
    uint8_t active_n = 0u;
    for (uint8_t i = 0; i < USBH_DEV_SLOTS; i++) {
        if (s_devs[i].mounted) { active_n++; }
    }

    hcd_devtree_info_t tree;
    memset(&tree, 0, sizeof tree);
    hcd_devtree_get_info(daddr, &tree);
    d->daddr    = daddr;
    d->hub_addr = tree.hub_addr;
    d->hub_port = tree.hub_port;
    d->speed    = tree.speed;

    if (!d->has_dev_desc) {
        uint16_t vid = 0, pid = 0;
        if (tuh_vid_pid_get(daddr, &vid, &pid)) {
            d->dev_desc.idVendor  = vid;
            d->dev_desc.idProduct = pid;
        }
    }

    if (active_n >= CONFIG_BTGW_USBH_MAX_DEVICES) {
        d->over_limit = true;
        d->mounted = false;
        ESP_LOGW(TAG, "USB device %04x:%04x exceeds max_devices (%d)",
                 d->dev_desc.idVendor, d->dev_desc.idProduct, CONFIG_BTGW_USBH_MAX_DEVICES);
        pex_usb_event_t ev = {
            .kind         = PEX_USB_EV_OVER_LIMIT,
            .status       = (int8_t)PEX_USB_ENOMEM,
            .dev_handle   = 0u,
            .timestamp_us = now_us(),
        };
        ev_push(&ev, NULL, d->dev_desc.idVendor, d->dev_desc.idProduct, NULL, 0u, NULL, 0u);
        return;
    }

    uint32_t gen = next_gen(&s_mount_gen);
    d->handle  = (gen << 8) | (uint32_t)daddr;
    d->mounted = true;
    d->over_limit = false;

    ESP_LOGI(TAG, "attach handle=0x%lx daddr=%u %04x:%04x hub=%u:%u itfs=%u",
             (unsigned long)d->handle, daddr, d->dev_desc.idVendor, d->dev_desc.idProduct,
             d->hub_addr, d->hub_port, d->num_itf);

    pex_usb_event_t ev = {
        .kind         = PEX_USB_EV_ATTACH,
        .status       = (int8_t)PEX_USB_OK,
        .dev_handle   = d->handle,
        .timestamp_us = now_us(),
    };
    ev_push(&ev, NULL, d->dev_desc.idVendor, d->dev_desc.idProduct, NULL, 0u, NULL, 0u);
}

void tuh_umount_cb(uint8_t daddr) {
    usbh_dev_slot_t *d = slot_by_daddr(daddr);
    if (!d) { return; }

    bool was_mounted = d->mounted;
    uint32_t handle  = d->handle;
    uint16_t vid     = d->dev_desc.idVendor;
    uint16_t pid     = d->dev_desc.idProduct;

    if (was_mounted) {
        abort_xfers_for_dev_ep(handle, 0u, true, NULL, true, 0u, false, true);
        abort_ctrl_for(handle, NULL, true);
        ESP_LOGI(TAG, "detach handle=0x%lx daddr=%u %04x:%04x",
                 (unsigned long)handle, daddr, vid, pid);
    }

    dev_slot_reset(d);

    if (was_mounted) {
        pex_usb_event_t ev = {
            .kind         = PEX_USB_EV_DETACH,
            .status       = (int8_t)PEX_USB_ENODEV,
            .dev_handle   = handle,
            .timestamp_us = now_us(),
        };
        ev_push(&ev, NULL, vid, pid, NULL, 0u, NULL, 0u);
    }
}

/* ---- Control transfer completion & queue pump ----------------------------- */

static void ctrl_complete_cb(tuh_xfer_t *tx) {
    uint32_t packed = (uint32_t)tx->user_data;
    uint8_t  idx    = (uint8_t)(packed & 0x0Fu);
    uint32_t gen    = packed >> 4;
    if (idx >= USBH_CTRL_Q_LEN) { return; }

    ctrl_slot_t *c = &s_ctrl_q[idx];
    if (!c->used || !c->in_flight || (c->gen & 0x00FFFFFFu) != (gen & 0x00FFFFFFu)) {
        return; /* Stale completion after timeout or cancel. */
    }

    c->in_flight = false;
    usbh_dev_slot_t *d = slot_by_handle(c->dev_handle);
    uint16_t vid = d ? d->dev_desc.idVendor : 0u;
    uint16_t pid = d ? d->dev_desc.idProduct : 0u;

    int8_t st = map_xfer_result(tx->result);
    uint8_t ev_kind = PEX_USB_EV_CTRL_DONE;
    uint8_t ev_ep   = 0u;
    const uint8_t *payload = NULL;
    uint32_t plen = 0u;
    uint8_t utf8_tmp[192];

    if (c->kind == CTRL_KIND_RAW) {
        ev_kind = PEX_USB_EV_XFER_DONE;
        ev_ep   = 0u;
        if (st == PEX_USB_OK && (c->setup.bmRequestType & 0x80u) != 0u && tx->actual_len > 0u) {
            plen = tx->actual_len > USBH_CTRL_BUF_SZ ? USBH_CTRL_BUF_SZ : tx->actual_len;
            payload = c->buf;
        } else if (st == PEX_USB_OK) {
            plen = tx->actual_len;
        }
    } else if (c->kind == CTRL_KIND_GET_STRING) {
        if (st == PEX_USB_OK && tx->actual_len >= 2u) {
            plen = utf16le_desc_to_utf8(c->buf, tx->actual_len, utf8_tmp, sizeof utf8_tmp);
            payload = utf8_tmp;
        }
    } else if (c->kind == CTRL_KIND_SET_ITF) {
        if (st == PEX_USB_OK && d && c->aux_a < USBH_MAX_ITFS &&
            d->itf_owner[c->aux_a] == c->owner) {
            if (open_itf_alt_eps(d, c->aux_a, c->aux_b)) {
                d->itf_alt[c->aux_a] = c->aux_b;
            } else {
                st = (int8_t)PEX_USB_EIO;
            }
        }
    } else if (c->kind == CTRL_KIND_CLEAR_HALT) {
        ev_ep = c->aux_a;
        if (st == PEX_USB_OK && d) {
            (void)tuh_edpt_clear_stall(d->daddr, c->aux_a);
            uint8_t epnum = tu_edpt_number(c->aux_a);
            uint8_t dir   = (uint8_t)tu_edpt_dir(c->aux_a);
            if (epnum < USBH_MAX_EPS) {
                d->ep_err[epnum][dir] = 0u;
            }
        }
    }

    pex_usb_event_t ev = {
        .kind         = ev_kind,
        .ep_addr      = ev_ep,
        .status       = st,
        .dev_handle   = c->dev_handle,
        .tag          = c->tag,
        .actual_len   = plen,
        .timestamp_us = now_us(),
    };
    void *owner = c->owner;
    c->used = false;
    c->gen  = next_gen(&s_ctrl_gen);

    while (s_ctrl_count > 0u && !s_ctrl_q[s_ctrl_head].used) {
        s_ctrl_head = (uint8_t)((s_ctrl_head + 1u) % USBH_CTRL_Q_LEN);
        s_ctrl_count--;
    }

    ev_push(&ev, owner, vid, pid, payload, payload ? plen : 0u, NULL, 0u);
}

static void ctrl_pump_locked(uint64_t now) {
    while (s_ctrl_count > 0u && !s_ctrl_q[s_ctrl_head].used) {
        s_ctrl_head = (uint8_t)((s_ctrl_head + 1u) % USBH_CTRL_Q_LEN);
        s_ctrl_count--;
    }
    if (s_ctrl_count == 0u) { return; }

    ctrl_slot_t *c = &s_ctrl_q[s_ctrl_head];
    if (c->in_flight) {
        if (c->deadline_us != 0u && now >= c->deadline_us) {
            (void)tuh_edpt_abort_xfer(c->daddr, 0u);
            usbh_dev_slot_t *d = slot_by_handle(c->dev_handle);
            pex_usb_event_t ev = {
                .kind         = (c->kind == CTRL_KIND_RAW) ? PEX_USB_EV_XFER_DONE : PEX_USB_EV_CTRL_DONE,
                .ep_addr      = (c->kind == CTRL_KIND_CLEAR_HALT) ? c->aux_a : 0u,
                .status       = (int8_t)PEX_USB_ETIMEDOUT,
                .dev_handle   = c->dev_handle,
                .tag          = c->tag,
                .actual_len   = 0u,
                .timestamp_us = now,
            };
            void *owner = c->owner;
            c->in_flight = false;
            c->used = false;
            c->gen = next_gen(&s_ctrl_gen);
            s_ctrl_head = (uint8_t)((s_ctrl_head + 1u) % USBH_CTRL_Q_LEN);
            s_ctrl_count--;
            ev_push(&ev, owner, d ? d->dev_desc.idVendor : 0u,
                    d ? d->dev_desc.idProduct : 0u, NULL, 0u, NULL, 0u);
        }
        return;
    }

    usbh_dev_slot_t *d = slot_by_handle(c->dev_handle);
    if (!d) {
        pex_usb_event_t ev = {
            .kind         = (c->kind == CTRL_KIND_RAW) ? PEX_USB_EV_XFER_DONE : PEX_USB_EV_CTRL_DONE,
            .ep_addr      = (c->kind == CTRL_KIND_CLEAR_HALT) ? c->aux_a : 0u,
            .status       = (int8_t)PEX_USB_ENODEV,
            .dev_handle   = c->dev_handle,
            .tag          = c->tag,
            .timestamp_us = now,
        };
        void *owner = c->owner;
        c->used = false;
        s_ctrl_head = (uint8_t)((s_ctrl_head + 1u) % USBH_CTRL_Q_LEN);
        s_ctrl_count--;
        ev_push(&ev, owner, 0u, 0u, NULL, 0u, NULL, 0u);
        return;
    }

    uint32_t packed = (c->gen << 4) | (uint32_t)s_ctrl_head;
    tuh_xfer_t tx = {
        .daddr       = c->daddr,
        .ep_addr     = 0u,
        .setup       = &c->setup,
        .buffer      = c->setup.wLength ? c->buf : NULL,
        .complete_cb = ctrl_complete_cb,
        .user_data   = (uintptr_t)packed,
    };
    c->in_flight = true;
    uint32_t tmo = c->timeout_ms ? c->timeout_ms : 2000u;
    c->deadline_us = now + (uint64_t)tmo * 1000ULL;

    if (!tuh_control_xfer(&tx)) {
        /* TinyUSB EP0 busy (e.g. enumeration or hub query); retry next tick. */
        c->in_flight = false;
        c->deadline_us = 0u;
    }
}

static int ctrl_enqueue_locked(ctrl_kind_t kind, void *owner, usbh_dev_slot_t *d,
                               const tusb_control_request_t *setup,
                               const uint8_t *out_data, uint32_t timeout_ms,
                               uint8_t aux_a, uint8_t aux_b, uintptr_t tag) {
    if (s_ctrl_count >= USBH_CTRL_Q_LEN) { return PEX_USB_EBUSY; }
    uint16_t wlen = tu_le16toh(setup->wLength);
    if (wlen > USBH_CTRL_BUF_SZ) { return PEX_USB_EINVAL; }

    uint8_t tail = (uint8_t)((s_ctrl_head + s_ctrl_count) % USBH_CTRL_Q_LEN);
    ctrl_slot_t *c = &s_ctrl_q[tail];
    memset(c, 0, sizeof *c);
    c->used       = true;
    c->in_flight  = false;
    c->kind       = kind;
    c->gen        = next_gen(&s_ctrl_gen);
    c->dev_handle = d->handle;
    c->daddr      = d->daddr;
    c->aux_a      = aux_a;
    c->aux_b      = aux_b;
    c->owner      = owner;
    c->tag        = tag;
    c->timeout_ms = timeout_ms;
    c->setup      = *setup;
    if ((setup->bmRequestType & 0x80u) == 0u && wlen > 0u) {
        if (!out_data) { return PEX_USB_EINVAL; }
        memcpy(c->buf, out_data, wlen);
    }
    s_ctrl_count++;
    return PEX_USB_OK;
}

/* ---- Bulk / Interrupt transfer completion --------------------------------- */

static void bulk_xfer_complete_cb(tuh_xfer_t *tx) {
    uint32_t packed = (uint32_t)tx->user_data;
    uint8_t  idx    = (uint8_t)(packed & 0x0Fu);
    uint32_t gen    = packed >> 4;
    if (idx >= USBH_XFER_SLOTS) { return; }

    xfer_slot_t *x = &s_xfers[idx];
    if (!x->active || (x->gen & 0x00FFFFFFu) != (gen & 0x00FFFFFFu)) {
        return; /* Stale completion after abort/timeout. */
    }

    usbh_dev_slot_t *d = slot_by_handle(x->dev_handle);
    uint16_t vid = d ? d->dev_desc.idVendor : 0u;
    uint16_t pid = d ? d->dev_desc.idProduct : 0u;
    uint8_t epnum = tu_edpt_number(x->ep_addr);
    uint8_t dir   = (uint8_t)tu_edpt_dir(x->ep_addr);
    int8_t  st    = map_xfer_result(tx->result);

    if (d && epnum < USBH_MAX_EPS) {
        if (st == PEX_USB_OK) {
            d->ep_err[epnum][dir] = 0u;
        } else if (d->ep_err[epnum][dir] < 255u) {
            d->ep_err[epnum][dir]++;
        }
    }

    uint32_t alen = tx->actual_len;
    if (alen > x->len) { alen = x->len; }
    bool is_in = (x->ep_addr & 0x80u) != 0u;

    pex_usb_event_t ev = {
        .kind         = PEX_USB_EV_XFER_DONE,
        .ep_addr      = x->ep_addr,
        .status       = st,
        .dev_handle   = x->dev_handle,
        .tag          = x->tag,
        .actual_len   = (st == PEX_USB_OK) ? alen : 0u,
        .timestamp_us = now_us(),
    };

    const uint8_t *pdata = (is_in && st == PEX_USB_OK && alen > 0u) ? x->bounce : NULL;
    uint8_t *ubuf = (is_in && st == PEX_USB_OK) ? x->user_buf : NULL;
    uint16_t ucap = (is_in && st == PEX_USB_OK) ? x->len : 0u;
    void *owner   = x->owner;

    x->active = false;
    x->gen    = next_gen(&s_xfer_gen);

    ev_push(&ev, owner, vid, pid, pdata, pdata ? alen : 0u, ubuf, ucap);
    xfer_free_bounce(x);
}

/* ---- Auto-rearming Interrupt IN streaming --------------------------------- */

static void intr_stream_complete_cb(tuh_xfer_t *tx) {
    uint32_t packed = (uint32_t)tx->user_data;
    uint8_t  idx    = (uint8_t)(packed & 0x0Fu);
    uint32_t gen    = packed >> 4;
    if (idx >= USBH_INTR_STREAMS) { return; }

    intr_stream_t *st = &s_streams[idx];
    if (!st->active || !st->in_flight || (st->gen & 0x00FFFFFFu) != (gen & 0x00FFFFFFu)) {
        return;
    }

    st->in_flight = false;
    uint64_t ts = now_us();
    usbh_dev_slot_t *d = slot_by_handle(st->dev_handle);
    if (!d) {
        st->active = false;
        return;
    }

    uint8_t epnum = tu_edpt_number(st->ep_in);
    if (tx->result == XFER_RESULT_SUCCESS) {
        if (epnum < USBH_MAX_EPS) { d->ep_err[epnum][1] = 0u; }
        uint32_t alen = tx->actual_len;
        if (alen > st->max_len) { alen = st->max_len; }
        pex_usb_event_t ev = {
            .kind         = PEX_USB_EV_XFER_DONE,
            .ep_addr      = st->ep_in,
            .status       = (int8_t)PEX_USB_OK,
            .dev_handle   = st->dev_handle,
            .tag          = st->tag,
            .actual_len   = alen,
            .timestamp_us = ts,
        };
        ev_push(&ev, st->owner, d->dev_desc.idVendor, d->dev_desc.idProduct,
                alen ? st->buf : NULL, alen, NULL, 0u);
        st->rearm_due_us = ts; /* Re-arm immediately on next tick. */
    } else {
        uint8_t errs = 0u;
        if (epnum < USBH_MAX_EPS) {
            if (d->ep_err[epnum][1] < 255u) { d->ep_err[epnum][1]++; }
            errs = d->ep_err[epnum][1];
        }
        if (errs >= USBH_DEAD_XFER_LIMIT) {
            st->active = false;
            pex_usb_event_t ev = {
                .kind         = PEX_USB_EV_XFER_DONE,
                .ep_addr      = st->ep_in,
                .status       = (int8_t)PEX_USB_ENODEV,
                .dev_handle   = st->dev_handle,
                .tag          = st->tag,
                .actual_len   = 0u,
                .timestamp_us = ts,
            };
            ev_push(&ev, st->owner, d->dev_desc.idVendor, d->dev_desc.idProduct,
                    NULL, 0u, NULL, 0u);
        } else {
            /* 1 s dead-poll backoff to protect hub disconnect detection. */
            st->rearm_due_us = ts + USBH_INTR_BACKOFF_US;
        }
    }
}

/* ---- Periodic tick (runs on usbh_task under usbh_esp_lock) ---------------- */

void usbh_esp_core_tick_locked(void) {
    uint64_t now = now_us();

    /* 1. Pump serialized EP0 control queue and check EP0 deadline. */
    ctrl_pump_locked(now);

    /* 2. Check Bulk/Interrupt transfer deadlines. */
    for (uint8_t i = 0; i < USBH_XFER_SLOTS; i++) {
        xfer_slot_t *x = &s_xfers[i];
        if (!x->active || x->deadline_us == 0u || now < x->deadline_us) { continue; }

        usbh_dev_slot_t *d = slot_by_handle(x->dev_handle);
        uint8_t epnum = tu_edpt_number(x->ep_addr);
        uint8_t dir   = (uint8_t)tu_edpt_dir(x->ep_addr);
        if (d && epnum < USBH_MAX_EPS && d->ep_err[epnum][dir] < 255u) {
            d->ep_err[epnum][dir]++;
        }

        uint8_t daddr = x->daddr;
        uint8_t xep   = x->ep_addr;
        pex_usb_event_t ev = {
            .kind         = PEX_USB_EV_XFER_DONE,
            .ep_addr      = xep,
            .status       = (int8_t)PEX_USB_ETIMEDOUT,
            .dev_handle   = x->dev_handle,
            .tag          = x->tag,
            .actual_len   = 0u,
            .timestamp_us = now,
        };
        void *owner = x->owner;
        x->active = false;
        x->gen = next_gen(&s_xfer_gen);
        (void)tuh_edpt_abort_xfer(daddr, xep);
        xfer_free_bounce(x);
        ev_push(&ev, owner, d ? d->dev_desc.idVendor : 0u,
                d ? d->dev_desc.idProduct : 0u, NULL, 0u, NULL, 0u);
    }

    /* 3. Re-arm due Interrupt IN streams. */
    for (uint8_t i = 0; i < USBH_INTR_STREAMS; i++) {
        intr_stream_t *st = &s_streams[i];
        if (!st->active || st->in_flight || now < st->rearm_due_us) { continue; }
        usbh_dev_slot_t *d = slot_by_handle(st->dev_handle);
        if (!d) {
            st->active = false;
            continue;
        }
        uint32_t packed = (st->gen << 4) | (uint32_t)i;
        tuh_xfer_t tx = {
            .daddr       = st->daddr,
            .ep_addr     = st->ep_in,
            .buflen      = st->max_len,
            .buffer      = st->buf,
            .complete_cb = intr_stream_complete_cb,
            .user_data   = (uintptr_t)packed,
        };
        st->in_flight = true;
        if (!tuh_edpt_xfer(&tx)) {
            st->in_flight = false;
            st->rearm_due_us = now + 50000ULL; /* Retry in 50 ms. */
        }
    }
}

/* ---- Initialization ------------------------------------------------------- */

void usbh_esp_core_init(void) {
    if (!s_lock) { s_lock = xSemaphoreCreateRecursiveMutex(); }
    if (!s_ev_lock) { s_ev_lock = xSemaphoreCreateMutex(); }
    for (uint8_t i = 0; i < USBH_DEV_SLOTS; i++) {
        dev_slot_reset(&s_devs[i]);
    }
    memset(s_ctrl_q, 0, sizeof s_ctrl_q);
    memset(s_xfers, 0, sizeof s_xfers);
    memset(s_streams, 0, sizeof s_streams);
    s_ctrl_head = s_ctrl_count = 0u;
    s_ev_head = s_ev_count = 0u;
    s_ev_drops = 0u;
}

/* ---- Core Host API -------------------------------------------------------- */

int usbh_esp_host_info(pex_usb_host_info_t *out) {
    if (!out) { return PEX_USB_EINVAL; }
    memset(out, 0, sizeof *out);
    out->backend     = usbh_esp_present() ? PEX_USB_BACKEND_MAX3421 : PEX_USB_BACKEND_NONE;
    out->max_devices = (uint8_t)CONFIG_BTGW_USBH_MAX_DEVICES;
    out->max_hubs    = (uint8_t)CONFIG_BTGW_USBH_MAX_HUBS;
    out->vbus_ctrl   = usbh_esp_vbus_has_ctrl() ? 1u : 0u;
    out->vbus_on     = usbh_esp_vbus_is_on() ? 1u : 0u;
    out->dual_role   = 0u;
    out->flags       = 0u;
    return PEX_USB_OK;
}

int usbh_esp_list(pex_usb_dev_info_t *out, size_t max_n) {
    usbh_esp_lock();
    int n = 0;
    for (uint8_t i = 0; i < USBH_DEV_SLOTS; i++) {
        if (!s_devs[i].mounted) { continue; }
        if (out && (size_t)n < max_n) {
            fill_dev_info(&s_devs[i], &out[n]);
        }
        n++;
    }
    usbh_esp_unlock();
    return n;
}

int usbh_esp_dev_info(uint32_t dev_handle, pex_usb_dev_info_t *out) {
    if (!out) { return PEX_USB_EINVAL; }
    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    fill_dev_info(d, out);
    usbh_esp_unlock();
    return PEX_USB_OK;
}

int usbh_esp_get_config_desc(uint32_t dev_handle, uint8_t *buf, size_t cap) {
    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    uint16_t len = d->cfg_len;
    if (buf && cap > 0u) {
        size_t cp = len < cap ? (size_t)len : cap;
        memcpy(buf, d->cfg_desc, cp);
    }
    usbh_esp_unlock();
    return (int)len;
}

int usbh_esp_reset_device(uint32_t dev_handle) {
    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    uint8_t daddr = d->daddr;
    bool ok = tuh_device_reenumerate(daddr);
    usbh_esp_unlock();
    if (ok) { usbh_esp_notify_task(); }
    return ok ? PEX_USB_OK : PEX_USB_EIO;
}

int usbh_esp_claim_interface(void *owner, uint32_t dev_handle, uint8_t itf_num) {
    if (itf_num >= USBH_MAX_ITFS) { return PEX_USB_EINVAL; }
    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    if (d->itf_owner[itf_num] != NULL) {
        int rc = (d->itf_owner[itf_num] == owner) ? PEX_USB_OK : PEX_USB_EBUSY;
        usbh_esp_unlock();
        return rc;
    }
    if (!open_itf_alt_eps(d, itf_num, 0u)) {
        usbh_esp_unlock();
        return PEX_USB_EINVAL;
    }
    d->itf_owner[itf_num] = owner;
    d->itf_alt[itf_num]   = 0u;
    usbh_esp_unlock();
    return PEX_USB_OK;
}

int usbh_esp_release_interface(void *owner, uint32_t dev_handle, uint8_t itf_num) {
    if (itf_num >= USBH_MAX_ITFS) { return PEX_USB_EINVAL; }
    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    if (d->itf_owner[itf_num] != owner) {
        usbh_esp_unlock();
        return PEX_USB_EINVAL;
    }
    abort_xfers_for_dev_ep(dev_handle, 0u, true, owner, false, itf_num, true, false);
    for (uint8_t ep = 0; ep < USBH_MAX_EPS; ep++) {
        for (uint8_t dir = 0; dir < 2; dir++) {
            if (d->ep_itf[ep][dir] == itf_num) {
                d->ep_itf[ep][dir] = 0xFFu;
            }
        }
    }
    d->itf_owner[itf_num] = NULL;
    d->itf_alt[itf_num]   = 0u;
    usbh_esp_unlock();
    return PEX_USB_OK;
}

int usbh_esp_set_interface(void *owner, uint32_t dev_handle, uint8_t itf_num,
                           uint8_t alt_setting, uintptr_t tag) {
    if (itf_num >= USBH_MAX_ITFS) { return PEX_USB_EINVAL; }
    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    if (d->itf_owner[itf_num] != owner) {
        usbh_esp_unlock();
        return PEX_USB_EBUSY;
    }
    tusb_control_request_t req = {
        .bmRequestType = 0x01u, /* OUT | Standard | Interface */
        .bRequest      = TUSB_REQ_SET_INTERFACE,
        .wValue        = tu_htole16(alt_setting),
        .wIndex        = tu_htole16(itf_num),
        .wLength       = 0u,
    };
    int rc = ctrl_enqueue_locked(CTRL_KIND_SET_ITF, owner, d, &req, NULL, 2000u,
                                 itf_num, alt_setting, tag);
    usbh_esp_unlock();
    if (rc == PEX_USB_OK) { usbh_esp_notify_task(); }
    return rc;
}

int usbh_esp_clear_halt(void *owner, uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag) {
    if (ep_addr == 0u) { return PEX_USB_EINVAL; }
    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    uint8_t epnum = tu_edpt_number(ep_addr);
    uint8_t dir   = (uint8_t)tu_edpt_dir(ep_addr);
    if (epnum >= USBH_MAX_EPS || d->ep_itf[epnum][dir] >= USBH_MAX_ITFS ||
        d->itf_owner[d->ep_itf[epnum][dir]] != owner) {
        usbh_esp_unlock();
        return PEX_USB_EINVAL;
    }
    tusb_control_request_t req = {
        .bmRequestType = 0x02u, /* OUT | Standard | Endpoint */
        .bRequest      = TUSB_REQ_CLEAR_FEATURE,
        .wValue        = tu_htole16(TUSB_REQ_FEATURE_EDPT_HALT),
        .wIndex        = tu_htole16(ep_addr),
        .wLength       = 0u,
    };
    int rc = ctrl_enqueue_locked(CTRL_KIND_CLEAR_HALT, owner, d, &req, NULL, 2000u,
                                 ep_addr, 0u, tag);
    usbh_esp_unlock();
    if (rc == PEX_USB_OK) { usbh_esp_notify_task(); }
    return rc;
}

int usbh_esp_control_xfer(void *owner, uint32_t dev_handle, const pex_usb_setup_t *setup,
                          const uint8_t *out_data, uint32_t timeout_ms, uintptr_t tag) {
    if (!setup) { return PEX_USB_EINVAL; }
    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    tusb_control_request_t req = {
        .bmRequestType = setup->bmRequestType,
        .bRequest      = setup->bRequest,
        .wValue        = tu_htole16(setup->wValue),
        .wIndex        = tu_htole16(setup->wIndex),
        .wLength       = tu_htole16(setup->wLength),
    };
    int rc = ctrl_enqueue_locked(CTRL_KIND_RAW, owner, d, &req, out_data,
                                 timeout_ms ? timeout_ms : 2000u, 0u, 0u, tag);
    usbh_esp_unlock();
    if (rc == PEX_USB_OK) { usbh_esp_notify_task(); }
    return rc;
}

int usbh_esp_get_string(void *owner, uint32_t dev_handle, uint8_t str_idx,
                        uint16_t langid, uintptr_t tag) {
    if (str_idx == 0u) { return PEX_USB_EINVAL; }
    if (langid == 0u) { langid = 0x0409u; }
    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    tusb_control_request_t req = {
        .bmRequestType = 0x80u, /* IN | Standard | Device */
        .bRequest      = TUSB_REQ_GET_DESCRIPTOR,
        .wValue        = tu_htole16((uint16_t)(((uint16_t)TUSB_DESC_STRING << 8) | str_idx)),
        .wIndex        = tu_htole16(langid),
        .wLength       = tu_htole16(128u),
    };
    int rc = ctrl_enqueue_locked(CTRL_KIND_GET_STRING, owner, d, &req, NULL, 2000u,
                                 str_idx, 0u, tag);
    usbh_esp_unlock();
    if (rc == PEX_USB_OK) { usbh_esp_notify_task(); }
    return rc;
}

int usbh_esp_xfer(void *owner, uint32_t dev_handle, uint8_t ep_addr,
                  uint8_t *buf, uint16_t len, uint32_t timeout_ms, uintptr_t tag) {
    if (ep_addr == 0u || len > USBH_XFER_MAX_SZ) { return PEX_USB_EINVAL; }
    bool is_in = (ep_addr & 0x80u) != 0u;
    if (!is_in && len > 0u && !buf) { return PEX_USB_EINVAL; }

    usbh_esp_lock();
    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    uint8_t epnum = tu_edpt_number(ep_addr);
    uint8_t dir   = (uint8_t)tu_edpt_dir(ep_addr);
    if (epnum == 0u || epnum >= USBH_MAX_EPS) {
        usbh_esp_unlock();
        return PEX_USB_EINVAL;
    }
    uint8_t itf = d->ep_itf[epnum][dir];
    if (itf >= USBH_MAX_ITFS || d->itf_owner[itf] != owner) {
        usbh_esp_unlock();
        return PEX_USB_EINVAL;
    }
    if (d->ep_err[epnum][dir] >= USBH_DEAD_XFER_LIMIT) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }

    /* Ensure no concurrent transfer or stream on the same endpoint. */
    int free_idx = -1;
    for (uint8_t i = 0; i < USBH_XFER_SLOTS; i++) {
        if (s_xfers[i].active) {
            if (s_xfers[i].dev_handle == dev_handle && s_xfers[i].ep_addr == ep_addr) {
                usbh_esp_unlock();
                return PEX_USB_EBUSY;
            }
        } else if (free_idx < 0) {
            free_idx = (int)i;
        }
    }
    for (uint8_t i = 0; i < USBH_INTR_STREAMS; i++) {
        if (s_streams[i].active && s_streams[i].dev_handle == dev_handle &&
            s_streams[i].ep_in == ep_addr) {
            usbh_esp_unlock();
            return PEX_USB_EBUSY;
        }
    }
    if (free_idx < 0) {
        usbh_esp_unlock();
        return PEX_USB_ENOMEM;
    }

    xfer_slot_t *x = &s_xfers[free_idx];
    x->heap_bounce = NULL;
    if (len == 0u) {
        x->bounce = NULL; /* Preserve exact ZLP boundary. */
    } else if (len <= USBH_XFER_INLINE_SZ) {
        x->bounce = x->inline_buf;
    } else {
        /* Internal-RAM DMA-safe bounce buffer (PEX caller buf may live in PSRAM). */
        x->heap_bounce = (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!x->heap_bounce) {
            usbh_esp_unlock();
            return PEX_USB_ENOMEM;
        }
        x->bounce = x->heap_bounce;
    }

    if (!is_in && len > 0u) {
        memcpy(x->bounce, buf, len);
    }

    x->active      = true;
    x->gen         = next_gen(&s_xfer_gen);
    x->dev_handle  = dev_handle;
    x->daddr       = d->daddr;
    x->ep_addr     = ep_addr;
    x->owner       = owner;
    x->tag         = tag;
    x->user_buf    = is_in ? buf : NULL;
    x->len         = len;
    x->deadline_us = timeout_ms ? (now_us() + (uint64_t)timeout_ms * 1000ULL) : 0u;

    uint32_t packed = (x->gen << 4) | (uint32_t)free_idx;
    tuh_xfer_t tx = {
        .daddr       = d->daddr,
        .ep_addr     = ep_addr,
        .buflen      = len,
        .buffer      = x->bounce,
        .complete_cb = bulk_xfer_complete_cb,
        .user_data   = (uintptr_t)packed,
    };

    if (!tuh_edpt_xfer(&tx)) {
        x->active = false;
        xfer_free_bounce(x);
        usbh_esp_unlock();
        return PEX_USB_EBUSY;
    }

    usbh_esp_unlock();
    usbh_esp_notify_task();
    return PEX_USB_OK;
}

int usbh_esp_intr_stream(void *owner, uint32_t dev_handle, uint8_t ep_in,
                         uint16_t max_len, int enable, uintptr_t tag) {
    if ((ep_in & 0x80u) == 0u) { return PEX_USB_EINVAL; }
    uint8_t epnum = tu_edpt_number(ep_in);
    if (epnum == 0u || epnum >= USBH_MAX_EPS) { return PEX_USB_EINVAL; }

    usbh_esp_lock();
    if (!enable) {
        for (uint8_t i = 0; i < USBH_INTR_STREAMS; i++) {
            intr_stream_t *st = &s_streams[i];
            if (st->active && st->dev_handle == dev_handle &&
                st->ep_in == ep_in && st->owner == owner) {
                bool was = st->in_flight;
                uint8_t daddr = st->daddr;
                st->active = false;
                st->in_flight = false;
                st->gen = next_gen(&s_xfer_gen);
                if (was) { (void)tuh_edpt_abort_xfer(daddr, ep_in); }
                usbh_esp_unlock();
                return PEX_USB_OK;
            }
        }
        usbh_esp_unlock();
        return PEX_USB_OK;
    }

    usbh_dev_slot_t *d = slot_by_handle(dev_handle);
    if (!d) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    uint8_t itf = d->ep_itf[epnum][1];
    if (itf >= USBH_MAX_ITFS || d->itf_owner[itf] != owner) {
        usbh_esp_unlock();
        return PEX_USB_EINVAL;
    }
    if (d->ep_err[epnum][1] >= USBH_DEAD_XFER_LIMIT) {
        usbh_esp_unlock();
        return PEX_USB_ENODEV;
    }
    if (max_len == 0u || max_len > USBH_INTR_BUF_SZ) { max_len = USBH_INTR_BUF_SZ; }

    int free_idx = -1;
    for (uint8_t i = 0; i < USBH_INTR_STREAMS; i++) {
        if (s_streams[i].active) {
            if (s_streams[i].dev_handle == dev_handle && s_streams[i].ep_in == ep_in) {
                if (s_streams[i].owner != owner) {
                    usbh_esp_unlock();
                    return PEX_USB_EBUSY;
                }
                s_streams[i].max_len = max_len;
                s_streams[i].tag     = tag;
                usbh_esp_unlock();
                return PEX_USB_OK;
            }
        } else if (free_idx < 0) {
            free_idx = (int)i;
        }
    }
    if (free_idx < 0) {
        usbh_esp_unlock();
        return PEX_USB_ENOMEM;
    }

    intr_stream_t *st = &s_streams[free_idx];
    memset(st, 0, sizeof *st);
    st->active       = true;
    st->in_flight    = false;
    st->gen          = next_gen(&s_xfer_gen);
    st->dev_handle   = dev_handle;
    st->daddr        = d->daddr;
    st->ep_in        = ep_in;
    st->max_len      = max_len;
    st->owner        = owner;
    st->tag          = tag;
    st->rearm_due_us = now_us();

    usbh_esp_unlock();
    usbh_esp_notify_task();
    return PEX_USB_OK;
}

int usbh_esp_cancel(void *owner, uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag) {
    (void)tag;
    usbh_esp_lock();
    if (ep_addr == 0u) {
        abort_ctrl_for(dev_handle, owner, false);
    } else {
        abort_xfers_for_dev_ep(dev_handle, ep_addr, false, owner, false, 0u, false, true);
    }
    usbh_esp_unlock();
    return PEX_USB_OK;
}

void usbh_esp_owner_cleanup(void *owner) {
    if (!owner) { return; }
    usbh_esp_lock();
    abort_xfers_for_dev_ep(0u, 0u, true, owner, false, 0u, false, false);
    abort_ctrl_for(0u, owner, false);
    for (uint8_t i = 0; i < USBH_DEV_SLOTS; i++) {
        usbh_dev_slot_t *d = &s_devs[i];
        if (!d->mounted) { continue; }
        for (uint8_t itf = 0; itf < USBH_MAX_ITFS; itf++) {
            if (d->itf_owner[itf] == owner) {
                for (uint8_t ep = 0; ep < USBH_MAX_EPS; ep++) {
                    for (uint8_t dir = 0; dir < 2; dir++) {
                        if (d->ep_itf[ep][dir] == itf) { d->ep_itf[ep][dir] = 0xFFu; }
                    }
                }
                d->itf_owner[itf] = NULL;
                d->itf_alt[itf]   = 0u;
            }
        }
    }
    ev_purge_owner(owner);
    usbh_esp_unlock();
}

/* ---- Built-in JSON-RPC ops (usb.info, usb.devices, usb.vbus, usb.reset) --- */

static const char *speed_str(uint8_t s) {
    if (s == PEX_USB_SPEED_LOW)  { return "low"; }
    if (s == PEX_USB_SPEED_HIGH) { return "high"; }
    return "full";
}

int usbh_esp_rpc_op(const char *op, const char *frame, char *dst, size_t cap,
                    const char **err, const char **code) {
    if (!strcmp(op, "usb.info")) {
        pex_usb_host_info_t info;
        usbh_esp_host_info(&info);
        int ndev = usbh_esp_list(NULL, 0);
        snprintf(dst, cap,
                 "{\"present\":%s,\"backend\":\"%s\",\"backend_id\":%u,"
                 "\"max_devices\":%u,\"max_hubs\":%u,\"vbus_ctrl\":%s,"
                 "\"vbus_on\":%s,\"dual_role\":false,\"flags\":%u,\"devices\":%d}",
                 usbh_esp_present() ? "true" : "false",
                 usbh_esp_present() ? "max3421" : "none",
                 (unsigned)info.backend, (unsigned)info.max_devices,
                 (unsigned)info.max_hubs, info.vbus_ctrl ? "true" : "false",
                 info.vbus_on ? "true" : "false", (unsigned)info.flags, ndev);
        return 0;
    }

    if (!strcmp(op, "usb.devices")) {
        usbh_esp_lock();
        size_t o = (size_t)snprintf(dst, cap, "{\"devices\":[");
        bool first = true;
        for (uint8_t i = 0; i < USBH_DEV_SLOTS && o + 180u < cap; i++) {
            const usbh_dev_slot_t *d = &s_devs[i];
            if (!d->mounted) { continue; }
            o += (size_t)snprintf(dst + o, cap - o,
                "%s{\"handle\":%lu,\"daddr\":%u,\"vid\":%u,\"pid\":%u,"
                "\"vid_hex\":\"%04x\",\"pid_hex\":\"%04x\",\"bcd_device\":%u,"
                "\"class\":%u,\"subclass\":%u,\"proto\":%u,\"speed\":\"%s\","
                "\"num_itf\":%u,\"hub_addr\":%u,\"hub_port\":%u,\"claimed\":[",
                first ? "" : ",",
                (unsigned long)d->handle, (unsigned)d->daddr,
                (unsigned)d->dev_desc.idVendor, (unsigned)d->dev_desc.idProduct,
                (unsigned)d->dev_desc.idVendor, (unsigned)d->dev_desc.idProduct,
                (unsigned)d->dev_desc.bcdDevice,
                (unsigned)d->dev_desc.bDeviceClass,
                (unsigned)d->dev_desc.bDeviceSubClass,
                (unsigned)d->dev_desc.bDeviceProtocol,
                speed_str(d->speed), (unsigned)d->num_itf,
                (unsigned)d->hub_addr, (unsigned)d->hub_port);
            bool cf = true;
            for (uint8_t itf = 0; itf < USBH_MAX_ITFS && o + 8u < cap; itf++) {
                if (d->itf_owner[itf]) {
                    o += (size_t)snprintf(dst + o, cap - o, "%s%u", cf ? "" : ",", (unsigned)itf);
                    cf = false;
                }
            }
            o += (size_t)snprintf(dst + o, cap - o, "]}");
            first = false;
        }
        snprintf(dst + o, cap - o, "]}");
        usbh_esp_unlock();
        return 0;
    }

    if (!strcmp(op, "usb.vbus")) {
        int64_t cycle_ms = 0;
        int on = 0;
        if (pex_json_int(frame, "params.cycle_ms", &cycle_ms) && cycle_ms > 0) {
            int rc = usbh_esp_vbus_cycle((uint32_t)cycle_ms);
            if (rc != PEX_USB_OK) {
                *code = "not_supported";
                *err  = "no vbus switch gpio";
                return -1;
            }
            snprintf(dst, cap, "{\"vbus_ctrl\":true,\"cycling\":true,\"off_ms\":%ld,\"vbus_on\":false}",
                     (long)cycle_ms);
            return 0;
        }
        if (pex_json_bool(frame, "params.on", &on)) {
            int rc = usbh_esp_vbus_set(on);
            if (rc != PEX_USB_OK) {
                *code = "not_supported";
                *err  = "no vbus switch gpio";
                return -1;
            }
        }
        snprintf(dst, cap, "{\"vbus_ctrl\":%s,\"vbus_on\":%s}",
                 usbh_esp_vbus_has_ctrl() ? "true" : "false",
                 usbh_esp_vbus_is_on() ? "true" : "false");
        return 0;
    }

    if (!strcmp(op, "usb.reset")) {
        int64_t hval = 0;
        uint32_t handle = 0u;
        if (pex_json_int(frame, "params.handle", &hval) && hval > 0) {
            handle = (uint32_t)hval;
        } else if (pex_json_int(frame, "params.daddr", &hval) && hval > 0 && hval <= USBH_DEV_SLOTS) {
            usbh_esp_lock();
            usbh_dev_slot_t *d = slot_by_daddr((uint8_t)hval);
            if (d && d->mounted) { handle = d->handle; }
            usbh_esp_unlock();
        }
        if (handle == 0u) {
            *code = "bad_request";
            *err  = "need \"handle\"";
            return -1;
        }
        int rc = usbh_esp_reset_device(handle);
        if (rc == PEX_USB_ENODEV) {
            *code = "not_found";
            *err  = "not found";
            return -1;
        }
        if (rc != PEX_USB_OK) {
            *code = "io";
            *err  = "usb reset failed";
            return -1;
        }
        snprintf(dst, cap, "{\"reset\":true,\"handle\":%lu}", (unsigned long)handle);
        return 0;
    }

    *err = "not supported on this image";
    return -1;
}

#endif /* CONFIG_BTGW_USBH_MAX3421 */

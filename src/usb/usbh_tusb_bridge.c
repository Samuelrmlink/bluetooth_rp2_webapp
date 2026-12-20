/*
 * Single-core TinyUSB Host <-> usbh_core bridge.
 *
 * Used by Native RP2 (rhport 0) and MAX3421E SPI (rhport 1 / 0) where
 * TinyUSB runs directly on core0 inside the main loop. Provides:
 *   - Catch-all usbh_app_driver_get_cb() capturing every non-hub interface
 *     and snapshotting the raw 512 B configuration descriptor from
 *     usbh_get_enum_buf()
 *   - Non-blocking per-port hub/root re-enumeration pump
 *   - Direct usbh_ll_* transport calls into TinyUSB
 */
#include "usb/usbh_backend.h"

#include <stdio.h>
#include <string.h>

#include "autoconf.h"
#include "pico/time.h"
#include "tusb.h"
#include "host/hcd.h"
#include "host/usbh_pvt.h"

/* Provided by build-time patched usbh.c / hub.c (src/usb/patch_tinyusb.py). */
extern bool tuh_btgw_dev_info_get(uint8_t daddr, tusb_desc_device_t *desc,
                                  uint8_t *hub_addr, uint8_t *hub_port, uint8_t *num_itf);
extern bool tuh_btgw_usbh_enumerating(void);
extern bool tuh_btgw_hub_port_reenumerate(uint8_t hub_addr, uint8_t hub_port);

#define MAX_DADDR_CACHE (CFG_TUH_DEVICE_MAX + 1)

typedef struct {
    bool     captured;
    uint16_t cfg_len;
    uint8_t  cfg_desc[USBH_CFG_DESC_MAX];
} daddr_cache_t;

static daddr_cache_t s_cache[MAX_DADDR_CACHE];
static uint8_t s_rhport;

/* Non-blocking per-port re-enumeration schedule (same cadence as km_hostio.c). */
#define REENUM_SLOTS       4
#define REENUM_DELAY_US    300000ull
#define REENUM_RETRY_US    50000ull
#define REENUM_GIVEUP_US   8000000ull
#define REENUM_MIN_GAP_US  3000000ull

static struct {
    uint8_t  hub_addr, hub_port;
    bool     pending;
    uint64_t due_us, deadline_us, last_us;
} s_reenum[REENUM_SLOTS];

void usbh_tusb_bridge_set_rhport(uint8_t rhport) {
    s_rhport = rhport;
}

uint64_t usbh_ll_now_us(void) {
    return to_us_since_boot(get_absolute_time());
}

static int8_t map_result(xfer_result_t r) {
    switch (r) {
        case XFER_RESULT_SUCCESS: return USBH_OK;
        case XFER_RESULT_STALLED: return USBH_EPIPE;
        case XFER_RESULT_FAILED:  return USBH_EIO;
        case XFER_RESULT_INVALID: return USBH_EINVAL;
        default:                  return USBH_EIO;
    }
}

static uint8_t map_speed(tusb_speed_t sp) {
    switch (sp) {
        case TUSB_SPEED_LOW:  return USBH_SPEED_LOW;
        case TUSB_SPEED_HIGH: return USBH_SPEED_HIGH;
        default:              return USBH_SPEED_FULL;
    }
}

/* ---- Catch-all TinyUSB class driver ------------------------------------- */

static bool gen_drv_init(void) {
    memset(s_cache, 0, sizeof(s_cache));
    return true;
}

static bool gen_drv_deinit(void) {
    return true;
}

static bool gen_drv_open(uint8_t rhport, uint8_t dev_addr,
                         tusb_desc_interface_t const *itf_desc, uint16_t max_len) {
    (void)rhport;
    (void)max_len;
    if (!itf_desc || dev_addr == 0 || dev_addr >= MAX_DADDR_CACHE) {
        return false;
    }
    /* Never capture hubs: TinyUSB's built-in hub.c handles them. */
    if (itf_desc->bInterfaceClass == TUSB_CLASS_HUB) {
        return false;
    }
    daddr_cache_t *c = &s_cache[dev_addr];
    if (!c->captured) {
        c->captured = true;
        c->cfg_len = 0;
        const uint8_t *ebuf = usbh_get_enum_buf();
        if (ebuf) {
            const tusb_desc_configuration_t *cfg = (const tusb_desc_configuration_t *)ebuf;
            uint16_t tot = tu_le16toh(tu_unaligned_read16(&cfg->wTotalLength));
            if (tot > USBH_CFG_DESC_MAX) { tot = USBH_CFG_DESC_MAX; }
            if (tot >= sizeof(tusb_desc_configuration_t)) {
                memcpy(c->cfg_desc, ebuf, tot);
                c->cfg_len = tot;
            }
        }
    }
    return true;
}

static bool gen_drv_set_config(uint8_t daddr, uint8_t itf_num) {
    usbh_driver_set_config_complete(daddr, itf_num);
    return true;
}

static bool gen_drv_xfer_cb(uint8_t dev_addr, uint8_t ep_addr,
                            xfer_result_t result, uint32_t xferred_bytes) {
    (void)dev_addr; (void)ep_addr; (void)result; (void)xferred_bytes;
    return true;
}

static void gen_drv_close(uint8_t dev_addr) {
    if (dev_addr < MAX_DADDR_CACHE) {
        memset(&s_cache[dev_addr], 0, sizeof(s_cache[dev_addr]));
    }
}

static usbh_class_driver_t const s_gen_driver = {
    .name       = "BTGW_GEN",
    .init       = gen_drv_init,
    .deinit     = gen_drv_deinit,
    .open       = gen_drv_open,
    .set_config = gen_drv_set_config,
    .xfer_cb    = gen_drv_xfer_cb,
    .close      = gen_drv_close,
};

usbh_class_driver_t const *usbh_app_driver_get_cb(uint8_t *driver_count) {
    *driver_count = 1;
    return &s_gen_driver;
}

void tuh_mount_cb(uint8_t daddr) {
    if (daddr == 0 || daddr >= MAX_DADDR_CACHE) { return; }
    usbh_raw_dev_info_t info;
    memset(&info, 0, sizeof(info));
    info.daddr = daddr;
    info.speed = map_speed(tuh_speed_get(daddr));

    tusb_desc_device_t dd;
    memset(&dd, 0, sizeof(dd));
    if (tuh_btgw_dev_info_get(daddr, &dd, &info.hub_addr, &info.hub_port, &info.num_itf)) {
        info.vid          = dd.idVendor;
        info.pid          = dd.idProduct;
        info.bcd_device   = dd.bcdDevice;
        info.dev_class    = dd.bDeviceClass;
        info.dev_subclass = dd.bDeviceSubClass;
        info.dev_proto    = dd.bDeviceProtocol;
        info.idx_mfr      = dd.iManufacturer;
        info.idx_prod     = dd.iProduct;
        info.idx_serial   = dd.iSerialNumber;
    } else {
        tuh_vid_pid_get(daddr, &info.vid, &info.pid);
    }

    daddr_cache_t *c = &s_cache[daddr];
    if (c->captured && c->cfg_len > 0) {
        info.cfg_desc_len = c->cfg_len;
        memcpy(info.cfg_desc, c->cfg_desc, c->cfg_len);
        if (info.num_itf == 0 && c->cfg_len >= sizeof(tusb_desc_configuration_t)) {
            info.num_itf = c->cfg_desc[4]; /* bNumInterfaces */
        }
    }
    usbh_core_on_mount(&info);
}

void tuh_umount_cb(uint8_t daddr) {
    if (daddr < MAX_DADDR_CACHE) {
        memset(&s_cache[daddr], 0, sizeof(s_cache[daddr]));
    }
    usbh_core_on_umount(daddr);
}

/* ---- Transfer callbacks ------------------------------------------------- */

static void tusb_edpt_cb(tuh_xfer_t *xfer) {
    usbh_core_on_xfer_done(xfer->user_data, xfer->daddr, xfer->ep_addr,
                           map_result(xfer->result), xfer->actual_len,
                           usbh_ll_now_us());
}

static void tusb_ctrl_cb(tuh_xfer_t *xfer) {
    usbh_core_on_ctrl_done(xfer->user_data, xfer->daddr,
                           map_result(xfer->result), xfer->actual_len,
                           usbh_ll_now_us());
}

/* ---- Low-level transport hooks ----------------------------------------- */

bool usbh_ll_open_ep(uint8_t daddr, const uint8_t desc_ep[7]) {
    if (!desc_ep) { return false; }
    tusb_desc_endpoint_t ep;
    memcpy(&ep, desc_ep, sizeof(ep));
    return tuh_edpt_open(daddr, &ep);
}

bool usbh_ll_submit_xfer(uint8_t daddr, uint8_t ep_addr, uint8_t *buf, uint16_t len, uintptr_t token) {
    tuh_xfer_t xfer = {
        .daddr       = daddr,
        .ep_addr     = ep_addr,
        .buflen      = len,
        .buffer      = buf,
        .complete_cb = tusb_edpt_cb,
        .user_data   = token,
    };
    return tuh_edpt_xfer(&xfer);
}

bool usbh_ll_submit_ctrl(uint8_t daddr, const uint8_t setup8[8], uint8_t *buf, uintptr_t token) {
    tusb_control_request_t req;
    memcpy(&req, setup8, sizeof(req));
    tuh_xfer_t xfer = {
        .daddr       = daddr,
        .ep_addr     = 0,
        .setup       = &req,
        .buffer      = buf,
        .complete_cb = tusb_ctrl_cb,
        .user_data   = token,
    };
    return tuh_control_xfer(&xfer);
}

bool usbh_ll_abort_xfer(uint8_t daddr, uint8_t ep_addr) {
    bool ok = tuh_edpt_abort_xfer(daddr, ep_addr);
    usbh_core_on_abort_done(daddr, ep_addr);
    return ok;
}

static void reenum_schedule(uint8_t hub_addr, uint8_t hub_port) {
    uint64_t now = usbh_ll_now_us();
    int pick = -1;
    for (int i = 0; i < REENUM_SLOTS; i++) {
        if (s_reenum[i].hub_addr == hub_addr && s_reenum[i].hub_port == hub_port &&
            (s_reenum[i].pending || s_reenum[i].last_us != 0)) {
            pick = i;
            break;
        }
    }
    if (pick < 0) {
        for (int i = 0; i < REENUM_SLOTS; i++) {
            if (!s_reenum[i].pending && (pick < 0 || s_reenum[i].last_us < s_reenum[pick].last_us)) {
                pick = i;
            }
        }
    }
    if (pick < 0) { return; }
    uint64_t due = now + REENUM_DELAY_US;
    if (s_reenum[pick].last_us != 0 && s_reenum[pick].hub_addr == hub_addr &&
        s_reenum[pick].hub_port == hub_port &&
        s_reenum[pick].last_us + REENUM_MIN_GAP_US > due) {
        due = s_reenum[pick].last_us + REENUM_MIN_GAP_US;
    }
    s_reenum[pick].hub_addr = hub_addr;
    s_reenum[pick].hub_port = hub_port;
    s_reenum[pick].due_us = due;
    s_reenum[pick].deadline_us = due + REENUM_GIVEUP_US;
    s_reenum[pick].pending = true;
}

static void reenum_pump(void) {
    uint64_t now = usbh_ll_now_us();
    for (int i = 0; i < REENUM_SLOTS; i++) {
        if (!s_reenum[i].pending || now < s_reenum[i].due_us) { continue; }
        if (now >= s_reenum[i].deadline_us) {
            s_reenum[i].pending = false;
            continue;
        }
        bool started = false;
        if (tuh_btgw_usbh_enumerating()) {
            started = false;
        } else if (s_reenum[i].hub_addr == 0) {
            hcd_event_device_attach(s_rhport, false);
            started = true;
        } else {
#if CFG_TUH_HUB
            started = tuh_btgw_hub_port_reenumerate(s_reenum[i].hub_addr, s_reenum[i].hub_port);
#endif
        }
        if (started) {
            s_reenum[i].pending = false;
            s_reenum[i].last_us = now;
            return;
        }
        s_reenum[i].due_us = now + REENUM_RETRY_US;
    }
}

bool usbh_ll_reset_device(uint8_t daddr, uint8_t hub_addr, uint8_t hub_port) {
    (void)daddr;
    if (hub_addr != 0) {
        hcd_event_t ev = {
            .rhport = s_rhport,
            .event_id = HCD_EVENT_DEVICE_REMOVE,
            .connection = { .hub_addr = hub_addr, .hub_port = hub_port },
        };
        hcd_event_handler(&ev, false);
    } else {
        hcd_event_device_remove(s_rhport, false);
    }
    reenum_schedule(hub_addr, hub_port);
    return true;
}

void usbh_tusb_bridge_poll(void) {
    tuh_task();
    reenum_pump();
}

void usbh_backend_sof_stats(uint32_t *frames, uint32_t *max_gap_us) {
    if (frames) { *frames = 0; }
    if (max_gap_us) { *max_gap_us = 0; }
}

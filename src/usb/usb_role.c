#include "usb/usb_role.h"

#include <stdio.h>
#include <string.h>

#include "autoconf.h"
#include "pico/stdlib.h"
#if CONFIG_USB_DEVICE
#include "tusb.h"
#if CONFIG_NET_USB_NCM
#include "net/usb_ncm.h"
#endif
#endif
#if CONFIG_USBH
#include "usb/usbh_core.h"
#include "usb/usbh_backend.h"
#endif

extern bool btgw_usb_started;
extern void btgw_boot_service(void);

static bool s_dev_inited;
static bool s_host_inited;

void usb_device_init(void) {
#if CONFIG_USB_DEVICE
    if (s_dev_inited) { return; }
#if CONFIG_NET_USB_NCM
    usb_ncm_ensure_mac();
#endif
    tud_init(0);
    /* Warm-reset SE0 pulse so a host re-enumerates cleanly after watchdog or
     * SWD reset instead of clinging to a dead previous USB session. */
    tud_disconnect();
    sleep_ms(150);
    tud_connect();
    s_dev_inited = true;
    btgw_usb_started = true;
    /* Give the host a window to finish enumeration before flash init stalls
     * tud_task() for a sector erase. */
    absolute_time_t usb_up = make_timeout_time_ms(400);
    while (!time_reached(usb_up)) {
        btgw_boot_service();
    }
#endif
}

void usb_init(void) {
#if CONFIG_USB_DEVICE
    if (!s_dev_inited) {
        usb_device_init();
    }
#endif
#if CONFIG_USBH
    if (!s_host_inited) {
        usbh_core_init();
        if (usbh_backend_init()) {
            s_host_inited = true;
        } else {
            printf("usbh: backend init failed\n");
        }
    }
#endif
}

void usb_device_poll(void) {
#if CONFIG_USB_DEVICE
    if (s_dev_inited) {
        tud_task();
    }
#endif
}

void usb_poll(void) {
#if CONFIG_USB_DEVICE
    if (s_dev_inited) {
        tud_task();
    }
#endif
#if CONFIG_USBH
    if (s_host_inited) {
        usbh_core_poll();
    }
#endif
}

usb_role_t usb_role_get(void) {
#if CONFIG_USB_DEVICE && CONFIG_USBH
    return USB_ROLE_DUAL;
#elif CONFIG_USBH
    return USB_ROLE_HOST;
#elif CONFIG_USB_DEVICE
    return USB_ROLE_DEVICE;
#else
    return USB_ROLE_NONE;
#endif
}

void usb_host_info(usb_host_info_t *out) {
    if (!out) { return; }
    memset(out, 0, sizeof(*out));
#if CONFIG_USBH
    out->backend     = usbh_ll_backend_id();
    out->max_devices = (uint8_t)CONFIG_USBH_MAX_DEVICES;
    out->max_hubs    = (uint8_t)CONFIG_USBH_MAX_HUBS;
    out->vbus_ctrl   = usbh_ll_vbus_has_ctrl() ? 1u : 0u;
    out->vbus_on     = usbh_ll_vbus_get() ? 1u : 0u;
    out->dual_role   = usbh_ll_dual_role() ? 1u : 0u;
    out->flags       = s_host_inited ? 1u : 0u;
#endif
}

int usb_role_set(usb_role_t role) {
    return (role == usb_role_get()) ? 0 : -1;
}

#if !CONFIG_NET_USB_NCM
/* Stub for http.c's /api/debug/crash when USB-NCM is compiled out (e.g. Native Host-only). */
int usb_ncm_debug_report(char *buf, size_t cap) {
    (void)buf; (void)cap;
    return 0;
}
#endif

#if CONFIG_NET_WIFI && !CONFIG_BT_LE
/* Stub for src/net/wifi_ops.c when Wi-Fi is built without Bluetooth. */
bool bt_radio_busy(void) {
    return false;
}
#endif

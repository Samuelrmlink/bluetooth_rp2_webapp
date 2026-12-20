/*
 * PEX Group 20 (usb v1.0) on ESP32-C5 / ESP32-C6 (MAX3421E backend).
 *
 * - Forwards all 18 pex_usb_* host ABI calls to usb/usbh_esp_core.c tagged
 *   with pex_self() as owner.
 * - Dispatches hotplug and transfer completion callbacks strictly from
 *   pex_esp_usb_poll() (called on poll_task under pex_host_lock) via pex_call().
 * - On pex_esp_usb_unload() (invoked from both pex_esp_stop and pex_esp_unload),
 *   removes all listeners, cancels all transfers/streams, releases all
 *   interfaces, and purges queued events owned by the module.
 */
#include "sdkconfig.h"

#if CONFIG_BTGW_PEX_USB

#include "pex_esp_groups.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "usb/usbh_esp_core.h"

#define USB_LISTENERS 8

typedef struct {
    bool        used;
    pex_mod_t  *mod;
    uint16_t    vid;
    uint16_t    pid;
    pex_usb_fn  fn;
    void       *arg;
} usb_listener_t;

static usb_listener_t s_listeners[USB_LISTENERS];

static bool listener_matches(const usb_listener_t *l, uint16_t vid, uint16_t pid) {
    if (l->vid != 0u && vid != 0u && l->vid != vid) { return false; }
    if (l->pid != 0u && pid != 0u && l->pid != pid) { return false; }
    return true;
}

/* ---- PEX Group 20 Host API ------------------------------------------------ */

int pex_usb_host_info(pex_usb_host_info_t *out) {
    return usbh_esp_host_info(out);
}

int pex_usb_vbus_set(int on) {
    return usbh_esp_vbus_set(on);
}

int pex_usb_vbus_cycle(uint32_t off_ms) {
    return usbh_esp_vbus_cycle(off_ms);
}

int pex_usb_list(pex_usb_dev_info_t *out, size_t max_n) {
    return usbh_esp_list(out, max_n);
}

int pex_usb_dev_info(uint32_t dev_handle, pex_usb_dev_info_t *out) {
    return usbh_esp_dev_info(dev_handle, out);
}

int pex_usb_get_config_desc(uint32_t dev_handle, uint8_t *buf, size_t cap) {
    return usbh_esp_get_config_desc(dev_handle, buf, cap);
}

int pex_usb_reset_device(uint32_t dev_handle) {
    return usbh_esp_reset_device(dev_handle);
}

int pex_usb_claim_interface(uint32_t dev_handle, uint8_t itf_num) {
    return usbh_esp_claim_interface(pex_self(), dev_handle, itf_num);
}

int pex_usb_release_interface(uint32_t dev_handle, uint8_t itf_num) {
    return usbh_esp_release_interface(pex_self(), dev_handle, itf_num);
}

int pex_usb_set_interface(uint32_t dev_handle, uint8_t itf_num, uint8_t alt_setting, uintptr_t tag) {
    return usbh_esp_set_interface(pex_self(), dev_handle, itf_num, alt_setting, tag);
}

int pex_usb_clear_halt(uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag) {
    return usbh_esp_clear_halt(pex_self(), dev_handle, ep_addr, tag);
}

int pex_usb_listen(uint16_t vid, uint16_t pid, pex_usb_fn fn, void *arg) {
    pex_mod_t *m = pex_self();
    if (!m || !fn) { return PEX_USB_EINVAL; }
    for (int i = 0; i < USB_LISTENERS; i++) {
        if (!s_listeners[i].used) {
            s_listeners[i].used = true;
            s_listeners[i].mod  = m;
            s_listeners[i].vid  = vid;
            s_listeners[i].pid  = pid;
            s_listeners[i].fn   = fn;
            s_listeners[i].arg  = arg;
            return i;
        }
    }
    return PEX_USB_ENOMEM;
}

int pex_usb_unlisten(int listener_id) {
    pex_mod_t *m = pex_self();
    if (listener_id < 0 || listener_id >= USB_LISTENERS) { return PEX_USB_EINVAL; }
    if (!s_listeners[listener_id].used || s_listeners[listener_id].mod != m) {
        return PEX_USB_EINVAL;
    }
    memset(&s_listeners[listener_id], 0, sizeof s_listeners[listener_id]);
    return PEX_USB_OK;
}

int pex_usb_control_xfer(uint32_t dev_handle, const pex_usb_setup_t *setup,
                         const uint8_t *out_data, uint32_t timeout_ms, uintptr_t tag) {
    return usbh_esp_control_xfer(pex_self(), dev_handle, setup, out_data, timeout_ms, tag);
}

int pex_usb_get_string(uint32_t dev_handle, uint8_t str_idx, uint16_t langid, uintptr_t tag) {
    return usbh_esp_get_string(pex_self(), dev_handle, str_idx, langid, tag);
}

int pex_usb_xfer(uint32_t dev_handle, uint8_t ep_addr,
                 uint8_t *buf, uint16_t len, uint32_t timeout_ms, uintptr_t tag) {
    return usbh_esp_xfer(pex_self(), dev_handle, ep_addr, buf, len, timeout_ms, tag);
}

int pex_usb_intr_stream(uint32_t dev_handle, uint8_t ep_in, uint16_t max_len,
                        int enable, uintptr_t tag) {
    return usbh_esp_intr_stream(pex_self(), dev_handle, ep_in, max_len, enable, tag);
}

int pex_usb_cancel(uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag) {
    return usbh_esp_cancel(pex_self(), dev_handle, ep_addr, tag);
}

/* ---- Poll & Lifecycle Cleanup --------------------------------------------- */

void pex_esp_usb_poll(void) {
    static usbh_esp_ev_item_t item;
    for (int budget = 0; budget < 16; budget++) {
        if (!usbh_esp_ev_pop(&item)) { break; }

        bool is_lifecycle = (item.ev.kind == PEX_USB_EV_ATTACH ||
                             item.ev.kind == PEX_USB_EV_DETACH ||
                             item.ev.kind == PEX_USB_EV_OVER_LIMIT);

        if (is_lifecycle) {
            for (int i = 0; i < USB_LISTENERS; i++) {
                if (!s_listeners[i].used || !s_listeners[i].mod || !s_listeners[i].fn) { continue; }
                if (!listener_matches(&s_listeners[i], item.vid, item.pid)) { continue; }
                pex_mod_t *mod = s_listeners[i].mod;
                pex_usb_fn fn  = s_listeners[i].fn;
                void      *arg = s_listeners[i].arg;
                (void)pex_call(mod, (uint32_t)(uintptr_t)fn,
                               (uint32_t)(uintptr_t)&item.ev,
                               (uint32_t)(uintptr_t)item.data,
                               (uint32_t)(uintptr_t)arg, 0u);
            }
        } else if (item.owner != NULL) {
            pex_mod_t *owner = (pex_mod_t *)item.owner;
            /* Copy IN payload back to caller buffer before callback if module is still active. */
            if (item.user_buf && item.data && item.ev.actual_len > 0u) {
                uint32_t n = item.ev.actual_len;
                if (n > item.user_buf_cap) { n = item.user_buf_cap; }
                memcpy(item.user_buf, item.data, n);
            }
            for (int i = 0; i < USB_LISTENERS; i++) {
                if (!s_listeners[i].used || s_listeners[i].mod != owner || !s_listeners[i].fn) {
                    continue;
                }
                if (!listener_matches(&s_listeners[i], item.vid, item.pid)) { continue; }
                pex_usb_fn fn  = s_listeners[i].fn;
                void      *arg = s_listeners[i].arg;
                (void)pex_call(owner, (uint32_t)(uintptr_t)fn,
                               (uint32_t)(uintptr_t)&item.ev,
                               (uint32_t)(uintptr_t)item.data,
                               (uint32_t)(uintptr_t)arg, 0u);
            }
        }

        usbh_esp_ev_done(&item);
    }
}

void pex_esp_usb_unload(pex_mod_t *m) {
    if (!m) { return; }
    for (int i = 0; i < USB_LISTENERS; i++) {
        if (s_listeners[i].used && s_listeners[i].mod == m) {
            memset(&s_listeners[i], 0, sizeof s_listeners[i]);
        }
    }
    usbh_esp_owner_cleanup(m);
}

#endif /* CONFIG_BTGW_PEX_USB */

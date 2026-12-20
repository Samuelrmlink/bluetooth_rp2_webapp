#ifndef BTGW_USBH_ESP_CORE_H
#define BTGW_USBH_ESP_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sdkconfig.h"

#if CONFIG_BTGW_USBH_MAX3421

#include "pex_rt.h"

/* ---- Backend lifecycle (usbh_esp_max3421.c) ------------------------------- */

/* Probe and bring up MAX3421E on shared SPI2 + GPIO INT + poll task.
 * Returns false (and releases SPI2) when no MAX3421E responds. */
bool usbh_esp_init(void);
bool usbh_esp_present(void);
void usbh_esp_notify_task(void);

/* Optional VBUS 5V switch control (CONFIG_BTGW_USBH_VBUS_PIN). */
bool usbh_esp_vbus_has_ctrl(void);
bool usbh_esp_vbus_is_on(void);
int  usbh_esp_vbus_set(int on);
int  usbh_esp_vbus_cycle(uint32_t off_ms);

/* ---- Core host mutex & tick (usbh_esp_core.c) ----------------------------- */

void usbh_esp_core_init(void);
void usbh_esp_lock(void);
void usbh_esp_unlock(void);
void usbh_esp_core_tick_locked(void);

/* ---- Core host operations (called by pex_esp_usb.c and RPC ops) ----------- */

int usbh_esp_host_info(pex_usb_host_info_t *out);
int usbh_esp_list(pex_usb_dev_info_t *out, size_t max_n);
int usbh_esp_dev_info(uint32_t dev_handle, pex_usb_dev_info_t *out);
int usbh_esp_get_config_desc(uint32_t dev_handle, uint8_t *buf, size_t cap);
int usbh_esp_reset_device(uint32_t dev_handle);

int usbh_esp_claim_interface(void *owner, uint32_t dev_handle, uint8_t itf_num);
int usbh_esp_release_interface(void *owner, uint32_t dev_handle, uint8_t itf_num);
int usbh_esp_set_interface(void *owner, uint32_t dev_handle, uint8_t itf_num,
                           uint8_t alt_setting, uintptr_t tag);
int usbh_esp_clear_halt(void *owner, uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag);

int usbh_esp_control_xfer(void *owner, uint32_t dev_handle, const pex_usb_setup_t *setup,
                          const uint8_t *out_data, uint32_t timeout_ms, uintptr_t tag);
int usbh_esp_get_string(void *owner, uint32_t dev_handle, uint8_t str_idx,
                        uint16_t langid, uintptr_t tag);
int usbh_esp_xfer(void *owner, uint32_t dev_handle, uint8_t ep_addr,
                  uint8_t *buf, uint16_t len, uint32_t timeout_ms, uintptr_t tag);
int usbh_esp_intr_stream(void *owner, uint32_t dev_handle, uint8_t ep_in,
                         uint16_t max_len, int enable, uintptr_t tag);
int usbh_esp_cancel(void *owner, uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag);

/* Cancel all transfers/streams, release all interfaces, and purge queued
 * events owned by `owner` (called on PEX module stop/unload). */
void usbh_esp_owner_cleanup(void *owner);

/* Queued event pop for pex_esp_usb_poll() (runs on poll_task under pex_host_lock). */
typedef struct {
    pex_usb_event_t ev;
    void           *owner;
    uint16_t        vid;
    uint16_t        pid;
    uint8_t        *user_buf;     /* non-NULL for IN pex_usb_xfer() copy-back */
    uint16_t        user_buf_cap;
    const uint8_t  *data;
    uint8_t        *heap_data;    /* if non-NULL, caller frees with usbh_esp_ev_done() */
    uint8_t         inline_data[256];
} usbh_esp_ev_item_t;

bool usbh_esp_ev_pop(usbh_esp_ev_item_t *out);
void usbh_esp_ev_done(usbh_esp_ev_item_t *item);

/* ---- Built-in JSON-RPC ops (usb.info, usb.devices, usb.vbus, usb.reset) --- */

int usbh_esp_rpc_op(const char *op, const char *frame, char *dst, size_t cap,
                    const char **err, const char **code);

#endif /* CONFIG_BTGW_USBH_MAX3421 */

#endif

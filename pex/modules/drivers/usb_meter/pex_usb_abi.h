#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Exact C types & prototypes for PEX Host API Group 20 (`usb` v1.0).
 * Once Group 20 is generated into `pex_api.h` via `pex/host_api.json`,
 * `#ifdef PEX_GROUP_USB` guards prevent duplicate declarations.
 */

#ifndef PEX_GROUP_USB
#define PEX_GROUP_USB 20u

enum {
    PEX_USB_BACKEND_NONE    = 0,
    PEX_USB_BACKEND_NATIVE  = 1,
    PEX_USB_BACKEND_PIO     = 2,
    PEX_USB_BACKEND_MAX3421 = 3,
};

enum {
    PEX_USB_SPEED_FULL = 0,
    PEX_USB_SPEED_LOW  = 1,
    PEX_USB_SPEED_HIGH = 2,
};

enum {
    PEX_USB_EV_ATTACH     = 1,
    PEX_USB_EV_DETACH     = 2,
    PEX_USB_EV_XFER_DONE  = 3,
    PEX_USB_EV_CTRL_DONE  = 4,
    PEX_USB_EV_OVER_LIMIT = 5,
};

enum {
    PEX_USB_OK        =  0,
    PEX_USB_EPIPE     = -1,
    PEX_USB_ETIMEDOUT = -2,
    PEX_USB_ENODEV    = -3,
    PEX_USB_EIO       = -4,
    PEX_USB_ECANCEL   = -5,
    PEX_USB_EBUSY     = -6,
    PEX_USB_EINVAL    = -7,
    PEX_USB_ENOMEM    = -8,
};

typedef struct {
    uint8_t  backend;
    uint8_t  max_devices;
    uint8_t  max_hubs;
    uint8_t  vbus_ctrl;
    uint8_t  vbus_on;
    uint8_t  dual_role;
    uint16_t flags;
} pex_usb_host_info_t;

typedef struct {
    uint32_t handle;
    uint16_t vid, pid;
    uint16_t bcd_device;
    uint8_t  dev_class, dev_subclass, dev_proto;
    uint8_t  speed;
    uint8_t  num_itf;
    uint8_t  hub_addr;
    uint8_t  hub_port;
    uint8_t  idx_mfr, idx_prod, idx_serial;
    uint8_t  _pad;
} pex_usb_dev_info_t;

typedef struct {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} pex_usb_setup_t;

typedef struct {
    uint8_t   kind;
    uint8_t   ep_addr;
    int8_t    status;
    uint8_t   _pad;
    uint32_t  dev_handle;
    uintptr_t tag;
    uint32_t  actual_len;
    uint64_t  timestamp_us;
} pex_usb_event_t;

typedef void (*pex_usb_fn)(const pex_usb_event_t *ev, const uint8_t *data, void *arg);

int pex_usb_host_info(pex_usb_host_info_t *out);
int pex_usb_vbus_set(int on);
int pex_usb_vbus_cycle(uint32_t off_ms);
int pex_usb_list(pex_usb_dev_info_t *out, size_t max_n);
int pex_usb_dev_info(uint32_t dev_handle, pex_usb_dev_info_t *out);
int pex_usb_get_config_desc(uint32_t dev_handle, uint8_t *buf, size_t cap);
int pex_usb_reset_device(uint32_t dev_handle);
int pex_usb_claim_interface(uint32_t dev_handle, uint8_t itf_num);
int pex_usb_release_interface(uint32_t dev_handle, uint8_t itf_num);
int pex_usb_set_interface(uint32_t dev_handle, uint8_t itf_num, uint8_t alt_setting, uintptr_t tag);
int pex_usb_clear_halt(uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag);
int pex_usb_listen(uint16_t vid, uint16_t pid, pex_usb_fn fn, void *arg);
int pex_usb_unlisten(int listener_id);
int pex_usb_control_xfer(uint32_t dev_handle, const pex_usb_setup_t *setup,
                         const uint8_t *out_data, uint32_t timeout_ms, uintptr_t tag);
int pex_usb_get_string(uint32_t dev_handle, uint8_t str_idx, uint16_t langid, uintptr_t tag);
int pex_usb_xfer(uint32_t dev_handle, uint8_t ep_addr,
                 uint8_t *buf, uint16_t len, uint32_t timeout_ms, uintptr_t tag);
int pex_usb_intr_stream(uint32_t dev_handle, uint8_t ep_in, uint16_t max_len, int enable, uintptr_t tag);
int pex_usb_cancel(uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag);
#endif

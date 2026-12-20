#ifndef BTGW_USBH_BACKEND_H
#define BTGW_USBH_BACKEND_H

/*
 * Internal boundary between the platform-independent usbh_core.c and the
 * three USB Host backends (Native RP2, PIO-USB on core1, MAX3421E SPI),
 * plus host unit-test mocks.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define USBH_CFG_DESC_MAX  512u

/* Match PEX_USB_BACKEND_* constants in pex/host_api.json */
#define USBH_BACKEND_NONE    0u
#define USBH_BACKEND_NATIVE  1u
#define USBH_BACKEND_PIO     2u
#define USBH_BACKEND_MAX3421 3u

/* Match PEX_USB_SPEED_* constants in pex/host_api.json */
#define USBH_SPEED_FULL      0u
#define USBH_SPEED_LOW       1u
#define USBH_SPEED_HIGH      2u

/* Match PEX_USB_* status codes in pex/host_api.json */
#define USBH_OK              0
#define USBH_EPIPE           (-1)
#define USBH_ETIMEDOUT       (-2)
#define USBH_ENODEV          (-3)
#define USBH_EIO             (-4)
#define USBH_ECANCEL         (-5)
#define USBH_EBUSY           (-6)
#define USBH_EINVAL          (-7)
#define USBH_ENOMEM          (-8)

typedef struct {
    uint8_t  daddr;
    uint16_t vid, pid;
    uint16_t bcd_device;
    uint8_t  dev_class, dev_subclass, dev_proto;
    uint8_t  speed;
    uint8_t  num_itf;
    uint8_t  hub_addr;
    uint8_t  hub_port;
    uint8_t  idx_mfr, idx_prod, idx_serial;
    uint16_t cfg_desc_len;
    uint8_t  cfg_desc[USBH_CFG_DESC_MAX];
} usbh_raw_dev_info_t;

/* Backend lifecycle (implemented by active backend .c) */
bool usbh_backend_init(void);
void usbh_backend_poll(void);

/* Low-level transport hooks called by usbh_core.c (core0 only) */
bool     usbh_ll_open_ep(uint8_t daddr, const uint8_t desc_ep[7]);
bool     usbh_ll_submit_xfer(uint8_t daddr, uint8_t ep_addr, uint8_t *buf, uint16_t len, uintptr_t token);
bool     usbh_ll_submit_ctrl(uint8_t daddr, const uint8_t setup8[8], uint8_t *buf, uintptr_t token);
bool     usbh_ll_abort_xfer(uint8_t daddr, uint8_t ep_addr);
bool     usbh_ll_reset_device(uint8_t daddr, uint8_t hub_addr, uint8_t hub_port);
void     usbh_ll_poll(void);
uint64_t usbh_ll_now_us(void);
int      usbh_ll_vbus_set(bool on);
bool     usbh_ll_vbus_get(void);
bool     usbh_ll_vbus_has_ctrl(void);
uint8_t  usbh_ll_backend_id(void);
bool     usbh_ll_dual_role(void);

/* Backend -> usbh_core.c callbacks (ALWAYS invoked on core0) */
void usbh_core_on_mount(const usbh_raw_dev_info_t *info);
void usbh_core_on_umount(uint8_t daddr);
void usbh_core_on_xfer_done(uintptr_t token, uint8_t daddr, uint8_t ep_addr,
                            int8_t status, uint32_t actual_len, uint64_t timestamp_us);
void usbh_core_on_ctrl_done(uintptr_t token, uint8_t daddr,
                            int8_t status, uint32_t actual_len, uint64_t timestamp_us);
void usbh_core_on_abort_done(uint8_t daddr, uint8_t ep_addr);

/* Optional PIO-USB diagnostics (stubbed on non-PIO backends) */
void usbh_backend_sof_stats(uint32_t *frames, uint32_t *max_gap_us);

/* Shared single-core TinyUSB bridge helper (Native & MAX3421E) */
void usbh_tusb_bridge_set_rhport(uint8_t rhport);
void usbh_tusb_bridge_poll(void);

#endif

#ifndef BTGW_USBH_CORE_H
#define BTGW_USBH_CORE_H

/*
 * Platform-independent generic USB Host Core.
 *
 * Manages:
 *   - Device registry with monotonic handle = (mount_gen << 8) | daddr
 *   - Cached device descriptor + 512 B raw active configuration descriptor
 *   - Per-interface ownership table (owner = system tag or pex_mod_t *)
 *   - Serialized global EP0 control queue (control_xfer, get_string,
 *     set_interface, clear_halt)
 *   - Static DMA-safe transfer staging slots with monotonic xfer_gen,
 *     host-enforced timeouts with mandatory tuh_edpt_abort_xfer(), and
 *     dead-endpoint failure cutoff (USBH_DEAD_XFER_LIMIT = 8)
 *   - Host-managed auto-rearming Interrupt IN streaming with 1 s backoff
 *   - Non-blocking VBUS power cycling & full owner auto-cleanup
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "usb/usbh_backend.h"

/* Event kinds (exact match to PEX_USB_EV_*) */
#define USBH_EV_ATTACH      1u
#define USBH_EV_DETACH      2u
#define USBH_EV_XFER_DONE   3u
#define USBH_EV_CTRL_DONE   4u
#define USBH_EV_OVER_LIMIT  5u

#define USBH_DEAD_XFER_LIMIT      8u
#define USBH_INTR_BACKOFF_US      1000000ull
#define USBH_DEFAULT_TIMEOUT_MS   2000u
#if defined(PICO_RP2040) && PICO_RP2040
#define USBH_CTRL_Q_LEN           4u
#define USBH_XFER_SLOTS           4u
#define USBH_XFER_BUF_MAX         1088u
#else
#define USBH_CTRL_Q_LEN           8u
#define USBH_XFER_SLOTS           8u
#define USBH_XFER_BUF_MAX         1536u
#endif
#define USBH_CTRL_BUF_MAX         256u
#define USBH_INTR_BUF_MAX         128u
#define USBH_MAX_ITF_PER_DEV      16u
#define USBH_MAX_STREAMS          4u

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
} usbh_dev_info_t;

typedef struct {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} usbh_setup_t;

typedef struct {
    uint8_t   kind;
    uint8_t   ep_addr;
    int8_t    status;
    uint8_t   _pad;
    uint32_t  dev_handle;
    uintptr_t tag;
    uint32_t  actual_len;
    uint64_t  timestamp_us;
} usbh_event_t;

/* Observer sink (e.g. pex_gw_usb.c). owner==NULL for broadcast hotplug events
 * (ATTACH/DETACH/OVER_LIMIT); owner==submitter for XFER_DONE/CTRL_DONE. */
typedef void (*usbh_event_sink_fn)(void *owner, uint16_t vid, uint16_t pid,
                                   const usbh_event_t *ev, const uint8_t *data,
                                   size_t data_len);

void usbh_core_init(void);
void usbh_core_poll(void);
void usbh_core_set_event_sink(usbh_event_sink_fn fn);

/* Device discovery & descriptors */
int usbh_core_list(usbh_dev_info_t *out, size_t max_n);
int usbh_core_dev_info(uint32_t dev_handle, usbh_dev_info_t *out);
int usbh_core_get_config_desc(uint32_t dev_handle, uint8_t *buf, size_t cap);
uint16_t usbh_core_claimed_mask(uint32_t dev_handle);
int usbh_core_reset_device(uint32_t dev_handle);

/* VBUS power management */
int usbh_core_vbus_set(bool on);
int usbh_core_vbus_cycle(uint32_t off_ms);

/* Interface ownership */
int usbh_core_claim_interface(void *owner, uint32_t dev_handle, uint8_t itf_num);
int usbh_core_release_interface(void *owner, uint32_t dev_handle, uint8_t itf_num);

/* Async EP0 control requests (serialized via s_ctrl_q) */
int usbh_core_control_xfer(void *owner, uint32_t dev_handle,
                           const usbh_setup_t *setup, const uint8_t *out_data,
                           uint32_t timeout_ms, uintptr_t tag);
int usbh_core_get_string(void *owner, uint32_t dev_handle,
                         uint8_t str_idx, uint16_t langid, uintptr_t tag);
int usbh_core_set_interface(void *owner, uint32_t dev_handle,
                            uint8_t itf_num, uint8_t alt_setting, uintptr_t tag);
int usbh_core_clear_halt(void *owner, uint32_t dev_handle,
                         uint8_t ep_addr, uintptr_t tag);

/* Async Bulk/Interrupt transfers & auto-rearming Interrupt IN stream */
int usbh_core_xfer(void *owner, uint32_t dev_handle, uint8_t ep_addr,
                   uint8_t *buf, uint16_t len, uint32_t timeout_ms, uintptr_t tag);
int usbh_core_intr_stream(void *owner, uint32_t dev_handle, uint8_t ep_in,
                          uint16_t max_len, bool enable, uintptr_t tag);
int usbh_core_cancel(void *owner, uint32_t dev_handle, uint8_t ep_addr, uintptr_t tag);

/* Automatic cleanup on module stop / unload / slice abort */
void usbh_core_release_owner(void *owner);

/* Diagnostic stats */
typedef struct {
    uint32_t mounts;
    uint32_t umounts;
    uint32_t over_limit;
    uint32_t aborts;
    uint32_t timeouts;
    uint32_t dead_cutoffs;
} usbh_core_stats_t;

void usbh_core_stats(usbh_core_stats_t *out);

#endif

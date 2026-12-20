/*
 * PIO-USB Dual-Role Host backend (core1 + dedicated PIO block + RAM SOF ISR).
 *
 * Hardening carried over from km003c_rp2_webapp:
 *   1. Static 4 KiB .bss stack via multicore_launch_core1_with_stack() so
 *      SCRATCH_X crash records (src/util/scratch_layout.h) are NEVER touched.
 *   2. Dedicated PIO block reserved in pio_res with PIO_LOAD_PROTECT
 *      (pio0 on RP2040 so CYW43 keeps pio1; pio1/pio2 on RP2350 so SDIO
 *      keeps pio0 and CYW43 keeps pio2), plus DP/DM/VBUS in pins_reserve().
 *   3. Bare hardware alarm SOF ISR at PICO_HIGHEST_IRQ_PRIORITY with
 *      skip_alarm_pool=true + RAM flashsafe park_isr + RAM CRC/FIFO wraps.
 *   4. Lock-free SPSC rings bridging core1 TinyUSB <-> core0 usbh_core so
 *      PEX callbacks and bus RPC stay 100% single-threaded on core0.
 *   5. Core0 4 s SOF-freeze watchdog triggering clean watchdog reboot.
 */
#include "usb/usbh_backend.h"

#include <stdio.h>
#include <string.h>

#include "autoconf.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/pio.h"
#include "hardware/structs/timer.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "hardware/watchdog.h"
#include "pico/flash.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "pio_usb.h"
#include "pio_usb_ll.h"
#include "tusb.h"
#include "host/hcd.h"
#include "host/usbh_pvt.h"
#include "io/pio_res.h"
#if CONFIG_IO_PINS
#include "io/pins.h"
#endif

_Static_assert(3 * CONFIG_USBH_MAX_DEVICES + 2 * CONFIG_USBH_MAX_HUBS <= PIO_USB_EP_POOL_CNT,
               "CONFIG_USBH_MAX_DEVICES + HUBS exceeds Pico-PIO-USB 32-endpoint pool");

extern bool tuh_btgw_dev_info_get(uint8_t daddr, tusb_desc_device_t *desc,
                                  uint8_t *hub_addr, uint8_t *hub_port, uint8_t *num_itf);
extern bool tuh_btgw_usbh_enumerating(void);
extern bool tuh_btgw_hub_port_reenumerate(uint8_t hub_addr, uint8_t hub_port);

#define PIO_HOST_RHPORT    1u
#define PIO_SOF_ALARM      2u
#define PIO_SOF_PERIOD_US  1000u
#define PIO_SOF_FREEZE_MS  4000u

/* Static 4 KiB core1 stack in .bss — preserves SCRATCH_X crash records! */
static uint32_t s_core1_stack[4096u / sizeof(uint32_t)] __attribute__((aligned(8)));

static uint8_t  s_pio_block;
static uint8_t  s_dma_tx_ch;
static volatile bool s_vbus_on;
static volatile bool s_core1_ready;

/* Bare HW alarm SOF state (core1 ISR writes, core0 watchdog reads). */
static uint32_t          s_sof_target;
static volatile uint32_t s_sof_frames;
static volatile uint32_t s_sof_last_us;
static volatile uint32_t s_sof_max_gap_us;

/* Core0 4 s SOF-freeze watchdog state. */
static uint32_t s_wd_last_frames;
static uint32_t s_wd_last_change_ms;

/* ---- Cross-core lock-free SPSC rings ----------------------------------- */

#if defined(PICO_RP2040) && PICO_RP2040
#define CMD_RING_SZ  16u /* power of 2 */
#define EV_RING_SZ   16u /* power of 2 */
#else
#define CMD_RING_SZ  32u /* power of 2 */
#define EV_RING_SZ   32u /* power of 2 */
#endif

typedef enum {
    CMD_NONE = 0,
    CMD_OPEN_EP,
    CMD_XFER_SUBMIT,
    CMD_CTRL_SUBMIT,
    CMD_ABORT_XFER,
    CMD_RESET_DEV,
    CMD_VBUS_SET,
} pio_cmd_kind_t;

typedef struct {
    uint8_t   kind;
    uint8_t   daddr;
    uint8_t   ep_addr;
    uint8_t   aux;
    uint16_t  len;
    uint8_t   bytes[8]; /* desc_ep[7] or setup8[8] */
    uint8_t  *buf;
    uintptr_t token;
} pio_cmd_t;

typedef enum {
    EV_NONE = 0,
    EV_MOUNT,
    EV_UMOUNT,
    EV_XFER_DONE,
    EV_CTRL_DONE,
    EV_ABORT_DONE,
} pio_ev_kind_t;

typedef struct {
    uint8_t   kind;
    uint8_t   daddr;
    uint8_t   ep_addr;
    int8_t    status;
    uint32_t  actual_len;
    uintptr_t token;
    uint64_t  timestamp_us;
    uint8_t   mount_idx; /* index into s_mount_pool for EV_MOUNT */
} pio_ev_t;

static pio_cmd_t        s_cmd_ring[CMD_RING_SZ];
static volatile uint32_t s_cmd_head, s_cmd_tail;

static pio_ev_t         s_ev_ring[EV_RING_SZ];
static volatile uint32_t s_ev_head, s_ev_tail;

/* Small pool for passing 512 B config descriptor on EV_MOUNT without bloating every ring slot. */
#if defined(PICO_RP2040) && PICO_RP2040
#define MOUNT_POOL_SZ 2u
#else
#define MOUNT_POOL_SZ 4u
#endif
static usbh_raw_dev_info_t s_mount_pool[MOUNT_POOL_SZ];
static volatile uint8_t    s_mount_busy[MOUNT_POOL_SZ];

static bool cmd_push(const pio_cmd_t *c) {
    uint32_t h = s_cmd_head;
    uint32_t t = s_cmd_tail;
    __dmb();
    if ((uint32_t)(h - t) >= CMD_RING_SZ) {
        return false;
    }
    s_cmd_ring[h & (CMD_RING_SZ - 1u)] = *c;
    __dmb();
    s_cmd_head = h + 1u;
    return true;
}

static bool cmd_pop(pio_cmd_t *out) {
    uint32_t t = s_cmd_tail;
    uint32_t h = s_cmd_head;
    __dmb();
    if (t == h) {
        return false;
    }
    *out = s_cmd_ring[t & (CMD_RING_SZ - 1u)];
    __dmb();
    s_cmd_tail = t + 1u;
    return true;
}

static bool ev_push(const pio_ev_t *e) {
    uint32_t h = s_ev_head;
    uint32_t t = s_ev_tail;
    __dmb();
    if ((uint32_t)(h - t) >= EV_RING_SZ) {
        return false;
    }
    s_ev_ring[h & (EV_RING_SZ - 1u)] = *e;
    __dmb();
    s_ev_head = h + 1u;
    return true;
}

static bool ev_pop(pio_ev_t *out) {
    uint32_t t = s_ev_tail;
    uint32_t h = s_ev_head;
    __dmb();
    if (t == h) {
        return false;
    }
    *out = s_ev_ring[t & (EV_RING_SZ - 1u)];
    __dmb();
    s_ev_tail = t + 1u;
    return true;
}

/* ---- Core1 TinyUSB catch-all driver & re-enum pump --------------------- */

#define MAX_DADDR_CACHE (CFG_TUH_DEVICE_MAX + 1)

/* TinyUSB enumerates one device at a time: open() captures the active config
 * descriptor for the device currently being enumerated, and tuh_mount_cb()
 * hands it off into s_mount_pool immediately after SET_CONFIGURATION. */
static uint8_t  s_c1_enum_daddr;
static uint16_t s_c1_enum_cfg_len;
static uint8_t  s_c1_enum_cfg[USBH_CFG_DESC_MAX];

#define REENUM_SLOTS      4
#define REENUM_DELAY_US   300000ull
#define REENUM_RETRY_US   50000ull
#define REENUM_GIVEUP_US  8000000ull
#define REENUM_MIN_GAP_US 3000000ull

static struct {
    uint8_t  hub_addr, hub_port;
    bool     pending;
    uint64_t due_us, deadline_us, last_us;
} s_c1_reenum[REENUM_SLOTS];

static inline uint64_t now_us_hw(void) {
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

static bool pio_drv_init(void) {
    s_c1_enum_daddr = 0;
    s_c1_enum_cfg_len = 0;
    return true;
}

static bool pio_drv_deinit(void) {
    return true;
}

static bool pio_drv_open(uint8_t rhport, uint8_t dev_addr,
                         tusb_desc_interface_t const *itf_desc, uint16_t max_len) {
    (void)rhport;
    (void)max_len;
    if (!itf_desc || dev_addr == 0 || dev_addr >= MAX_DADDR_CACHE) {
        return false;
    }
    if (itf_desc->bInterfaceClass == TUSB_CLASS_HUB) {
        return false;
    }
    if (s_c1_enum_daddr != dev_addr) {
        s_c1_enum_daddr = dev_addr;
        s_c1_enum_cfg_len = 0;
        const uint8_t *ebuf = usbh_get_enum_buf();
        if (ebuf) {
            const tusb_desc_configuration_t *cfg = (const tusb_desc_configuration_t *)ebuf;
            uint16_t tot = tu_le16toh(tu_unaligned_read16(&cfg->wTotalLength));
            if (tot > USBH_CFG_DESC_MAX) { tot = USBH_CFG_DESC_MAX; }
            if (tot >= sizeof(tusb_desc_configuration_t)) {
                memcpy(s_c1_enum_cfg, ebuf, tot);
                s_c1_enum_cfg_len = tot;
            }
        }
    }
    return true;
}

static bool pio_drv_set_config(uint8_t daddr, uint8_t itf_num) {
    usbh_driver_set_config_complete(daddr, itf_num);
    return true;
}

static bool pio_drv_xfer_cb(uint8_t dev_addr, uint8_t ep_addr,
                            xfer_result_t result, uint32_t xferred_bytes) {
    (void)dev_addr; (void)ep_addr; (void)result; (void)xferred_bytes;
    return true;
}

static void pio_drv_close(uint8_t dev_addr) {
    if (s_c1_enum_daddr == dev_addr) {
        s_c1_enum_daddr = 0;
        s_c1_enum_cfg_len = 0;
    }
}

static usbh_class_driver_t const s_pio_gen_driver = {
    .name       = "BTGW_PIO_GEN",
    .init       = pio_drv_init,
    .deinit     = pio_drv_deinit,
    .open       = pio_drv_open,
    .set_config = pio_drv_set_config,
    .xfer_cb    = pio_drv_xfer_cb,
    .close      = pio_drv_close,
};

usbh_class_driver_t const *usbh_app_driver_get_cb(uint8_t *driver_count) {
    *driver_count = 1;
    return &s_pio_gen_driver;
}

void tuh_mount_cb(uint8_t daddr) {
    if (daddr == 0 || daddr >= MAX_DADDR_CACHE) { return; }
    int slot = -1;
    for (uint8_t i = 0; i < MOUNT_POOL_SZ; i++) {
        if (!s_mount_busy[i]) { slot = i; break; }
    }
    if (slot < 0) { return; }

    usbh_raw_dev_info_t *info = &s_mount_pool[slot];
    memset(info, 0, sizeof(*info));
    info->daddr = daddr;
    info->speed = map_speed(tuh_speed_get(daddr));

    tusb_desc_device_t dd;
    memset(&dd, 0, sizeof(dd));
    if (tuh_btgw_dev_info_get(daddr, &dd, &info->hub_addr, &info->hub_port, &info->num_itf)) {
        info->vid          = dd.idVendor;
        info->pid          = dd.idProduct;
        info->bcd_device   = dd.bcdDevice;
        info->dev_class    = dd.bDeviceClass;
        info->dev_subclass = dd.bDeviceSubClass;
        info->dev_proto    = dd.bDeviceProtocol;
        info->idx_mfr      = dd.iManufacturer;
        info->idx_prod     = dd.iProduct;
        info->idx_serial   = dd.iSerialNumber;
    } else {
        tuh_vid_pid_get(daddr, &info->vid, &info->pid);
    }

    if (s_c1_enum_daddr == daddr && s_c1_enum_cfg_len > 0) {
        info->cfg_desc_len = s_c1_enum_cfg_len;
        memcpy(info->cfg_desc, s_c1_enum_cfg, s_c1_enum_cfg_len);
        if (info->num_itf == 0 && s_c1_enum_cfg_len >= sizeof(tusb_desc_configuration_t)) {
            info->num_itf = s_c1_enum_cfg[4];
        }
        s_c1_enum_daddr = 0;
        s_c1_enum_cfg_len = 0;
    }

    __dmb();
    s_mount_busy[slot] = 1;
    pio_ev_t ev = {
        .kind         = EV_MOUNT,
        .daddr        = daddr,
        .timestamp_us = now_us_hw(),
        .mount_idx    = (uint8_t)slot,
    };
    if (!ev_push(&ev)) {
        s_mount_busy[slot] = 0;
    }
}

void tuh_umount_cb(uint8_t daddr) {
    if (s_c1_enum_daddr == daddr) {
        s_c1_enum_daddr = 0;
        s_c1_enum_cfg_len = 0;
    }
    pio_ev_t ev = {
        .kind         = EV_UMOUNT,
        .daddr        = daddr,
        .timestamp_us = now_us_hw(),
    };
    (void)ev_push(&ev);
}

static void c1_edpt_cb(tuh_xfer_t *xfer) {
    pio_ev_t ev = {
        .kind         = EV_XFER_DONE,
        .daddr        = xfer->daddr,
        .ep_addr      = xfer->ep_addr,
        .status       = map_result(xfer->result),
        .actual_len   = xfer->actual_len,
        .token        = xfer->user_data,
        .timestamp_us = now_us_hw(),
    };
    (void)ev_push(&ev);
}

static void c1_ctrl_cb(tuh_xfer_t *xfer) {
    pio_ev_t ev = {
        .kind         = EV_CTRL_DONE,
        .daddr        = xfer->daddr,
        .ep_addr      = 0,
        .status       = map_result(xfer->result),
        .actual_len   = xfer->actual_len,
        .token        = xfer->user_data,
        .timestamp_us = now_us_hw(),
    };
    (void)ev_push(&ev);
}

static void c1_reenum_schedule(uint8_t hub_addr, uint8_t hub_port) {
    uint64_t now = now_us_hw();
    int pick = -1;
    for (int i = 0; i < REENUM_SLOTS; i++) {
        if (s_c1_reenum[i].hub_addr == hub_addr && s_c1_reenum[i].hub_port == hub_port &&
            (s_c1_reenum[i].pending || s_c1_reenum[i].last_us != 0)) {
            pick = i;
            break;
        }
    }
    if (pick < 0) {
        for (int i = 0; i < REENUM_SLOTS; i++) {
            if (!s_c1_reenum[i].pending && (pick < 0 || s_c1_reenum[i].last_us < s_c1_reenum[pick].last_us)) {
                pick = i;
            }
        }
    }
    if (pick < 0) { return; }
    uint64_t due = now + REENUM_DELAY_US;
    if (s_c1_reenum[pick].last_us != 0 && s_c1_reenum[pick].hub_addr == hub_addr &&
        s_c1_reenum[pick].hub_port == hub_port &&
        s_c1_reenum[pick].last_us + REENUM_MIN_GAP_US > due) {
        due = s_c1_reenum[pick].last_us + REENUM_MIN_GAP_US;
    }
    s_c1_reenum[pick].hub_addr = hub_addr;
    s_c1_reenum[pick].hub_port = hub_port;
    s_c1_reenum[pick].due_us = due;
    s_c1_reenum[pick].deadline_us = due + REENUM_GIVEUP_US;
    s_c1_reenum[pick].pending = true;
}

static void c1_reenum_pump(void) {
    uint64_t now = now_us_hw();
    for (int i = 0; i < REENUM_SLOTS; i++) {
        if (!s_c1_reenum[i].pending || now < s_c1_reenum[i].due_us) { continue; }
        if (now >= s_c1_reenum[i].deadline_us) {
            s_c1_reenum[i].pending = false;
            continue;
        }
        bool started = false;
        if (tuh_btgw_usbh_enumerating()) {
            started = false;
        } else if (s_c1_reenum[i].hub_addr == 0) {
            hcd_event_device_attach(PIO_HOST_RHPORT, false);
            started = true;
        } else {
#if CFG_TUH_HUB
            started = tuh_btgw_hub_port_reenumerate(s_c1_reenum[i].hub_addr, s_c1_reenum[i].hub_port);
#endif
        }
        if (started) {
            s_c1_reenum[i].pending = false;
            s_c1_reenum[i].last_us = now;
            return;
        }
        s_c1_reenum[i].due_us = now + REENUM_RETRY_US;
    }
}

static void c1_vbus_hw_set(bool on) {
#if CONFIG_USBH_VBUS_PIN >= 0
    bool level = CONFIG_USBH_VBUS_ACTIVE_HIGH ? on : !on;
    gpio_put((uint)CONFIG_USBH_VBUS_PIN, level);
    s_vbus_on = on;
#else
    (void)on;
#endif
}

/* ---- Bare HW alarm SOF ISR (100% RAM-resident) ------------------------- */

static void __isr __not_in_flash_func(sof_alarm_isr)(void) {
    timer_hw->intr = 1u << PIO_SOF_ALARM;
    uint32_t now = timer_hw->timerawl;
    s_sof_target += PIO_SOF_PERIOD_US;
    if ((int32_t)(s_sof_target - now) < 50) {
        s_sof_target = now + PIO_SOF_PERIOD_US;
    }
    timer_hw->alarm[PIO_SOF_ALARM] = s_sof_target;
    if (s_sof_frames) {
        uint32_t gap = now - s_sof_last_us;
        if (gap > s_sof_max_gap_us) {
            s_sof_max_gap_us = gap;
        }
    }
    s_sof_last_us = now;
    s_sof_frames++;
    pio_usb_host_frame();
}

static void sof_timer_start(void) {
    hardware_alarm_claim(PIO_SOF_ALARM);
    uint irq = hardware_alarm_get_irq_num(PIO_SOF_ALARM);
    irq_set_exclusive_handler(irq, sof_alarm_isr);
    irq_set_priority(irq, PICO_HIGHEST_IRQ_PRIORITY);
    hw_set_bits(&timer_hw->inte, 1u << PIO_SOF_ALARM);
    s_sof_target = timer_hw->timerawl + PIO_SOF_PERIOD_US;
    timer_hw->alarm[PIO_SOF_ALARM] = s_sof_target;
    irq_set_enabled(irq, true);
}

/* ---- Core1 entry ------------------------------------------------------- */

static void c1_process_cmd(const pio_cmd_t *c) {
    switch (c->kind) {
        case CMD_OPEN_EP: {
            tusb_desc_endpoint_t ep;
            memcpy(&ep, c->bytes, sizeof(ep));
            (void)tuh_edpt_open(c->daddr, &ep);
            break;
        }
        case CMD_XFER_SUBMIT: {
            tuh_xfer_t xfer = {
                .daddr       = c->daddr,
                .ep_addr     = c->ep_addr,
                .buflen      = c->len,
                .buffer      = c->buf,
                .complete_cb = c1_edpt_cb,
                .user_data   = c->token,
            };
            if (!tuh_edpt_xfer(&xfer)) {
                pio_ev_t ev = {
                    .kind         = EV_XFER_DONE,
                    .daddr        = c->daddr,
                    .ep_addr      = c->ep_addr,
                    .status       = USBH_EIO,
                    .actual_len   = 0,
                    .token        = c->token,
                    .timestamp_us = now_us_hw(),
                };
                (void)ev_push(&ev);
            }
            break;
        }
        case CMD_CTRL_SUBMIT: {
            tusb_control_request_t req;
            memcpy(&req, c->bytes, sizeof(req));
            tuh_xfer_t xfer = {
                .daddr       = c->daddr,
                .ep_addr     = 0,
                .setup       = &req,
                .buffer      = c->buf,
                .complete_cb = c1_ctrl_cb,
                .user_data   = c->token,
            };
            if (!tuh_control_xfer(&xfer)) {
                pio_ev_t ev = {
                    .kind         = EV_CTRL_DONE,
                    .daddr        = c->daddr,
                    .ep_addr      = 0,
                    .status       = USBH_EBUSY,
                    .actual_len   = 0,
                    .token        = c->token,
                    .timestamp_us = now_us_hw(),
                };
                (void)ev_push(&ev);
            }
            break;
        }
        case CMD_ABORT_XFER: {
            (void)tuh_edpt_abort_xfer(c->daddr, c->ep_addr);
            pio_ev_t ev = {
                .kind         = EV_ABORT_DONE,
                .daddr        = c->daddr,
                .ep_addr      = c->ep_addr,
                .timestamp_us = now_us_hw(),
            };
            (void)ev_push(&ev);
            break;
        }
        case CMD_RESET_DEV: {
            uint8_t hub_addr = c->bytes[0];
            uint8_t hub_port = c->bytes[1];
            if (hub_addr != 0) {
                hcd_event_t ev = {
                    .rhport = PIO_HOST_RHPORT,
                    .event_id = HCD_EVENT_DEVICE_REMOVE,
                    .connection = { .hub_addr = hub_addr, .hub_port = hub_port },
                };
                hcd_event_handler(&ev, false);
            } else {
                hcd_event_device_remove(PIO_HOST_RHPORT, false);
            }
            c1_reenum_schedule(hub_addr, hub_port);
            break;
        }
        case CMD_VBUS_SET:
            c1_vbus_hw_set(c->aux != 0);
            break;
        default:
            break;
    }
}

static void core1_usbh_main(void) {
    /* Register our RAM-resident flash-safety park_isr on core1 first. */
    flash_safe_execute_core_init();

#if CONFIG_USBH_VBUS_PIN >= 0
    gpio_init((uint)CONFIG_USBH_VBUS_PIN);
    gpio_set_dir((uint)CONFIG_USBH_VBUS_PIN, GPIO_OUT);
    c1_vbus_hw_set(true);
    sleep_ms(50);
#else
    s_vbus_on = true;
#endif

    pio_usb_configuration_t pio_cfg = PIO_USB_DEFAULT_CONFIG;
    pio_cfg.pin_dp          = (uint8_t)CONFIG_USBH_PIO_DP_PIN;
    pio_cfg.pio_tx_num      = s_pio_block;
    pio_cfg.pio_rx_num      = s_pio_block;
    pio_cfg.sm_tx           = 0;
    pio_cfg.sm_rx           = 1;
    pio_cfg.sm_eop          = 2;
    pio_cfg.tx_ch           = s_dma_tx_ch;
    pio_cfg.skip_alarm_pool = true;
    tuh_configure(PIO_HOST_RHPORT, TUH_CFGID_RPI_PIO_USB_CONFIGURATION, &pio_cfg);

    tusb_rhport_init_t host_init = {
        .role  = TUSB_ROLE_HOST,
        .speed = TUSB_SPEED_FULL,
    };
    tuh_rhport_init(PIO_HOST_RHPORT, &host_init);
    sof_timer_start();

    __dmb();
    s_core1_ready = true;

    for (;;) {
        tuh_task();
        c1_reenum_pump();
        pio_cmd_t cmd;
        int budget = 8;
        while (budget-- > 0 && cmd_pop(&cmd)) {
            c1_process_cmd(&cmd);
        }
    }
}

/* ---- Core0 backend init & low-level hooks ------------------------------ */

bool usbh_backend_init(void) {
    uint8_t dp = (uint8_t)CONFIG_USBH_PIO_DP_PIN;
    uint8_t dm = (uint8_t)(dp + 1u);

#if CONFIG_IO_PINS
    if (!pins_reserve(dp, PIN_FN_GPIO, "usbh_pio") ||
        !pins_reserve(dm, PIN_FN_GPIO, "usbh_pio")) {
        printf("usbh_pio: DP/DM pins %u/%u already reserved\n", dp, dm);
        return false;
    }
#if CONFIG_USBH_VBUS_PIN >= 0
    if (!pins_reserve((uint8_t)CONFIG_USBH_VBUS_PIN, PIN_FN_GPIO, "usbh_pio")) {
        printf("usbh_pio: VBUS pin %d already reserved\n", CONFIG_USBH_VBUS_PIN);
        return false;
    }
#endif
#endif

    /* Reserve a dedicated PIO block in pio_res with PIO_LOAD_PROTECT:
     *   - RP2040: pio0 (leaves pio1 for CYW43's PIO_LOAD_TOP)
     *   - RP2350: PIO_LOAD_TOP picks pio1 when CYW43 holds pio2 (or pio2
     *             without CYW43), keeping pio0 free for 4-bit SDIO! */
    static const uint16_t nop32[32] = {
        0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042,
        0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042,
        0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042,
        0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042, 0xa042,
    };
    uint8_t pins[2] = { dp, dm };
#if PICO_RP2040
    uint32_t pio_flags = PIO_LOAD_PROTECT;
#else
    uint32_t pio_flags = PIO_LOAD_PROTECT | PIO_LOAD_TOP;
#endif
    int h = pio_res_load("usbh_pio", pins, 2, nop32, 32, pio_flags);
    if (h < 0) {
        printf("usbh_pio: pio_res_load failed (%s)\n", pio_res_last_error());
        return false;
    }
    int blk = pio_res_block(h);
    int sm  = pio_res_sm(h);
    s_pio_block = (uint8_t)blk;
    /* Unclaim the single SDK SM handle pio_res_load took so pio_usb_bus_init()
     * can claim SMs 0/1/2 and load its real programs on core1, while pio_res
     * permanently holds all 32 words of this block as PIO_LOAD_PROTECT. */
    pio_sm_unclaim(pio_get_instance((uint)blk), (uint)sm);

    int tx_ch = dma_claim_unused_channel(false);
    if (tx_ch < 0) {
        printf("usbh_pio: no free DMA channel\n");
        return false;
    }
    dma_channel_unclaim((uint)tx_ch);
    s_dma_tx_ch = (uint8_t)tx_ch;

    s_cmd_head = s_cmd_tail = 0;
    s_ev_head  = s_ev_tail  = 0;
    memset((void *)s_mount_busy, 0, sizeof(s_mount_busy));
    s_core1_ready = false;

    /* Launch core1 with a static .bss stack — NEVER touches SCRATCH_X! */
    multicore_launch_core1_with_stack(core1_usbh_main, s_core1_stack, sizeof(s_core1_stack));

    absolute_time_t until = make_timeout_time_ms(500);
    while (!s_core1_ready && !time_reached(until)) {
        tight_loop_contents();
    }
    s_wd_last_frames    = s_sof_frames;
    s_wd_last_change_ms = to_ms_since_boot(get_absolute_time());

    printf("usbh_pio: core1 up on pio%u dma%u dp=%u dm=%u vbus=%d sysclk=%d kHz\n",
           s_pio_block, s_dma_tx_ch, dp, dm, CONFIG_USBH_VBUS_PIN, CONFIG_USBH_PIO_SYSCLK_KHZ);
    return true;
}

uint64_t usbh_ll_now_us(void) {
    return now_us_hw();
}

bool usbh_ll_open_ep(uint8_t daddr, const uint8_t desc_ep[7]) {
    if (!desc_ep) { return false; }
    pio_cmd_t c;
    memset(&c, 0, sizeof(c));
    c.kind  = CMD_OPEN_EP;
    c.daddr = daddr;
    memcpy(c.bytes, desc_ep, 7);
    return cmd_push(&c);
}

bool usbh_ll_submit_xfer(uint8_t daddr, uint8_t ep_addr, uint8_t *buf, uint16_t len, uintptr_t token) {
    pio_cmd_t c;
    memset(&c, 0, sizeof(c));
    c.kind    = CMD_XFER_SUBMIT;
    c.daddr   = daddr;
    c.ep_addr = ep_addr;
    c.len     = len;
    c.buf     = buf;
    c.token   = token;
    return cmd_push(&c);
}

bool usbh_ll_submit_ctrl(uint8_t daddr, const uint8_t setup8[8], uint8_t *buf, uintptr_t token) {
    pio_cmd_t c;
    memset(&c, 0, sizeof(c));
    c.kind  = CMD_CTRL_SUBMIT;
    c.daddr = daddr;
    memcpy(c.bytes, setup8, 8);
    c.buf   = buf;
    c.token = token;
    return cmd_push(&c);
}

bool usbh_ll_abort_xfer(uint8_t daddr, uint8_t ep_addr) {
    pio_cmd_t c;
    memset(&c, 0, sizeof(c));
    c.kind    = CMD_ABORT_XFER;
    c.daddr   = daddr;
    c.ep_addr = ep_addr;
    return cmd_push(&c);
}

bool usbh_ll_reset_device(uint8_t daddr, uint8_t hub_addr, uint8_t hub_port) {
    pio_cmd_t c;
    memset(&c, 0, sizeof(c));
    c.kind     = CMD_RESET_DEV;
    c.daddr    = daddr;
    c.bytes[0] = hub_addr;
    c.bytes[1] = hub_port;
    return cmd_push(&c);
}

void usbh_ll_poll(void) {
    /* 1. Drain core1 -> core0 events into usbh_core on core0. */
    pio_ev_t ev;
    int budget = 16;
    while (budget-- > 0 && ev_pop(&ev)) {
        switch (ev.kind) {
            case EV_MOUNT:
                if (ev.mount_idx < MOUNT_POOL_SZ) {
                    usbh_core_on_mount(&s_mount_pool[ev.mount_idx]);
                    __dmb();
                    s_mount_busy[ev.mount_idx] = 0;
                }
                break;
            case EV_UMOUNT:
                usbh_core_on_umount(ev.daddr);
                break;
            case EV_XFER_DONE:
                usbh_core_on_xfer_done(ev.token, ev.daddr, ev.ep_addr,
                                       ev.status, ev.actual_len, ev.timestamp_us);
                break;
            case EV_CTRL_DONE:
                usbh_core_on_ctrl_done(ev.token, ev.daddr, ev.status,
                                       ev.actual_len, ev.timestamp_us);
                break;
            case EV_ABORT_DONE:
                usbh_core_on_abort_done(ev.daddr, ev.ep_addr);
                break;
            default:
                break;
        }
    }

    /* 2. Core0 4 s SOF-freeze watchdog (recovers a wedged core1 SOF ISR). */
    if (s_core1_ready) {
        uint32_t cur = s_sof_frames;
        uint32_t now_ms = to_ms_since_boot(get_absolute_time());
        if (cur != s_wd_last_frames) {
            s_wd_last_frames    = cur;
            s_wd_last_change_ms = now_ms;
        } else if ((uint32_t)(now_ms - s_wd_last_change_ms) >= PIO_SOF_FREEZE_MS) {
            printf("usbh_pio: SOF frozen for %u ms (frames=%lu) -- rebooting\n",
                   PIO_SOF_FREEZE_MS, (unsigned long)cur);
            watchdog_reboot(0, 0, 50);
            for (;;) { __asm volatile("wfi"); }
        }
    }
}

int usbh_ll_vbus_set(bool on) {
#if CONFIG_USBH_VBUS_PIN >= 0
    pio_cmd_t c;
    memset(&c, 0, sizeof(c));
    c.kind = CMD_VBUS_SET;
    c.aux  = on ? 1u : 0u;
    if (!cmd_push(&c)) { return -1; }
    s_vbus_on = on;
    return 0;
#else
    (void)on;
    return -1;
#endif
}

bool usbh_ll_vbus_get(void) {
    return s_vbus_on;
}

bool usbh_ll_vbus_has_ctrl(void) {
#if CONFIG_USBH_VBUS_PIN >= 0
    return true;
#else
    return false;
#endif
}

uint8_t usbh_ll_backend_id(void) {
    return USBH_BACKEND_PIO;
}

bool usbh_ll_dual_role(void) {
#if CONFIG_USB_DEVICE
    return true;
#else
    return false;
#endif
}

void usbh_backend_sof_stats(uint32_t *frames, uint32_t *max_gap_us) {
    if (frames) { *frames = s_sof_frames; }
    if (max_gap_us) { *max_gap_us = s_sof_max_gap_us; }
}

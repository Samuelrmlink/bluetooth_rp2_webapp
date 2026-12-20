/*
 * TinyUSB configuration: supports Device-only, Host-only (Native RP2),
 * and Dual-Role (Device on native rhport 0 + PIO-USB or MAX3421E Host on rhport 1).
 *
 * Uses explicit CFG_TUD_ENABLED and CFG_TUH_ENABLED rather than relying on
 * pico_stdio_usb, avoiding the SDK's Dual-Role conflict.
 */
#ifndef _TUSB_CONFIG_H_
#define _TUSB_CONFIG_H_

/* Build options come from Kconfig; this header is compiled inside a
 * third-party translation unit, so it needs them explicitly. */
#include "app_config.h"

#define CFG_TUSB_MCU            OPT_MCU_RP2040   /* RP2350 shares the controller */
#define CFG_TUSB_OS             OPT_OS_PICO

#if CONFIG_USB_DEVICE
#define CFG_TUD_ENABLED         1
#else
#define CFG_TUD_ENABLED         0
#endif

#if CONFIG_USBH
#define CFG_TUH_ENABLED         1
#else
#define CFG_TUH_ENABLED         0
#endif

#if CFG_TUD_ENABLED && !CFG_TUH_ENABLED
#define CFG_TUSB_RHPORT0_MODE   OPT_MODE_DEVICE
#elif !CFG_TUD_ENABLED && CFG_TUH_ENABLED && CONFIG_USBH_BACKEND_NATIVE
#define CFG_TUSB_RHPORT0_MODE   OPT_MODE_HOST
#elif CFG_TUD_ENABLED && CFG_TUH_ENABLED
#define CFG_TUSB_RHPORT0_MODE   OPT_MODE_DEVICE
#define CFG_TUSB_RHPORT1_MODE   OPT_MODE_HOST
#endif

#ifndef CFG_TUSB_MEM_ALIGN
#define CFG_TUSB_MEM_ALIGN      __attribute__((aligned(4)))
#endif

/* ---- USB Device configuration ------------------------------------------ */
#define CFG_TUD_ENDPOINT0_SIZE  64

#if CFG_TUD_ENABLED && CONFIG_NET_USB_NCM
#define CFG_TUD_NCM             1
/* One full Ethernet frame plus NCM framing. Undersizing this shows up as
 * mysteriously dropped large packets rather than an error. */
#if PICO_RP2040 || CONFIG_BOARD_PICO_W || CONFIG_BOARD_FEATHER_RP2040_USBH
#define CFG_TUD_NCM_IN_NTB_MAX_SIZE   2048
#define CFG_TUD_NCM_OUT_NTB_MAX_SIZE  2048
#define CFG_TUD_NCM_OUT_NTB_N         1
#define CFG_TUD_NCM_IN_NTB_N          2
#else
#define CFG_TUD_NCM_IN_NTB_MAX_SIZE   3200
#define CFG_TUD_NCM_OUT_NTB_MAX_SIZE  3200
#endif
#define CFG_TUD_NET_MTU               1514
#else
#define CFG_TUD_NCM             0
#endif

#if CFG_TUD_ENABLED && CONFIG_SERIAL_USB_CDC && CONFIG_USB_CDC_CONSOLE
#define CFG_TUD_CDC             2
#elif CFG_TUD_ENABLED && (CONFIG_SERIAL_USB_CDC || CONFIG_IO_CDC)
#define CFG_TUD_CDC             1
#else
#define CFG_TUD_CDC             0
#endif

#if CFG_TUD_CDC
#if PICO_RP2040 || CONFIG_BOARD_PICO_W || CONFIG_BOARD_FEATHER_RP2040_USBH
#define CFG_TUD_CDC_RX_BUFSIZE  512
#define CFG_TUD_CDC_TX_BUFSIZE  512
#else
#define CFG_TUD_CDC_RX_BUFSIZE  2048
#define CFG_TUD_CDC_TX_BUFSIZE  2048
#endif
#endif

#define CFG_TUD_MSC             0
#define CFG_TUD_HID             0
#define CFG_TUD_MIDI            0
#define CFG_TUD_VENDOR          0

/* ---- USB Host configuration -------------------------------------------- */
#if CFG_TUH_ENABLED

#if CONFIG_USBH_BACKEND_PIO
#define CFG_TUH_RPI_PIO_USB     1
#define CFG_TUH_MAX3421         0
#define BOARD_TUH_RHPORT        1
#elif CONFIG_USBH_BACKEND_MAX3421
#define CFG_TUH_RPI_PIO_USB     0
#define CFG_TUH_MAX3421         1
#if CONFIG_USB_DEVICE
#define BOARD_TUH_RHPORT        1
#else
#define BOARD_TUH_RHPORT        0
#endif
#define CFG_TUH_MAX3421_ENDPOINT_TOTAL  (8 + 4 * ((CONFIG_USBH_MAX_DEVICES) + 1))
#else
#define CFG_TUH_RPI_PIO_USB     0
#define CFG_TUH_MAX3421         0
#define BOARD_TUH_RHPORT        0
#endif

#define CFG_TUH_ENUMERATION_BUFSIZE 512
#define CFG_TUH_HUB                 CONFIG_USBH_MAX_HUBS
/* +1 spare slot so an over-limit device still enumerates and emits OVER_LIMIT. */
#define CFG_TUH_DEVICE_MAX          ((CONFIG_USBH_MAX_DEVICES) + 1)
#define CFG_TUH_API_EDPT_XFER       1

/* All non-hub classes are captured by src/usb/usbh_core.c's catch-all driver. */
#define CFG_TUH_HID                 0
#define CFG_TUH_CDC                 0
#define CFG_TUH_MSC                 0
#define CFG_TUH_VENDOR              0

#endif /* CFG_TUH_ENABLED */

#endif

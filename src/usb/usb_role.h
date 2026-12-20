#ifndef BTGW_USB_ROLE_H
#define BTGW_USB_ROLE_H

/*
 * Unified USB subsystem role & lifecycle manager.
 *
 * Separates Device role (rhport 0, safe to service inside cyw43_wait.c via
 * usb_device_poll()) from Host role (Native rhport 0, PIO-USB rhport 1, or
 * MAX3421E SPI rhport 1 — serviced ONLY from the main loop via usb_poll()).
 */
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    USB_ROLE_NONE = 0,
    USB_ROLE_DEVICE = 1,
    USB_ROLE_HOST = 2,
    USB_ROLE_DUAL = 3,
} usb_role_t;

typedef struct {
    uint8_t  backend;      /* 0=none, 1=native, 2=pio, 3=max3421 */
    uint8_t  max_devices;
    uint8_t  max_hubs;
    uint8_t  vbus_ctrl;
    uint8_t  vbus_on;
    uint8_t  dual_role;
    uint16_t flags;
} usb_host_info_t;

/* Early boot Device init (before LittleFS / radio so host sees D+ pull-up
 * immediately, including warm-reset 150 ms SE0 disconnect/reconnect). */
void usb_device_init(void);

/* Full USB subsystem init (initializes Device if not already started, and
 * brings up the configured USB Host backend + generic catch-all core). */
void usb_init(void);

/* Device-only poll (tud_task). Safe to call from cyw43_wait.c and boot wait. */
void usb_device_poll(void);

/* Main-loop poll: services Device + Host stack + async transfer/ctrl queues.
 * NEVER call from cyw43_wait.c (MAX3421E touches spibus). */
void usb_poll(void);

/* Query active USB role and host capabilities. */
usb_role_t usb_role_get(void);
void usb_host_info(usb_host_info_t *out);

/* Runtime role switch hook for future Native OTG support. Returns 0 if
 * already in requested role, -1 if switching is not supported. */
int usb_role_set(usb_role_t role);

#endif

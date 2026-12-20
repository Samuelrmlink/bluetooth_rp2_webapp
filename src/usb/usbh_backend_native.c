/*
 * Native RP2040/RP2350 USB Host backend (hcd_rp2040.c, rhport 0).
 * Host-only (mutually exclusive with simultaneous USB Device on rhport 0).
 */
#include "usb/usbh_backend.h"

#include <stdio.h>

#include "autoconf.h"
#include "hardware/gpio.h"
#include "pico/time.h"
#include "tusb.h"
#if CONFIG_IO_PINS
#include "io/pins.h"
#endif

static bool s_vbus_on;

static void vbus_hw_set(bool on) {
#if CONFIG_USBH_VBUS_PIN >= 0
    bool level = CONFIG_USBH_VBUS_ACTIVE_HIGH ? on : !on;
    gpio_put((uint)CONFIG_USBH_VBUS_PIN, level);
    s_vbus_on = on;
#else
    (void)on;
#endif
}

bool usbh_backend_init(void) {
#if CONFIG_USBH_VBUS_PIN >= 0
#if CONFIG_IO_PINS
    if (!pins_reserve((uint8_t)CONFIG_USBH_VBUS_PIN, PIN_FN_GPIO, "usbh_vbus")) {
        printf("usbh_native: VBUS pin %d already reserved\n", CONFIG_USBH_VBUS_PIN);
        return false;
    }
#endif
    gpio_init((uint)CONFIG_USBH_VBUS_PIN);
    gpio_set_dir((uint)CONFIG_USBH_VBUS_PIN, GPIO_OUT);
    vbus_hw_set(true);
    sleep_ms(50);
#else
    s_vbus_on = true;
#endif

    usbh_tusb_bridge_set_rhport(0);
    tusb_rhport_init_t host_init = {
        .role  = TUSB_ROLE_HOST,
        .speed = TUSB_SPEED_FULL,
    };
    if (!tuh_rhport_init(0, &host_init)) {
        printf("usbh_native: tuh_rhport_init(0) failed\n");
        return false;
    }
    printf("usbh_native: up on rhport 0 (max_dev=%d max_hub=%d vbus_pin=%d)\n",
           CONFIG_USBH_MAX_DEVICES, CONFIG_USBH_MAX_HUBS, CONFIG_USBH_VBUS_PIN);
    return true;
}

void usbh_ll_poll(void) {
    usbh_tusb_bridge_poll();
}

int usbh_ll_vbus_set(bool on) {
#if CONFIG_USBH_VBUS_PIN >= 0
    vbus_hw_set(on);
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
    return USBH_BACKEND_NATIVE;
}

bool usbh_ll_dual_role(void) {
    return false;
}

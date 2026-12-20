/*
 * MAX3421E SPI USB Host backend (TinyUSB hcd_max3421.c over src/io/spibus).
 *
 * Strictly uses spibus_* (zero direct SDK spi_* calls -> passes Tier-0 guard).
 * GPIO INT ISR only latches s_int_pending, masks the GPIO IRQ, and signals
 * spibus_want_isr() — SPI transfers and tuh_int_handler(rhport, false) run
 * strictly from main-loop cooperative context (never ISR, never cyw43_wait.c).
 */
#include "usb/usbh_backend.h"

#include <stdio.h>

#include "autoconf.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "pico/time.h"
#include "io/spibus.h"
#include "tusb.h"
#if CONFIG_IO_PINS
#include "io/pins.h"
#endif

#if CONFIG_USB_DEVICE
#define MAX3421_RHPORT 1u
#else
#define MAX3421_RHPORT 0u
#endif

static spibus_t *s_bus;
static spidev_t  s_dev;
static bool      s_inited;
static bool      s_vbus_on;
static volatile bool s_int_pending;
static volatile bool s_int_enabled;

static void max3421_gpio_irq(void) {
    uint pin = (uint)CONFIG_USBH_MAX3421_INT_PIN;
    uint32_t ev = gpio_get_irq_event_mask(pin);
    if (ev & (GPIO_IRQ_LEVEL_LOW | GPIO_IRQ_EDGE_FALL)) {
        gpio_set_irq_enabled(pin, GPIO_IRQ_LEVEL_LOW, false);
        gpio_acknowledge_irq(pin, ev);
        s_int_pending = true;
        spibus_want_isr(&s_dev);
    }
}

/* ---- TinyUSB MAX3421E HAL callbacks ------------------------------------ */

void tuh_max3421_int_api(uint8_t rhport, bool enabled) {
    (void)rhport;
    s_int_enabled = enabled;
    gpio_set_irq_enabled((uint)CONFIG_USBH_MAX3421_INT_PIN, GPIO_IRQ_LEVEL_LOW,
                         enabled && !s_int_pending);
}

void tuh_max3421_spi_cs_api(uint8_t rhport, bool active) {
    (void)rhport;
    if (!s_inited) { return; }
    if (active) {
        if (!spibus_holds(&s_dev)) {
            (void)spibus_claim_blocking(&s_dev, 50);
        }
        spibus_cs_set(&s_dev, true);
    } else {
        spibus_cs_set(&s_dev, false);
        spibus_release(&s_dev);
    }
}

bool tuh_max3421_spi_xfer_api(uint8_t rhport, uint8_t const *tx_buf,
                              uint8_t *rx_buf, size_t xfer_bytes) {
    (void)rhport;
    if (!s_inited || !spibus_holds(&s_dev)) { return false; }
    return spibus_xfer_blocking_raw(&s_dev, tx_buf, rx_buf, xfer_bytes);
}

/* ---- Backend lifecycle ------------------------------------------------- */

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
    s_bus = spibus_init(CONFIG_USBH_MAX3421_SPI_BUS,
                        CONFIG_USBH_MAX3421_SCK_PIN,
                        CONFIG_USBH_MAX3421_MOSI_PIN,
                        CONFIG_USBH_MAX3421_MISO_PIN,
                        "max3421");
    if (!s_bus) {
        printf("usbh_max3421: spibus_init(%d) failed\n", CONFIG_USBH_MAX3421_SPI_BUS);
        return false;
    }
    if (!spibus_dev_init(&s_dev, s_bus, CONFIG_USBH_MAX3421_CS_PIN,
                         (uint32_t)CONFIG_USBH_MAX3421_BAUD_HZ, 0, "max3421")) {
        printf("usbh_max3421: spibus_dev_init(cs=%d) failed\n", CONFIG_USBH_MAX3421_CS_PIN);
        spibus_deinit(s_bus);
        s_bus = NULL;
        return false;
    }

#if CONFIG_IO_PINS
    if (!pins_reserve((uint8_t)CONFIG_USBH_MAX3421_INT_PIN, PIN_FN_GPIO, "max3421")) {
        printf("usbh_max3421: INT pin %d reserved\n", CONFIG_USBH_MAX3421_INT_PIN);
        spibus_dev_deinit(&s_dev);
        spibus_deinit(s_bus);
        return false;
    }
#if CONFIG_USBH_MAX3421_RST_PIN >= 0
    if (!pins_reserve((uint8_t)CONFIG_USBH_MAX3421_RST_PIN, PIN_FN_GPIO, "max3421")) {
        printf("usbh_max3421: RST pin %d reserved\n", CONFIG_USBH_MAX3421_RST_PIN);
        pins_unreserve((uint8_t)CONFIG_USBH_MAX3421_INT_PIN, "max3421");
        spibus_dev_deinit(&s_dev);
        spibus_deinit(s_bus);
        return false;
    }
#endif
#if CONFIG_USBH_VBUS_PIN >= 0
    if (!pins_reserve((uint8_t)CONFIG_USBH_VBUS_PIN, PIN_FN_GPIO, "usbh_vbus")) {
        printf("usbh_max3421: VBUS pin %d reserved\n", CONFIG_USBH_VBUS_PIN);
        return false;
    }
#endif
#endif

#if CONFIG_USBH_VBUS_PIN >= 0
    gpio_init((uint)CONFIG_USBH_VBUS_PIN);
    gpio_set_dir((uint)CONFIG_USBH_VBUS_PIN, GPIO_OUT);
    vbus_hw_set(true);
#else
    s_vbus_on = true;
#endif

#if CONFIG_USBH_MAX3421_RST_PIN >= 0
    gpio_init((uint)CONFIG_USBH_MAX3421_RST_PIN);
    gpio_set_dir((uint)CONFIG_USBH_MAX3421_RST_PIN, GPIO_OUT);
    gpio_put((uint)CONFIG_USBH_MAX3421_RST_PIN, false);
    sleep_ms(10);
    gpio_put((uint)CONFIG_USBH_MAX3421_RST_PIN, true);
    sleep_ms(20);
#endif

    gpio_init((uint)CONFIG_USBH_MAX3421_INT_PIN);
    gpio_set_dir((uint)CONFIG_USBH_MAX3421_INT_PIN, GPIO_IN);
    gpio_pull_up((uint)CONFIG_USBH_MAX3421_INT_PIN);
    gpio_add_raw_irq_handler((uint)CONFIG_USBH_MAX3421_INT_PIN, max3421_gpio_irq);
    irq_set_enabled(IO_IRQ_BANK0, true);

    s_inited = true;
    usbh_tusb_bridge_set_rhport(MAX3421_RHPORT);

    tusb_rhport_init_t host_init = {
        .role  = TUSB_ROLE_HOST,
        .speed = TUSB_SPEED_FULL,
    };
    if (!tuh_rhport_init(MAX3421_RHPORT, &host_init)) {
        printf("usbh_max3421: tuh_rhport_init(%u) failed\n", MAX3421_RHPORT);
        return false;
    }

    printf("usbh_max3421: up on rhport %u (spi%d cs=%d int=%d rst=%d baud=%d)\n",
           MAX3421_RHPORT, CONFIG_USBH_MAX3421_SPI_BUS, CONFIG_USBH_MAX3421_CS_PIN,
           CONFIG_USBH_MAX3421_INT_PIN, CONFIG_USBH_MAX3421_RST_PIN,
           CONFIG_USBH_MAX3421_BAUD_HZ);
    return true;
}

void usbh_ll_poll(void) {
    if (!s_inited) { return; }
    if (s_int_pending || (s_int_enabled && !gpio_get((uint)CONFIG_USBH_MAX3421_INT_PIN))) {
        s_int_pending = false;
        tuh_int_handler(MAX3421_RHPORT, false);
        if (s_int_enabled) {
            gpio_set_irq_enabled((uint)CONFIG_USBH_MAX3421_INT_PIN, GPIO_IRQ_LEVEL_LOW, true);
        }
    }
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
    return USBH_BACKEND_MAX3421;
}

bool usbh_ll_dual_role(void) {
#if CONFIG_USB_DEVICE
    return true;
#else
    return false;
#endif
}

/*
 * MAX3421E SPI USB Host backend for ESP32-C5 / ESP32-C6.
 *
 * - Shares SPI2_HOST with W5500 through spibus + spibus_c5_xfer_raw() (CS held
 *   across multi-segment TinyUSB register/FIFO commands, internal DMA bounce).
 * - GPIO INT# ISR NEVER executes SPI or TinyUSB: it only latches s_int_pending,
 *   disables the level-low GPIO IRQ, and notifies the dedicated usbh task.
 * - usbh_task drains tuh_int_handler(0, false) + tuh_task_ext(0, false) and
 *   drives usbh_esp_core_tick_locked() (timeouts, EP0 queue, VBUS cycle, backoff).
 */
#include "sdkconfig.h"

#if CONFIG_BTGW_USBH_MAX3421

#include "usb/usbh_esp_core.h"

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "io/spibus.h"
#include "spibus_c5.h"
#include "tusb.h"

static const char *TAG = "usbh";

#define MAX3421_PINCTL_INTLEVEL (1u << 3)
#define USBH_TASK_STACK_BYTES   3584u
#define USBH_TASK_PRIO          5

static spibus_t *s_bus;
static spidev_t  s_max_dev;
static bool      s_present;
static bool      s_cs_held;
static volatile bool s_int_pending;
static volatile bool s_hcd_int_enabled;
static TaskHandle_t  s_usbh_task;

static bool     s_vbus_on = true;
static uint64_t s_vbus_restore_us;

/* ---- VBUS switch control -------------------------------------------------- */

bool usbh_esp_vbus_has_ctrl(void) {
#if CONFIG_BTGW_USBH_VBUS_PIN >= 0
    return true;
#else
    return false;
#endif
}

bool usbh_esp_vbus_is_on(void) {
    return s_vbus_on;
}

static void vbus_drive_hw(bool on) {
#if CONFIG_BTGW_USBH_VBUS_PIN >= 0
    int level =
#if CONFIG_BTGW_USBH_VBUS_ACTIVE_HIGH
        on ? 1 : 0;
#else
        on ? 0 : 1;
#endif
    gpio_set_level((gpio_num_t)CONFIG_BTGW_USBH_VBUS_PIN, level);
#else
    (void)on;
#endif
    s_vbus_on = on;
}

int usbh_esp_vbus_set(int on) {
#if CONFIG_BTGW_USBH_VBUS_PIN < 0
    (void)on;
    return PEX_ENOTSUP;
#else
    usbh_esp_lock();
    s_vbus_restore_us = 0;
    vbus_drive_hw(on != 0);
    usbh_esp_unlock();
    return PEX_USB_OK;
#endif
}

int usbh_esp_vbus_cycle(uint32_t off_ms) {
#if CONFIG_BTGW_USBH_VBUS_PIN < 0
    (void)off_ms;
    return PEX_ENOTSUP;
#else
    if (off_ms == 0u) { off_ms = 200u; }
    if (off_ms > 10000u) { off_ms = 10000u; }
    usbh_esp_lock();
    vbus_drive_hw(false);
    s_vbus_restore_us = (uint64_t)esp_timer_get_time() + (uint64_t)off_ms * 1000ULL;
    usbh_esp_unlock();
    usbh_esp_notify_task();
    return PEX_USB_OK;
#endif
}

/* Called from usbh_task under usbh_esp_lock(). */
static void vbus_tick_locked(void) {
    if (s_vbus_restore_us != 0u) {
        if ((uint64_t)esp_timer_get_time() >= s_vbus_restore_us) {
            s_vbus_restore_us = 0;
            vbus_drive_hw(true);
        }
    }
}

/* ---- TinyUSB MAX3421E SPI & INT hooks ------------------------------------- */

void tuh_max3421_spi_cs_api(uint8_t rhport, bool active) {
    (void)rhport;
    if (active) {
        if (spibus_claim_blocking(&s_max_dev, 50)) {
            s_cs_held = true;
            spibus_port_gpio_put(s_max_dev.cs, false);
        }
    } else {
        spibus_port_gpio_put(s_max_dev.cs, true);
        if (s_cs_held) {
            s_cs_held = false;
            spibus_release(&s_max_dev);
        }
    }
}

bool tuh_max3421_spi_xfer_api(uint8_t rhport, uint8_t const *tx_buf, uint8_t *rx_buf, size_t xfer_bytes) {
    (void)rhport;
    if (!s_cs_held) { return false; }
    return spibus_c5_xfer_raw(&s_max_dev, tx_buf, rx_buf, xfer_bytes);
}

void tuh_max3421_int_api(uint8_t rhport, bool enabled) {
    (void)rhport;
    s_hcd_int_enabled = enabled;
}

/* ---- GPIO INT# ISR (never touches SPI or TinyUSB!) ------------------------ */

static void IRAM_ATTR max3421_int_isr(void *arg) {
    (void)arg;
    s_int_pending = true;
    gpio_intr_disable((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_INT_PIN);
    if (s_usbh_task) {
        BaseType_t hpw = pdFALSE;
        vTaskNotifyGiveFromISR(s_usbh_task, &hpw);
        if (hpw) { portYIELD_FROM_ISR(); }
    }
}

void usbh_esp_notify_task(void) {
    if (s_usbh_task) {
        xTaskNotifyGive(s_usbh_task);
    }
}

static void usbh_task(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
        usbh_esp_lock();
        vbus_tick_locked();
        if (s_hcd_int_enabled) {
            for (int iter = 0; iter < 8; iter++) {
                if (!s_int_pending && gpio_get_level((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_INT_PIN) != 0) {
                    break;
                }
                s_int_pending = false;
                tuh_int_handler(0, false);
                tuh_task_ext(0, false);
            }
            gpio_intr_enable((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_INT_PIN);
        }
        tuh_task_ext(0, false);
        usbh_esp_core_tick_locked();
        usbh_esp_unlock();
    }
}

bool usbh_esp_present(void) {
    return s_present;
}

bool usbh_esp_init(void) {
    usbh_esp_core_init();

#if CONFIG_BTGW_USBH_VBUS_PIN >= 0
    gpio_reset_pin((gpio_num_t)CONFIG_BTGW_USBH_VBUS_PIN);
    gpio_set_direction((gpio_num_t)CONFIG_BTGW_USBH_VBUS_PIN, GPIO_MODE_OUTPUT);
    vbus_drive_hw(true);
#else
    s_vbus_on = true;
#endif

#if CONFIG_BTGW_USBH_MAX3421_RST_PIN >= 0
    gpio_reset_pin((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_RST_PIN);
    gpio_set_direction((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_RST_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_RST_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_RST_PIN, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
#endif

    s_bus = spibus_init(SPI2_HOST, CONFIG_ETH_W5500_SCK,
                        CONFIG_ETH_W5500_MOSI, CONFIG_ETH_W5500_MISO, "max3421");
    if (!s_bus) {
        ESP_LOGE(TAG, "SPI%d unavailable for MAX3421E", (int)SPI2_HOST);
        return false;
    }

    if (!spibus_dev_init(&s_max_dev, s_bus, CONFIG_BTGW_USBH_MAX3421_CS_PIN,
                         (uint32_t)CONFIG_BTGW_USBH_MAX3421_BAUD_HZ, 0, "max3421")) {
        ESP_LOGE(TAG, "MAX3421E CS GPIO%d init failed", CONFIG_BTGW_USBH_MAX3421_CS_PIN);
        spibus_deinit(s_bus);
        s_bus = NULL;
        return false;
    }

    /* Configure active-low level interrupt so no IRQ edge can ever be lost. */
    tuh_configure_param_t cfg = {
        .max3421 = {
            .max_nak = 1,
            .cpuctl  = 0,
            .pinctl  = MAX3421_PINCTL_INTLEVEL,
        }
    };
    (void)tuh_configure(0, TUH_CFGID_MAX3421, &cfg);

    const tusb_rhport_init_t rh_init = {
        .role  = TUSB_ROLE_HOST,
        .speed = TUSB_SPEED_FULL,
    };
    if (!tuh_rhport_init(0, &rh_init)) {
        ESP_LOGW(TAG, "MAX3421E not present on SPI%d CS=%d (released)",
                 (int)SPI2_HOST, CONFIG_BTGW_USBH_MAX3421_CS_PIN);
        spibus_dev_deinit(&s_max_dev);
        spibus_deinit(s_bus);
        s_bus = NULL;
        s_present = false;
        return false;
    }

    gpio_config_t icfg = {
        .pin_bit_mask = 1ULL << CONFIG_BTGW_USBH_MAX3421_INT_PIN,
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_LOW_LEVEL,
    };
    gpio_config(&icfg);
    esp_err_t ie = gpio_install_isr_service(0);
    if (ie != ESP_OK && ie != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "gpio_install_isr_service failed (%s)", esp_err_to_name(ie));
    }
    gpio_intr_disable((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_INT_PIN);
    gpio_isr_handler_add((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_INT_PIN, max3421_int_isr, NULL);

    s_present = true;
    if (xTaskCreate(usbh_task, "usbh", USBH_TASK_STACK_BYTES, NULL, USBH_TASK_PRIO, &s_usbh_task) != pdPASS) {
        ESP_LOGE(TAG, "failed to create usbh task");
        gpio_isr_handler_remove((gpio_num_t)CONFIG_BTGW_USBH_MAX3421_INT_PIN);
        tuh_deinit(0);
        spibus_dev_deinit(&s_max_dev);
        spibus_deinit(s_bus);
        s_bus = NULL;
        s_present = false;
        return false;
    }

    s_int_pending = true;
    xTaskNotifyGive(s_usbh_task);

    ESP_LOGI(TAG, "MAX3421E USB Host up (SPI%d CS=%d INT=%d %d MHz, max_dev=%d hubs=%d)",
             (int)SPI2_HOST, CONFIG_BTGW_USBH_MAX3421_CS_PIN,
             CONFIG_BTGW_USBH_MAX3421_INT_PIN,
             CONFIG_BTGW_USBH_MAX3421_BAUD_HZ / 1000000,
             CONFIG_BTGW_USBH_MAX_DEVICES, CONFIG_BTGW_USBH_MAX_HUBS);
    return true;
}

#endif /* CONFIG_BTGW_USBH_MAX3421 */

/*
 * BTstack HCI H4 Transport over ESP32-C6 SPI1 Co-Processor (ESP_C6_CH_BLE_HCI).
 *
 * Replaces pico_btstack_cyw43 when CONFIG_RADIO_ESP_C6 is enabled:
 *   - Initializes btstack_memory, btstack_run_loop_embedded, hci_init(), and
 *     btstack_tlv_flash_bank (backed by pico_flash_bank_instance()).
 *   - Provides BTstack's embedded HAL glue (hal_time_ms, hal_cpu_*).
 *     hal_cpu_enable_irqs_and_sleep() does NOT wfi because the main loop
 *     cooperatively pumps USB, lwIP, SPI, and BTstack together.
 *   - Bridges HCI H4 packets (0x01 CMD, 0x02 ACL, 0x04 EVT) over esp_c6_spi.
 *   - Tracks HCI_Reset Command Complete (opcode 0x0C03, status 0x00) to report
 *     hci_ok = true in c6.health (used by esp_flasher.pex confirmation/rollback).
 */
#include "autoconf.h"

#if CONFIG_BT_LE && CONFIG_RADIO_ESP_C6

#include <stdio.h>
#include <string.h>

#include "hardware/sync.h"
#include "pico/btstack_flash_bank.h"
#include "pico/stdlib.h"
#include "pico/time.h"

#include "ble/le_device_db_tlv.h"
#include "btstack.h"
#include "btstack_memory.h"
#include "btstack_run_loop_embedded.h"
#include "btstack_tlv.h"
#include "btstack_tlv_flash_bank.h"
#include "hal_cpu.h"
#include "hal_time_ms.h"
#include "hci.h"
#include "hci_transport.h"

#include "net/esp_c6_spi.h"

/* --- BTstack embedded HAL glue ------------------------------------------- */

static uint32_t s_irq_mask;
static uint8_t  s_irq_depth;

uint32_t hal_time_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

void hal_cpu_disable_irqs(void) {
    if (s_irq_depth == 0) {
        s_irq_mask = save_and_disable_interrupts();
    }
    s_irq_depth++;
}

void hal_cpu_enable_irqs(void) {
    if (s_irq_depth == 0) { return; }
    s_irq_depth--;
    if (s_irq_depth == 0) {
        restore_interrupts(s_irq_mask);
    }
}

void hal_cpu_enable_irqs_and_sleep(void) {
    /* Cooperative bare-metal loop: never wfi here or USB/SPI/lwIP stall. */
    hal_cpu_enable_irqs();
}

/* --- HCI H4 transport over ESP32-C6 SPI1 --------------------------------- */

#define ESP_HCI_PRE_ALIGNED (((HCI_INCOMING_PRE_BUFFER_SIZE) + 3u) & ~3u)
#define ESP_HCI_RX_BUF_SZ   (ESP_HCI_PRE_ALIGNED + HCI_INCOMING_PACKET_BUFFER_SIZE + 8u)
#define ESP_HCI_TX_MAX      320u

static void (*s_pkt_handler)(uint8_t packet_type, uint8_t *packet, uint16_t size);
static uint8_t s_rx_buf[ESP_HCI_RX_BUF_SZ] __attribute__((aligned(4)));
static uint8_t s_tx_buf[ESP_HCI_TX_MAX];

#define ESP_HCI_CMD_TIMEOUT_MS    6000u
#define ESP_HCI_RESET_SETTLE_MS   150u
#define ESP_HCI_HALT_TIMEOUT_MS   2000u
#define ESP_HCI_RESET_COOLDOWN_MS 15000u

static bool     s_inited;
static bool     s_opened;
static bool     s_tx_wait;
static bool     s_reinit_pending;
static uint32_t s_reinit_after_ms;
static uint32_t s_halt_start_ms;
static uint32_t s_last_epoch;

/* HCI command watchdog: detects lost Command Complete/Status across the SPI
 * bridge so BTstack's num_cmd_packets can never remain wedged at 0. */
static bool     s_cmd_pending;
static uint16_t s_cmd_opcode;
static uint32_t s_cmd_sent_ms;
static uint32_t s_last_reset_ms;
static uint32_t s_hci_resets;

static btstack_tlv_flash_bank_t s_tlv_ctx;

static void esp_hci_init(const void *transport_config) {
    (void)transport_config;
}

static int esp_hci_open(void) {
    s_opened = true;
    s_tx_wait = false;
    s_cmd_pending = false;
    return 0;
}

static int esp_hci_close(void) {
    s_opened = false;
    s_tx_wait = false;
    s_cmd_pending = false;
    return 0;
}

static void esp_hci_register_packet_handler(void (*handler)(uint8_t packet_type, uint8_t *packet, uint16_t size)) {
    s_pkt_handler = handler;
}

static int esp_hci_can_send_packet_now(uint8_t packet_type) {
    (void)packet_type;
    if (esp_c6_spi_ble_can_send()) {
        return 1;
    }
    s_tx_wait = true;
    return 0;
}

static int esp_hci_send_packet(uint8_t packet_type, uint8_t *packet, int size) {
    if (!packet || size < 0 || (uint32_t)size + 1u > sizeof s_tx_buf) {
        return -1;
    }
    s_tx_buf[0] = packet_type;
    if (size > 0) {
        memcpy(s_tx_buf + 1, packet, (size_t)size);
    }
    if (!esp_c6_spi_send_ble(s_tx_buf, (uint16_t)(size + 1))) {
        s_tx_wait = true;
        return -1;
    }
    if (packet_type == HCI_COMMAND_DATA_PACKET && size >= 2) {
        s_cmd_pending = true;
        s_cmd_opcode  = (uint16_t)((uint16_t)packet[0] | ((uint16_t)packet[1] << 8));
        s_cmd_sent_ms = hal_time_ms();
    }
    return 0;
}

static const hci_transport_t s_hci_transport_esp = {
    .name                    = "ESP_C6_SPI_H4",
    .init                    = esp_hci_init,
    .open                    = esp_hci_open,
    .close                   = esp_hci_close,
    .register_packet_handler = esp_hci_register_packet_handler,
    .can_send_packet_now     = esp_hci_can_send_packet_now,
    .send_packet             = esp_hci_send_packet,
    .set_baudrate            = NULL,
    .reset_link              = NULL,
    .set_sco_config          = NULL,
};

static void on_ble_tx_done(void) {
    if (!s_opened || !s_pkt_handler) { return; }
    s_tx_wait = false;
    static uint8_t evt_sent[2] = { HCI_EVENT_TRANSPORT_PACKET_SENT, 0 };
    s_pkt_handler(HCI_EVENT_PACKET, evt_sent, sizeof evt_sent);
}

static void on_ble_rx(const uint8_t *hci, uint16_t len) {
    if (!hci || len < 2u) { return; }

    uint8_t pkt_type = hci[0];
    uint16_t payload_len = (uint16_t)(len - 1u);

    /* Clear HCI command watchdog on Command Complete (0x0E) or Command Status (0x0F). */
    if (pkt_type == HCI_EVENT_PACKET && payload_len >= 4u &&
        (hci[1] == HCI_EVENT_COMMAND_COMPLETE || hci[1] == HCI_EVENT_COMMAND_STATUS)) {
        s_cmd_pending = false;
    }

    /* Track HCI_Reset Command Complete (opcode 0x0C03, status 0x00) for c6.health. */
    if (pkt_type == HCI_EVENT_PACKET && payload_len >= 6u &&
        hci[1] == HCI_EVENT_COMMAND_COMPLETE &&
        hci[4] == 0x03u && hci[5] == 0x0Cu && hci[6] == 0x00u) {
        if (!esp_c6_spi_hci_ok()) {
            esp_c6_spi_set_hci_ok(true);
            printf("bt: ESP32-C6 HCI_Reset complete (hci_ok=true)\n");
        }
    }

    if (!s_opened || !s_pkt_handler) { return; }
    if (payload_len > HCI_INCOMING_PACKET_BUFFER_SIZE) {
        printf("bt: dropping oversized HCI pkt type=0x%02x len=%u\n", pkt_type, (unsigned)payload_len);
        return;
    }

    uint8_t *dst = &s_rx_buf[ESP_HCI_PRE_ALIGNED];
    memcpy(dst, hci + 1, payload_len);
    s_pkt_handler(pkt_type, dst, payload_len);
}

/* --- Public lifecycle (called from main.c) ------------------------------- */

bool bt_transport_esp_init(void) {
    if (s_inited) { return true; }

    btstack_memory_init();
    btstack_run_loop_init(btstack_run_loop_embedded_get_instance());

    hci_init(&s_hci_transport_esp, NULL);

    /* Persistent BLE bond storage in RP2350 flash tail via pico_btstack_flash_bank. */
    const hal_flash_bank_t *fb = pico_flash_bank_instance();
    const btstack_tlv_t *tlv = btstack_tlv_flash_bank_init_instance(&s_tlv_ctx, fb, NULL);
    btstack_tlv_set_instance(tlv, &s_tlv_ctx);
    le_device_db_tlv_configure(tlv, &s_tlv_ctx);

    esp_c6_spi_set_ble_cbs(on_ble_rx, on_ble_tx_done);

    s_last_epoch = esp_c6_spi_epoch();
    s_inited = true;
    printf("bt: ESP32-C6 HCI H4 transport initialized (flash-bank TLV)\n");
    return true;
}

bool bt_transport_esp_request_reset(void) {
    if (!s_inited || !esp_c6_spi_ready()) {
        return false;
    }
    static const char cmd[] = "{\"op\":\"ble.reset\"}";
    (void)esp_c6_spi_send_ctrl(cmd, (uint16_t)(sizeof(cmd) - 1u));
    esp_c6_spi_set_hci_ok(false);
    s_cmd_pending = false;
    s_last_reset_ms = hal_time_ms();
    s_hci_resets++;
    s_reinit_after_ms = s_last_reset_ms + ESP_HCI_RESET_SETTLE_MS;
    s_halt_start_ms = s_last_reset_ms;
    if (s_opened || hci_get_state() != HCI_STATE_OFF) {
        hci_power_control(HCI_POWER_OFF);
    }
    s_reinit_pending = true;
    printf("bt: BLE-only HCI reset requested (reset #%lu, Wi-Fi preserved)\n",
           (unsigned long)s_hci_resets);
    return true;
}

void bt_transport_esp_poll(void) {
    if (!s_inited) { return; }

    /* Handle post-quiesce C6 reboot: once C6 completes a new hello handshake
     * (epoch advanced while BTstack was already open), cycle HCI power so
     * BTstack cleanly re-issues HCI_Reset and restores hci_ok=true. */
    if (esp_c6_spi_ready()) {
        uint32_t now = hal_time_ms();
        uint32_t ep = esp_c6_spi_epoch();
        if (ep != s_last_epoch) {
            uint32_t prev = s_last_epoch;
            s_last_epoch = ep;
            if (prev > 0 && s_opened) {
                printf("bt: C6 re-handshaked (epoch %lu), restarting HCI\n", (unsigned long)ep);
                s_cmd_pending = false;
                hci_power_control(HCI_POWER_OFF);
                s_reinit_pending = true;
                s_reinit_after_ms = now;
                s_halt_start_ms = now;
            }
        }
        if (s_cmd_pending && s_opened && !s_reinit_pending &&
            (uint32_t)(now - s_cmd_sent_ms) >= ESP_HCI_CMD_TIMEOUT_MS &&
            (s_last_reset_ms == 0 || (uint32_t)(now - s_last_reset_ms) >= ESP_HCI_RESET_COOLDOWN_MS)) {
            printf("bt: HCI cmd 0x%04x timed out (%lu ms, no C6 response) -- resetting BLE HCI\n",
                   (unsigned)s_cmd_opcode, (unsigned long)(now - s_cmd_sent_ms));
            (void)bt_transport_esp_request_reset();
        }
        if (s_reinit_pending && hci_get_state() != HCI_STATE_OFF &&
            (uint32_t)(now - s_halt_start_ms) >= ESP_HCI_HALT_TIMEOUT_MS) {
            /* If an HCI command was in flight when C6 quiesced, BTstack's
             * num_cmd_packets can be 0, wedging HCI_STATE_HALTING forever.
             * Inject a synthetic Command Complete (HCI_Reset) to restore
             * command credit so halting finishes and HCI_POWER_ON runs. */
            s_halt_start_ms = now;
            if (s_pkt_handler) {
                printf("bt: HCI_STATE_HALTING stalled -- restoring command credit\n");
                static uint8_t cc_reset[6] = {
                    HCI_EVENT_COMMAND_COMPLETE, 0x04u, 0x01u, 0x03u, 0x0Cu, 0x00u
                };
                uint8_t *dst = &s_rx_buf[ESP_HCI_PRE_ALIGNED];
                memcpy(dst, cc_reset, sizeof cc_reset);
                s_pkt_handler(HCI_EVENT_PACKET, dst, sizeof cc_reset);
            }
        }
        if (s_reinit_pending && hci_get_state() == HCI_STATE_OFF &&
            (int32_t)(now - s_reinit_after_ms) >= 0) {
            s_reinit_pending = false;
            hci_power_control(HCI_POWER_ON);
        }
        if (s_tx_wait && s_opened && s_pkt_handler && esp_c6_spi_ble_can_send()) {
            on_ble_tx_done();
        }
    }

    btstack_run_loop_embedded_execute_once();
}

#endif /* CONFIG_BT_LE && CONFIG_RADIO_ESP_C6 */

/*
 * RP2350B-side ESP32-C6 SPI1 RF Co-Processor Host Driver.
 *
 * Built strictly on src/io/spibus.{h,c} (zero direct spi_* SDK calls) so it
 * shares DMA_IRQ_1 cleanly and passes the Tier-0 SPI bus guard.
 *
 * Wire framing (include/esp_c6_proto.h):
 *   - Fixed 1600-byte full-duplex SPI1 DMA transaction (mode 0, 20 MHz).
 *   - 16-byte esp_c6_hdr_t + up to 1584 bytes payload in both directions.
 *   - BUSY (GPIO 3, in): HIGH = C6 slave DMA armed and ready.
 *   - IRQ  (GPIO 23, in): HIGH = C6 has queued RX frames; boot-strap pin on
 *     C6 reset (kept HIGH during reset so C6 boots normal flash firmware).
 *   - RESET (GPIO 22, out): active-low reset pulse.
 *
 * Exposes WebSocket/PEX ops:
 *   - c6.quiesce {"hold":true|false}: suspends SPI polling & releases RESET/IRQ
 *     from pins_reserve so esp_flasher.pex can flash the C6, then reclaims and
 *     re-handshakes on hold:false.
 *   - c6.health {}: returns compact health JSON for esp_flasher.pex confirmation
 *     / automatic rollback.
 */
#include "net/esp_c6_spi.h"

#include "autoconf.h"

#if CONFIG_RADIO_ESP_C6

#include <stdio.h>
#include <string.h>

#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "pico/stdlib.h"
#include "pico/time.h"

#include "api/api.h"
#include "api/ops.h"
#include "config/config.h"
#include "io/spibus.h"
#include "net/wifi.h"
#include "ota/crc32.h"
#if CONFIG_IO_PINS
#include "io/pins.h"
#endif

#define C6_PIN_OWNER           "esp_c6"
#define C6_HI_Q_DEPTH          8u
#define C6_HI_BLE_RESERVE      3u
#define C6_HI_PAYLOAD_MAX      320u
#define C6_HELLO_RETRY_MS      500u
#define C6_KEEPALIVE_MS        2000u
#define C6_BAD_BACKOFF_MS      250u
#define C6_QUIESCE_TIMEOUT_MS  180000u
#define C6_RESUME_RESET_MS     8000u
#define C6_RESUME_MAX_RESETS   3u
#define C6_MAX_ROUNDS          4

typedef struct {
    uint8_t  channel;
    uint16_t len;
    uint8_t  data[C6_HI_PAYLOAD_MAX];
} hi_tx_slot_t;

static spibus_t *s_bus;
static spidev_t  s_dev;

static bool     s_inited;
static bool     s_quiesced;
static void    *s_quiesce_owner;
static uint32_t s_quiesce_since_ms;
static uint32_t s_resume_since_ms;
static uint8_t  s_resume_resets;
static bool     s_pins_held;
static bool     s_in_flight;
static bool     s_last_more;
static bool     s_hello_ok;
static bool     s_hci_ok;

static uint16_t s_tx_seq;
static uint16_t s_flags;
static uint8_t  s_tx_in_flight_ch;

static uint32_t s_ready_since_ms;
static uint32_t s_epoch;
static uint32_t s_last_rx_ms;
static uint32_t s_last_hello_tx_ms;
static uint32_t s_last_poll_ms;
static uint32_t s_bad_magic_consec;

static char     s_fw[28]  = "";
static char     s_ver[20] = "";
static uint8_t  s_sta_mac[6];
static uint8_t  s_ap_mac[6];
static uint8_t  s_bt_mac[6];
static bool     s_have_macs;

static uint32_t s_tx_frames;
static uint32_t s_rx_frames;
static uint32_t s_crc_err;
static uint32_t s_bad_magic;
static uint32_t s_spi_err;

/* Single 1600 B full-duplex TX/RX DMA slot (3.2 KB total). */
static uint8_t s_tx_frame[ESP_C6_SPI_FRAME_BYTES] __attribute__((aligned(4)));
static uint8_t s_rx_frame[ESP_C6_SPI_FRAME_BYTES] __attribute__((aligned(4)));

/* High-priority ring buffer for CTRL JSON and BLE HCI H4 packets. */
static hi_tx_slot_t s_hi_q[C6_HI_Q_DEPTH];
static uint8_t      s_hi_head;
static uint8_t      s_hi_count;

/* Registered subsystem callbacks. */
static esp_c6_ctrl_cb_t        s_ctrl_cb;
static esp_c6_wifi_rx_cb_t     s_wifi_rx_cb;
static esp_c6_wifi_tx_pop_cb_t s_wifi_tx_pop_cb;
static esp_c6_ble_rx_cb_t      s_ble_rx_cb;
static esp_c6_ble_tx_done_cb_t s_ble_tx_done_cb;
static esp_c6_link_cb_t        s_link_cb;

static uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

static bool parse_mac_str(const char *s, uint8_t out[6]) {
    if (!s || strlen(s) < 17) { return false; }
    unsigned b[6];
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x",
               &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) { out[i] = (uint8_t)b[i]; }
    return true;
}

static bool hi_enqueue(uint8_t channel, const void *data, uint16_t len) {
    if (!s_inited || s_quiesced) { return false; }
    if (!data || len == 0 || len > C6_HI_PAYLOAD_MAX) { return false; }
    uint8_t limit = (channel == ESP_C6_CH_BLE_HCI)
                        ? (uint8_t)C6_HI_Q_DEPTH
                        : (uint8_t)(C6_HI_Q_DEPTH - C6_HI_BLE_RESERVE);
    if (s_hi_count >= limit) { return false; }
    uint8_t idx = (uint8_t)((s_hi_head + s_hi_count) % C6_HI_Q_DEPTH);
    s_hi_q[idx].channel = channel;
    s_hi_q[idx].len     = len;
    memcpy(s_hi_q[idx].data, data, len);
    s_hi_count++;
    return true;
}

static void hi_clear(void) {
    s_hi_head  = 0;
    s_hi_count = 0;
}

static bool claim_ctrl_pins(void) {
#if CONFIG_IO_PINS
    if (!pins_reserve((uint8_t)CONFIG_RADIO_ESP_C6_RESET, PIN_FN_GPIO, C6_PIN_OWNER)) {
        printf("c6: failed to reserve RESET GP%d\n", CONFIG_RADIO_ESP_C6_RESET);
        return false;
    }
    if (!pins_reserve((uint8_t)CONFIG_RADIO_ESP_C6_IRQ, PIN_FN_GPIO, C6_PIN_OWNER)) {
        pins_unreserve((uint8_t)CONFIG_RADIO_ESP_C6_RESET, C6_PIN_OWNER);
        printf("c6: failed to reserve IRQ GP%d\n", CONFIG_RADIO_ESP_C6_IRQ);
        return false;
    }
#endif
    s_pins_held = true;
    return true;
}

static void release_ctrl_pins(void) {
    /* Put RESET and IRQ/BOOT in Hi-Z input so esp_flasher.pex can drive them
     * cleanly without contention (board pull-up keeps RESET high until driven). */
    gpio_set_dir((uint)CONFIG_RADIO_ESP_C6_RESET, GPIO_IN);
    gpio_disable_pulls((uint)CONFIG_RADIO_ESP_C6_RESET);
    gpio_set_dir((uint)CONFIG_RADIO_ESP_C6_IRQ, GPIO_IN);
    gpio_disable_pulls((uint)CONFIG_RADIO_ESP_C6_IRQ);
#if CONFIG_IO_PINS
    pins_unreserve((uint8_t)CONFIG_RADIO_ESP_C6_RESET, C6_PIN_OWNER);
    pins_unreserve((uint8_t)CONFIG_RADIO_ESP_C6_IRQ, C6_PIN_OWNER);
#endif
    s_pins_held = false;
}

static void configure_ctrl_gpios(bool do_reset) {
    /* BUSY: input, no pull (C6 drives push-pull HIGH when DMA armed). */
    gpio_init((uint)CONFIG_RADIO_ESP_C6_BUSY);
    gpio_set_dir((uint)CONFIG_RADIO_ESP_C6_BUSY, GPIO_IN);
    gpio_disable_pulls((uint)CONFIG_RADIO_ESP_C6_BUSY);

    /* IRQ/BOOT: keep HIGH (pull-up) across reset so C6 boots normal flash app. */
    gpio_init((uint)CONFIG_RADIO_ESP_C6_IRQ);
    gpio_set_dir((uint)CONFIG_RADIO_ESP_C6_IRQ, GPIO_IN);
    gpio_pull_up((uint)CONFIG_RADIO_ESP_C6_IRQ);

    /* RESET: active-low output. */
    gpio_init((uint)CONFIG_RADIO_ESP_C6_RESET);
    gpio_put((uint)CONFIG_RADIO_ESP_C6_RESET, 1);
    gpio_set_dir((uint)CONFIG_RADIO_ESP_C6_RESET, GPIO_OUT);

    if (do_reset) {
        watchdog_update();
        gpio_put((uint)CONFIG_RADIO_ESP_C6_RESET, 0);
        busy_wait_ms(20);
        gpio_put((uint)CONFIG_RADIO_ESP_C6_RESET, 1);
        busy_wait_ms(30);
        watchdog_update();
    }

    /* After reset strap sampling, let C6's push-pull driver own IRQ cleanly. */
    gpio_disable_pulls((uint)CONFIG_RADIO_ESP_C6_IRQ);
}

static void handle_ctrl_rx(const uint8_t *payload, uint16_t len) {
    static char json[ESP_C6_MAX_PAYLOAD + 1u];
    uint16_t n = len > ESP_C6_MAX_PAYLOAD ? ESP_C6_MAX_PAYLOAD : len;
    memcpy(json, payload, n);
    json[n] = '\0';

    char op[32] = "";
    if (api_json_str(json, "op", op, sizeof op) &&
        (strcmp(op, "hello") == 0 || strcmp(op, "ping") == 0)) {
        bool ok = false;
        if (api_json_bool(json, "ok", &ok) && ok) {
            bool was_ready = s_hello_ok;
            (void)api_json_str(json, "fw", s_fw, sizeof s_fw);
            (void)api_json_str(json, "ver", s_ver, sizeof s_ver);
            char mac_s[24];
            if (api_json_str(json, "sta_mac", mac_s, sizeof mac_s) && parse_mac_str(mac_s, s_sta_mac)) {
                s_have_macs = true;
            }
            if (api_json_str(json, "ap_mac", mac_s, sizeof mac_s)) {
                (void)parse_mac_str(mac_s, s_ap_mac);
            }
            if (api_json_str(json, "bt_mac", mac_s, sizeof mac_s)) {
                (void)parse_mac_str(mac_s, s_bt_mac);
            }
            bool flag_b = false;
            if (api_json_bool(json, "wifi_up", &flag_b)) {
                if (flag_b) { s_flags |= ESP_C6_FLAG_WIFI_UP; }
                else        { s_flags &= (uint16_t)~ESP_C6_FLAG_WIFI_UP; }
            }
            if (api_json_bool(json, "ap_up", &flag_b)) {
                if (flag_b) { s_flags |= ESP_C6_FLAG_AP_UP; }
                else        { s_flags &= (uint16_t)~ESP_C6_FLAG_AP_UP; }
            }
            if (api_json_bool(json, "ble_up", &flag_b)) {
                if (flag_b) { s_flags |= ESP_C6_FLAG_BLE_UP; }
                else        { s_flags &= (uint16_t)~ESP_C6_FLAG_BLE_UP; }
            }
            s_hello_ok = true;
            s_resume_since_ms = 0;
            s_resume_resets = 0;
            if (!was_ready) {
                s_ready_since_ms = now_ms();
                s_epoch++;
                printf("c6: online fw=%s ver=%s sta=%02x:%02x:%02x:%02x:%02x:%02x bt=%02x:%02x:%02x:%02x:%02x:%02x flags=0x%x\n",
                       s_fw[0] ? s_fw : "?", s_ver[0] ? s_ver : "?",
                       s_sta_mac[0], s_sta_mac[1], s_sta_mac[2], s_sta_mac[3], s_sta_mac[4], s_sta_mac[5],
                       s_bt_mac[0], s_bt_mac[1], s_bt_mac[2], s_bt_mac[3], s_bt_mac[4], s_bt_mac[5],
                       (unsigned)s_flags);
                if (s_link_cb) { s_link_cb(true); }
            }
        }
    }

    if (s_ctrl_cb) {
        s_ctrl_cb(json, n);
    }
}

static void spi_done_cb(void *ctx, bool ok) {
    (void)ctx;
    uint8_t sent_ch = s_tx_in_flight_ch;
    s_tx_in_flight_ch = ESP_C6_CH_NOP;
    s_in_flight = false;
    spibus_release(&s_dev);

    if (sent_ch == ESP_C6_CH_BLE_HCI && s_ble_tx_done_cb) {
        s_ble_tx_done_cb();
    }

    if (!ok) {
        s_spi_err++;
        s_last_more = false;
        return;
    }

    if (s_quiesced) {
        s_last_more = false;
        return;
    }

    const esp_c6_hdr_t *hdr = (const esp_c6_hdr_t *)s_rx_frame;
    if (hdr->magic != ESP_C6_PROTO_MAGIC ||
        hdr->version != ESP_C6_PROTO_VERSION ||
        hdr->len > ESP_C6_MAX_PAYLOAD) {
        s_bad_magic++;
        if (s_bad_magic_consec < 100u) { s_bad_magic_consec++; }
        s_last_more = false;
        return;
    }

    s_bad_magic_consec = 0;
    s_last_rx_ms = now_ms();
    s_flags      = hdr->flags;
    s_last_more  = ((hdr->flags & ESP_C6_FLAG_MORE) != 0) || (hdr->rx_avail > 0);

    if (hdr->channel == ESP_C6_CH_NOP || hdr->len == 0) {
        return;
    }

    const uint8_t *payload = s_rx_frame + sizeof(esp_c6_hdr_t);
    if (hdr->crc32 != 0u || hdr->channel == ESP_C6_CH_CTRL) {
        if (hdr->crc32 != 0u) {
            uint32_t calc = crc32_update(0u, payload, hdr->len);
            if (calc != hdr->crc32) {
                s_crc_err++;
                return;
            }
        }
    }

    s_rx_frames++;
    switch (hdr->channel) {
    case ESP_C6_CH_CTRL:
        handle_ctrl_rx(payload, hdr->len);
        break;
    case ESP_C6_CH_WIFI_STA:
        if (s_wifi_rx_cb) { s_wifi_rx_cb(0, payload, hdr->len); }
        break;
    case ESP_C6_CH_WIFI_AP:
        if (s_wifi_rx_cb) { s_wifi_rx_cb(1, payload, hdr->len); }
        break;
    case ESP_C6_CH_BLE_HCI:
        if (s_ble_rx_cb) { s_ble_rx_cb(payload, hdr->len); }
        break;
    default:
        break;
    }
}

static bool start_one_frame(uint32_t now) {
    if (s_in_flight || s_quiesced || !s_inited) { return false; }
    if (!gpio_get((uint)CONFIG_RADIO_ESP_C6_BUSY)) { return false; }

    /* If we have not completed hello yet, periodically enqueue one. */
    if (!s_hello_ok && s_hi_count == 0 &&
        (s_last_hello_tx_ms == 0 || (uint32_t)(now - s_last_hello_tx_ms) >= C6_HELLO_RETRY_MS)) {
        static const char hello_msg[] = "{\"op\":\"hello\"}";
        if (hi_enqueue(ESP_C6_CH_CTRL, hello_msg, (uint16_t)(sizeof(hello_msg) - 1u))) {
            s_last_hello_tx_ms = now;
        }
    }

    bool irq_hi = gpio_get((uint)CONFIG_RADIO_ESP_C6_IRQ);
    bool have_hi = s_hi_count > 0;
    bool keepalive = s_hello_ok && (uint32_t)(now - s_last_poll_ms) >= C6_KEEPALIVE_MS;

    /* Back off if C6 is unprogrammed / returning garbage magic so USB stays fast. */
    if (s_bad_magic_consec >= 4u && (uint32_t)(now - s_last_poll_ms) < C6_BAD_BACKOFF_MS) {
        return false;
    }

    uint8_t  tx_ch = ESP_C6_CH_NOP;
    uint16_t tx_len = 0;
    uint8_t *tx_payload = s_tx_frame + sizeof(esp_c6_hdr_t);

    /* Only try to pull Wi-Fi TX once we claim the bus (avoid dropping a pbuf
     * if spibus_try_claim fails). First check if we have any work to do at all. */
    bool want_tx = have_hi || irq_hi || s_last_more || keepalive;
    if (!want_tx && s_wifi_tx_pop_cb != NULL && s_hello_ok) {
        /* Peek by passing dst=NULL -> returns >0 if a Wi-Fi frame is queued. */
        if (s_wifi_tx_pop_cb(NULL, NULL, 0) > 0) {
            want_tx = true;
        }
    }
    if (!want_tx) { return false; }

    if (!spibus_try_claim(&s_dev)) { return false; }

    bool popped_hi = false;
    if (s_hi_count > 0) {
        const hi_tx_slot_t *slot = &s_hi_q[s_hi_head];
        tx_ch  = slot->channel;
        tx_len = slot->len;
        memcpy(tx_payload, slot->data, tx_len);
        popped_hi = true;
    } else if (s_wifi_tx_pop_cb != NULL && s_hello_ok) {
        uint8_t wch = ESP_C6_CH_NOP;
        uint16_t wlen = s_wifi_tx_pop_cb(&wch, tx_payload, ESP_C6_MAX_PAYLOAD);
        if (wlen > 0 && wlen <= ESP_C6_MAX_PAYLOAD &&
            (wch == ESP_C6_CH_WIFI_STA || wch == ESP_C6_CH_WIFI_AP)) {
            tx_ch  = wch;
            tx_len = wlen;
        }
    }

    uint16_t rem = popped_hi ? (uint16_t)(s_hi_count - 1u) : s_hi_count;
    if (s_wifi_tx_pop_cb != NULL && s_hello_ok && s_wifi_tx_pop_cb(NULL, NULL, 0) > 0) {
        rem++;
    }

    esp_c6_hdr_t *hdr = (esp_c6_hdr_t *)s_tx_frame;
    hdr->magic    = ESP_C6_PROTO_MAGIC;
    hdr->version  = ESP_C6_PROTO_VERSION;
    hdr->channel  = tx_ch;
    hdr->len      = tx_len;
    hdr->seq      = s_tx_seq;
    hdr->flags    = rem > 0 ? ESP_C6_FLAG_MORE : 0u;
    hdr->rx_avail = rem;
    hdr->crc32    = (tx_ch == ESP_C6_CH_CTRL && tx_len > 0)
                        ? crc32_update(0u, tx_payload, tx_len)
                        : 0u;

    s_tx_in_flight_ch = tx_ch;
    s_last_poll_ms = now;

    spiseg_t seg = {
        .tx  = s_tx_frame,
        .rx  = s_rx_frame,
        .len = ESP_C6_SPI_FRAME_BYTES,
    };
    if (!spibus_xfer_async(&s_dev, &seg, 1, spi_done_cb, NULL)) {
        s_tx_in_flight_ch = ESP_C6_CH_NOP;
        spibus_release(&s_dev);
        return false;
    }
    if (popped_hi) {
        s_hi_head = (uint8_t)((s_hi_head + 1u) % C6_HI_Q_DEPTH);
        s_hi_count--;
    }
    s_tx_seq++;
    if (tx_ch != ESP_C6_CH_NOP) { s_tx_frames++; }
    s_in_flight = true;
    return true;
}

/* --- public lifecycle & API ---------------------------------------------- */

bool esp_c6_spi_init(void) {
    if (s_inited) { return true; }

#if CONFIG_IO_PINS
    if (!pins_reserve((uint8_t)CONFIG_RADIO_ESP_C6_BUSY, PIN_FN_GPIO, C6_PIN_OWNER)) {
        printf("c6: failed to reserve BUSY GP%d\n", CONFIG_RADIO_ESP_C6_BUSY);
        return false;
    }
#endif
    if (!claim_ctrl_pins()) {
#if CONFIG_IO_PINS
        pins_unreserve((uint8_t)CONFIG_RADIO_ESP_C6_BUSY, C6_PIN_OWNER);
#endif
        return false;
    }

    s_bus = spibus_init(CONFIG_RADIO_ESP_C6_SPI_BUS,
                        CONFIG_RADIO_ESP_C6_SCK,
                        CONFIG_RADIO_ESP_C6_MOSI,
                        CONFIG_RADIO_ESP_C6_MISO,
                        C6_PIN_OWNER);
    if (!s_bus) {
        printf("c6: SPI%d init failed\n", CONFIG_RADIO_ESP_C6_SPI_BUS);
        release_ctrl_pins();
#if CONFIG_IO_PINS
        pins_unreserve((uint8_t)CONFIG_RADIO_ESP_C6_BUSY, C6_PIN_OWNER);
#endif
        return false;
    }

    if (!spibus_dev_init(&s_dev, s_bus, CONFIG_RADIO_ESP_C6_CS,
                         CONFIG_RADIO_ESP_C6_BAUD_HZ, 0, C6_PIN_OWNER)) {
        printf("c6: SPI CS GP%d init failed\n", CONFIG_RADIO_ESP_C6_CS);
        spibus_deinit(s_bus);
        s_bus = NULL;
        release_ctrl_pins();
#if CONFIG_IO_PINS
        pins_unreserve((uint8_t)CONFIG_RADIO_ESP_C6_BUSY, C6_PIN_OWNER);
#endif
        return false;
    }

    configure_ctrl_gpios(true);

    s_inited = true;
    s_quiesced = false;
    s_hello_ok = false;
    s_hci_ok = false;
    s_flags = 0;
    s_bad_magic_consec = 0;
    s_last_hello_tx_ms = 0;
    s_last_poll_ms = 0;
    printf("c6: SPI%d ready (SCK=%d MOSI=%d MISO=%d CS=%d BUSY=%d IRQ=%d RST=%d @ %u Hz)\n",
           CONFIG_RADIO_ESP_C6_SPI_BUS,
           CONFIG_RADIO_ESP_C6_SCK, CONFIG_RADIO_ESP_C6_MOSI, CONFIG_RADIO_ESP_C6_MISO,
           CONFIG_RADIO_ESP_C6_CS, CONFIG_RADIO_ESP_C6_BUSY,
           CONFIG_RADIO_ESP_C6_IRQ, CONFIG_RADIO_ESP_C6_RESET,
           (unsigned)CONFIG_RADIO_ESP_C6_BAUD_HZ);
    return true;
}

static bool quiesce_resume_internal(bool do_reset) {
    if (!s_quiesced) { return true; }
    if (!s_pins_held && !claim_ctrl_pins()) {
        return false;
    }
    configure_ctrl_gpios(do_reset);
    hi_clear();
    s_hello_ok = false;
    s_hci_ok = false;
    s_flags = 0;
    s_bad_magic_consec = 0;
    s_last_hello_tx_ms = 0;
    s_last_poll_ms = 0;
    s_quiesced = false;
    s_quiesce_owner = NULL;
    s_quiesce_since_ms = 0;
    s_resume_since_ms = now_ms();
    s_resume_resets = 0;
    printf("c6: resumed (pins re-claimed%s, re-handshaking)\n",
           do_reset ? ", hard-reset C6" : "");
    return true;
}

void esp_c6_spi_poll(void) {
    if (!s_inited) { return; }
    uint32_t now = now_ms();
    if (s_quiesced) {
        if (s_quiesce_since_ms && (uint32_t)(now - s_quiesce_since_ms) >= C6_QUIESCE_TIMEOUT_MS) {
            printf("c6: quiesce safety timeout (%u s) -- reclaiming & resetting C6\n",
                   (unsigned)(C6_QUIESCE_TIMEOUT_MS / 1000u));
            (void)quiesce_resume_internal(true);
        }
        return;
    }
    if (!s_hello_ok && s_resume_since_ms && s_resume_resets < C6_RESUME_MAX_RESETS &&
        (uint32_t)(now - s_resume_since_ms) >= C6_RESUME_RESET_MS) {
        s_resume_resets++;
        s_resume_since_ms = now;
        printf("c6: no hello after resume (%u/%u) -- issuing normal-boot reset pulse\n",
               (unsigned)s_resume_resets, (unsigned)C6_RESUME_MAX_RESETS);
        configure_ctrl_gpios(true);
        s_bad_magic_consec = 0;
        s_last_hello_tx_ms = 0;
        s_last_poll_ms = 0;
    }
    for (int round = 0; round < C6_MAX_ROUNDS; round++) {
        spibus_poll();
        if (s_in_flight) { break; }
        if (!start_one_frame(now)) { break; }
    }
}

bool esp_c6_spi_quiesce_owned(bool hold, void *owner) {
    if (!s_inited) { return false; }

    if (hold) {
        if (s_quiesced) {
            if (owner) { s_quiesce_owner = owner; }
            s_quiesce_since_ms = now_ms();
            return true;
        }
        s_quiesced = true;
        s_quiesce_owner = owner;
        s_quiesce_since_ms = now_ms();

        /* Wait up to 5 ms for any in-flight 1600 B DMA (~640 us) to finish. */
        uint32_t t0 = now_ms();
        while (s_in_flight && (uint32_t)(now_ms() - t0) < 5u) {
            spibus_poll();
            tight_loop_contents();
        }
        if (s_in_flight) {
            /* Fallback: release claim cleanly if DMA did not finish. */
            s_in_flight = false;
            if (spibus_holds(&s_dev)) { spibus_release(&s_dev); }
        }
        hi_clear();
        s_last_more = false;
        bool was_ready = s_hello_ok;
        s_hello_ok = false;
        s_hci_ok = false;
        s_flags = 0;
        s_ready_since_ms = 0;
        s_resume_since_ms = 0;
        release_ctrl_pins();
        printf("c6: quiesced (SPI suspended, RESET GP%d & IRQ GP%d released)\n",
               CONFIG_RADIO_ESP_C6_RESET, CONFIG_RADIO_ESP_C6_IRQ);
        if (was_ready && s_link_cb) { s_link_cb(false); }
        return true;
    }

    /* Resume from quiesce: re-claim pins and re-handshake with C6. */
    return quiesce_resume_internal(false);
}

bool esp_c6_spi_quiesce(bool hold) {
    return esp_c6_spi_quiesce_owned(hold, NULL);
}

void esp_c6_spi_quiesce_release_owner(void *owner) {
    if (!s_inited || !s_quiesced || !owner || s_quiesce_owner != owner) { return; }
    printf("c6: quiesce owner stopped/faulted -- reclaiming & resetting C6\n");
    (void)quiesce_resume_internal(true);
}

bool     esp_c6_spi_is_quiesced(void) { return s_quiesced; }
bool     esp_c6_spi_ready(void)       { return s_inited && !s_quiesced && s_hello_ok; }
uint32_t esp_c6_spi_epoch(void)       { return s_epoch; }
uint16_t esp_c6_spi_flags(void)       { return s_flags; }
void     esp_c6_spi_set_hci_ok(bool ok) { s_hci_ok = ok; }
bool     esp_c6_spi_hci_ok(void)      { return s_hci_ok; }

uint32_t esp_c6_spi_uptime_ms(void) {
    if (!s_hello_ok || s_ready_since_ms == 0) { return 0; }
    return (uint32_t)(now_ms() - s_ready_since_ms);
}

bool esp_c6_spi_get_macs(uint8_t sta_mac[6], uint8_t ap_mac[6], uint8_t bt_mac[6]) {
    if (!s_have_macs) { return false; }
    if (sta_mac) { memcpy(sta_mac, s_sta_mac, 6); }
    if (ap_mac)  { memcpy(ap_mac,  s_ap_mac,  6); }
    if (bt_mac)  { memcpy(bt_mac,  s_bt_mac,  6); }
    return true;
}

bool esp_c6_spi_send_ctrl(const char *json, uint16_t len) {
    return hi_enqueue(ESP_C6_CH_CTRL, json, len);
}

bool esp_c6_spi_send_ble(const uint8_t *hci, uint16_t len) {
    return hi_enqueue(ESP_C6_CH_BLE_HCI, hci, len);
}

bool esp_c6_spi_ble_can_send(void) {
    /* CTRL stops at C6_HI_Q_DEPTH - C6_HI_BLE_RESERVE, so whenever this returns
     * true, esp_c6_spi_send_ble() is guaranteed a slot in s_hi_q. */
    return s_inited && !s_quiesced && s_hello_ok && (s_hi_count < C6_HI_Q_DEPTH);
}

void esp_c6_spi_set_ctrl_cb(esp_c6_ctrl_cb_t cb) { s_ctrl_cb = cb; }

void esp_c6_spi_set_wifi_cbs(esp_c6_wifi_rx_cb_t rx_cb, esp_c6_wifi_tx_pop_cb_t tx_pop_cb) {
    s_wifi_rx_cb     = rx_cb;
    s_wifi_tx_pop_cb = tx_pop_cb;
}

void esp_c6_spi_set_ble_cbs(esp_c6_ble_rx_cb_t rx_cb, esp_c6_ble_tx_done_cb_t tx_done_cb) {
    s_ble_rx_cb      = rx_cb;
    s_ble_tx_done_cb = tx_done_cb;
}

void esp_c6_spi_set_link_cb(esp_c6_link_cb_t cb) { s_link_cb = cb; }

bool esp_c6_spi_is_healthy(void) {
    bool wifi_up = (s_flags & ESP_C6_FLAG_WIFI_UP) != 0;
    bool ap_up   = (s_flags & ESP_C6_FLAG_AP_UP) != 0;
    bool ble_up  = (s_flags & ESP_C6_FLAG_BLE_UP) != 0;
    (void)wifi_up;
    (void)ap_up;
    (void)ble_up;
#if CONFIG_NET_WIFI
    /* Require end-to-end Wi-Fi health: when STA is expected, BOTH C6 L2
     * association (wifi_up) AND RP2350 L3 IP acquisition (wifi_is_up()) must
     * succeed so a C6 image with broken SPI L2 frame forwarding cannot pass. */
    bool wifi_ok = false;
    const char *m = cfg_mode();
    if (wifi_is_off() || cfg_net_count() == 0) {
        wifi_ok = true;
    } else if (strcmp(m, "ap") == 0) {
        wifi_ok = ap_up;
    } else {
        wifi_ok = wifi_up && wifi_is_up();
    }
#endif
    return s_inited && !s_quiesced && s_hello_ok
#if CONFIG_NET_WIFI
           && wifi_ok
#endif
#if CONFIG_BT_LE
           && ble_up && s_hci_ok
#endif
           ;
}

size_t esp_c6_spi_health_json(char *dst, size_t cap) {
    bool wifi_up = (s_flags & ESP_C6_FLAG_WIFI_UP) != 0;
#if CONFIG_NET_WIFI
    bool wifi_ip = wifi_is_up();
#else
    bool wifi_ip = false;
#endif
    bool ble_up  = (s_flags & ESP_C6_FLAG_BLE_UP) != 0;
    bool ok      = esp_c6_spi_is_healthy();
    int n = snprintf(dst, cap,
                     "{\"ok\":%s,\"fw\":\"%s\",\"ver\":\"%s\","
                     "\"wifi_up\":%s,\"wifi_ip\":%s,\"ble_up\":%s,\"hci_ok\":%s,\"uptime_ms\":%lu}",
                     ok ? "true" : "false",
                     s_fw[0] ? s_fw : "",
                     s_ver[0] ? s_ver : "",
                     wifi_up ? "true" : "false",
                     wifi_ip ? "true" : "false",
                     ble_up ? "true" : "false",
                     s_hci_ok ? "true" : "false",
                     (unsigned long)esp_c6_spi_uptime_ms());
    if (n < 0) { if (cap) { dst[0] = '\0'; } return 0; }
    return (size_t)n < cap ? (size_t)n : cap - 1u;
}

/* --- WebSocket / PEX bus ops (c6.*) -------------------------------------- */

static void op_c6_quiesce(const char *params, api_reply_fn reply, void *ctx, long id) {
    bool hold = false;
    if (params && api_json_bool(params, "hold", &hold)) {
        if (!esp_c6_spi_quiesce(hold)) {
            api_reply_err(reply, ctx, id, "busy", "could not change C6 quiesce state");
            return;
        }
    }
    char r[96];
    snprintf(r, sizeof r, "{\"quiesced\":%s,\"pins_released\":%s}",
             s_quiesced ? "true" : "false",
             s_pins_held ? "false" : "true");
    api_reply_ok(reply, ctx, id, r);
}

static void op_c6_health(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char r[184];
    esp_c6_spi_health_json(r, sizeof r);
    api_reply_ok(reply, ctx, id, r);
}

#if CONFIG_BT_LE
extern bool bt_transport_esp_request_reset(void);
#endif

static void op_c6_ble_reset(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
#if CONFIG_BT_LE
    if (!bt_transport_esp_request_reset()) {
        api_reply_err(reply, ctx, id, "not_ready", "C6 SPI link not ready");
        return;
    }
    api_reply_ok(reply, ctx, id, "{\"resetting\":true}");
#else
    api_reply_err(reply, ctx, id, "unsupported", "BLE not enabled");
#endif
}

static const op_def_t c6_ops[] = {
    { "c6.quiesce",   op_c6_quiesce   },
    { "c6.health",    op_c6_health    },
    { "c6.ble_reset", op_c6_ble_reset },
    { NULL, NULL }
};

static const char *const c6_topics[] = { NULL };

const op_module_t op_module_c6 = {
    .ns = "c6", .ops = c6_ops, .topics = c6_topics, .init = NULL
};

#endif /* CONFIG_RADIO_ESP_C6 */

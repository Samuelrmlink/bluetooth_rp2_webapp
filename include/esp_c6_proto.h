#pragma once

#include <stdint.h>

/*
 * Wire protocol between RP2350B (SPI1 Master) and ESP32-C6 (SPI2 Slave)
 * on the Adafruit Fruit Jam (and compatible RP2350+ESP32-C6 boards).
 *
 * Physical pins (Adafruit Fruit Jam):
 *   RP2350B SPI1: SCK=30, MOSI=31, MISO=28, CS=46
 *   RP2350B CTRL: BUSY=3 (in, C6 ready), IRQ/BOOT=23 (in/boot-out), RESET=22 (out)
 *   ESP32-C6 SPI2: SCK=22, MOSI=21, MISO=6, CS=7
 *   ESP32-C6 CTRL: BUSY=18 (out: HIGH = DMA armed & ready), IRQ=9 (out: HIGH = C6 has RX data; boot strap on reset)
 *
 * Framing:
 *   Fixed full-duplex SPI DMA slot of ESP_C6_SPI_FRAME_BYTES (1600 B, 4-byte aligned).
 *   1600 B fits a full 1518 B 802.3 Ethernet frame + 16 B header + alignment in one
 *   single SPI transaction at 20 MHz (~640 us per full MTU frame, >15 Mbps raw).
 *   Both directions carry an esp_c6_hdr_t followed by `len` payload bytes.
 *   Either side may send channel ESP_C6_CH_NOP (0) when it only wants to receive
 *   data from the peer.
 */

#define ESP_C6_PROTO_MAGIC       0xC65Au
#define ESP_C6_PROTO_VERSION     1u
#define ESP_C6_SPI_FRAME_BYTES   1600u
#define ESP_C6_MAX_PAYLOAD       (ESP_C6_SPI_FRAME_BYTES - 16u) /* 1584 B */

/* Multiplexed channels over SPI1 */
enum {
    ESP_C6_CH_NOP       = 0, /* idle / poll-only frame (len = 0) */
    ESP_C6_CH_CTRL      = 1, /* JSON control request/response/event (UTF-8, no NUL required) */
    ESP_C6_CH_WIFI_STA  = 2, /* raw 802.3 Ethernet frame for Wi-Fi STA netif (w0) */
    ESP_C6_CH_WIFI_AP   = 3, /* raw 802.3 Ethernet frame for Wi-Fi SoftAP netif (w1) */
    ESP_C6_CH_BLE_HCI   = 4, /* raw BLE HCI H4 packet (byte 0 = 0x01 CMD, 0x02 ACL, 0x04 EVT) */
};

/* Header flags */
enum {
    ESP_C6_FLAG_MORE    = 1u << 0, /* sender has more queued frames immediately ready */
    ESP_C6_FLAG_WIFI_UP = 1u << 1, /* C6 STA link currently associated */
    ESP_C6_FLAG_AP_UP   = 1u << 2, /* C6 SoftAP currently active */
    ESP_C6_FLAG_BLE_UP  = 1u << 3, /* C6 BLE 5.3 controller enabled & HCI ready */
};

typedef struct __attribute__((packed)) {
    uint16_t magic;      /* ESP_C6_PROTO_MAGIC (LE) */
    uint8_t  version;    /* ESP_C6_PROTO_VERSION */
    uint8_t  channel;    /* ESP_C6_CH_* */
    uint16_t len;        /* payload length in bytes (0..ESP_C6_MAX_PAYLOAD) */
    uint16_t seq;        /* monotonic per-direction sequence number */
    uint16_t flags;      /* ESP_C6_FLAG_* */
    uint16_t rx_avail;   /* advisory count of queued frames waiting on sender */
    uint32_t crc32;      /* optional CRC-32 of payload (0 = unchecked; always checked on CTRL) */
} esp_c6_hdr_t;

_Static_assert(sizeof(esp_c6_hdr_t) == 16, "esp_c6_hdr_t must be 16 bytes");

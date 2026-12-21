#ifndef BTGW_WG_CFG_H
#define BTGW_WG_CFG_H

/*
 * Platform-neutral WireGuard config parser, Base64 key decoder, TAI64N
 * encoder, and confirmation window check. Pure C with zero lwIP or SDK
 * headers so it compiles identically on RP2350, ESP32, and host tests.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WG_CFG_PATH            "cfg/wireguard.json"
#define WG_EPOCH_PATH          "var/wg_epoch.bin"
#define WG_EPOCH_SHIFT         26
#define WG_KEY_B64             48
#define WG_DEFAULT_PORT        51820u
#define WG_DEFAULT_KEEPALIVE   25u
#define WG_PASSIVE_KEEPALIVE_S 10u
#define WG_CONFIRM_MARGIN_S    3u

typedef struct {
    bool     present;
    char     private_key[WG_KEY_B64];
    char     peer_public_key[WG_KEY_B64];
    uint8_t  psk[32];
    bool     have_psk;
    uint8_t  address[4];
    uint8_t  netmask[4];
    uint8_t  allowed_ip[4];
    uint8_t  allowed_mask[4];
    uint8_t  endpoint[4];
    uint16_t endpoint_port;
    uint16_t listen_port;
    uint16_t keepalive;
    uint8_t  probe_ip[4]; /* 0.0.0.0 = disabled */
} wg_cfg_raw_t;

/* Decode a standard Base64 string into exactly 32 raw bytes. */
bool wg_b64_decode32(const char *in, uint8_t out[32]);

/* Parse cfg/wireguard.json into *out. On failure scrubs *out and optionally
 * sets *err to a static reason string. */
bool wg_cfg_parse_json(const char *json, wg_cfg_raw_t *out, const char **err);

/* Encode a monotonic TAI64N timestamp from 64-bit uptime_us + boot epoch offset. */
void wg_tai64n_encode(uint64_t uptime_us, uint64_t epoch_offset_s, uint8_t out[12]);

/* True when the server has authenticated recently within keepalive + 13 s. */
bool wg_confirm_window_ok(uint16_t keepalive_s, uint32_t last_rx_ms,
                          bool kp_valid, uint32_t kp_ms, uint32_t now_sys_ms);

/* Zero memory in a way the compiler cannot optimize away. */
void wg_memzero(void *ptr, size_t len);

#endif

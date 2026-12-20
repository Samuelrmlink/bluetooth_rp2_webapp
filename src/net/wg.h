#ifndef BTGW_WG_H
#define BTGW_WG_H

/*
 * WireGuard: an ADDITIONAL way to reach this device. Never the only one.
 *
 * That constraint is the whole design brief and it is enforced here rather
 * than left to discipline: the tunnel netif is never made lwIP's default
 * route, so USB-NCM and WiFi keep working exactly as they did whether the
 * tunnel is up, down, misconfigured or absent. A remote-access path that can
 * strand the device when it misbehaves is worse than no remote access, and
 * this firmware has already had one of those -- the SoftAP used to take the
 * USB link down with it.
 *
 * Config lives in cfg/wireguard.json on LittleFS, which is git-ignored and
 * which the HTTP filesystem routes refuse to serve. Keys never enter the
 * source tree, same rule as the Anker credentials.
 *
 *   {
 *     "private_key":     "<base64, 32 bytes>",
 *     "address":         "10.9.0.2",       // ours, inside the tunnel
 *     "netmask":         "255.255.255.0",
 *     "peer_public_key": "<base64, 32 bytes>",
 *     "preshared_key":   "<base64, optional>",
 *     "endpoint":        "203.0.113.7",    // an IP: see wg.c on DNS
 *     "endpoint_port":   51820,
 *     "allowed_ip":      "0.0.0.0",
 *     "allowed_mask":    "0.0.0.0",
 *     "keepalive":       25,
 *     "listen_port":     51820,
 *     "probe_ip":        "10.9.0.1"      // optional; default: first host of our subnet
 *   }
 *
 * The implementation is third_party/wireguard-lwip (BSD-3, Daniel Hope),
 * vendored straight from smartalock/wireguard-lwip -- which is the same code
 * MicroLink uses. What is here is the platform layer it asks for, the config,
 * the lifecycle and the counters.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "autoconf.h"

#if CONFIG_NET_WIREGUARD

/* Reads the config and brings the tunnel up if one is present. Safe to call
 * with no config file: it reports "not configured" and changes nothing. */
bool wg_init(void);

/* From the main loop. Retries a peer that has not completed a handshake, and
 * keeps the counters honest. Cheap when the tunnel is down or absent. */
void wg_tick(void);

bool wg_up(void);        /* (re)read config and connect */
void wg_down(void);      /* disconnect; the other routes are untouched */

bool wg_is_configured(void);
bool wg_is_connected(void);   /* a keypair exists -- NOT proof the server is there */

/* The server has proven itself within keepalive + 13 s: a validly decrypted
 * transport message or an authenticated handshake response. This is what the
 * WiFi policy keys on to hide the SoftAP. Unconfigured, or keepalive 0, is
 * never confirmed. See wg.c for the probe that makes it work against a
 * standard server. */
bool wg_is_confirmed(void);

/* Everything the websocket monitors: configured, link state, peer endpoint,
 * time since the last handshake, bytes in and out, and the failure count. */
size_t wg_status_json(char *dst, size_t cap);

/* For uplink selection (src/net/uplink.c). */
struct netif;
struct ip4_addr;
bool wg_endpoint(struct ip4_addr *out);   /* the configured endpoint, if any */
struct netif *wg_netif_get(void);         /* &wg_netif while added & up, else NULL */
bool wg_probe_ip(struct ip4_addr *out);   /* configured inside-tunnel probe_ip, if non-any */
/* Send the outer UDP via `nif` (NULL = lwIP's default route) and, on a
 * change, a keepalive at once so the server roams to the new source. */
void wg_set_uplink(struct netif *nif);
uint32_t wg_last_tx_ms(void);             /* sys_now() of the last tunnelled packet out */
uint32_t wg_last_rx_ms(void);             /* ...and of the last authenticated one in */
struct pbuf;
/* Encrypt an inner IPv4 packet to the configured peer. Share internet calls
 * this when the selected exit is the tunnel. It does not change the default
 * route. 1 on success. */
int wg_output(struct pbuf *p, const struct ip4_addr *dest);

/* Compact point-in-time WireGuard snapshot (used by crashlog). */
typedef struct {
    bool     configured;
    bool     connected;
    bool     confirmed;
    uint32_t boot_count;
    uint32_t handshakes;
    uint32_t tx_bytes;
    uint32_t rx_bytes;
    uint32_t last_rx_age_ms;
    uint32_t endpoint_ip4;
    uint16_t endpoint_port;
    char     uplink[4];
} wg_diag_t;
void wg_diag_snap(wg_diag_t *out);

#else

typedef struct {
    bool     configured;
    bool     connected;
    bool     confirmed;
    uint32_t boot_count;
    uint32_t handshakes;
    uint32_t tx_bytes;
    uint32_t rx_bytes;
    uint32_t last_rx_age_ms;
    uint32_t endpoint_ip4;
    uint16_t endpoint_port;
    char     uplink[4];
} wg_diag_t;
static inline void wg_diag_snap(wg_diag_t *out) { if (out) { *out = (wg_diag_t){0}; } }

static inline bool wg_init(void) { return false; }
static inline void wg_tick(void) {}
static inline bool wg_up(void) { return false; }
static inline void wg_down(void) {}
static inline bool wg_is_configured(void) { return false; }
static inline bool wg_is_connected(void) { return false; }
static inline bool wg_is_confirmed(void) { return false; }
static inline size_t wg_status_json(char *dst, size_t cap) { (void)dst; (void)cap; return 0; }
struct netif;
struct ip4_addr;
static inline bool wg_endpoint(struct ip4_addr *out) { (void)out; return false; }
static inline struct netif *wg_netif_get(void) { return NULL; }
static inline bool wg_probe_ip(struct ip4_addr *out) { (void)out; return false; }
static inline void wg_set_uplink(struct netif *nif) { (void)nif; }
static inline uint32_t wg_last_tx_ms(void) { return 0; }
static inline uint32_t wg_last_rx_ms(void) { return 0; }
struct pbuf;
static inline int wg_output(struct pbuf *p, const struct ip4_addr *dest) {
    (void)p; (void)dest; return 0;
}

#endif
#endif

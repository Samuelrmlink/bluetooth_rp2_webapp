#ifndef BTGW_ETH_W5500_H
#define BTGW_ETH_W5500_H

/*
 * Ethernet over a W5500: lwIP netif "e0", an optional second uplink.
 *
 * Optional the way WiFi is: with CONFIG_NET_ETH_W5500 off none of this is
 * compiled, and with it on but no module fitted the chip probe fails, the
 * interface reports "not present", and nothing else is touched.
 *
 * Addressing comes from cfg/eth.json, written by eth.config (see eth_cfg.h):
 *
 *   { "mode": "dhcp" }      the default: DHCP client. Link-local (169.254/16)
 *                           comes up after ETH_LL_AFTER_MS with no lease,
 *                           and a lease replaces it. When the gateway LAN
 *                           holds e0, link-local stays on the companion
 *                           netif "el" for the life of the link and a lease
 *                           on e0 does not replace it.
 *   { "mode": "manual", "ip": "192.168.50.2", "mask": "255.255.255.0",
 *     "gw": "192.168.50.1", "dns": "1.1.1.1" }            (gw, dns optional)
 *   { "mode": "server", "ip": "192.168.9.1", "mask": "255.255.255.0",
 *     "dhcp_router": false }  e0 serves DHCP; only ever set explicitly
 *
 * It never calls netif_set_default(): which interface carries the default
 * route is src/net/uplink.c's decision alone.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "autoconf.h"

struct netif;

#if CONFIG_NET_ETH_W5500

/* After cyw43_arch_init() (so the radio has its DMA channels) and after
 * mdns_start(). False = no chip; the rest of the firmware carries on. */
bool eth_init(void);

/* Main loop: SPI completions, the chip state machine, config, persistence. */
void eth_poll(void);

bool eth_present(void);
/* The netif, or NULL when there is no chip. */
struct netif *eth_netif(void);
/* Link-local companion "el", or NULL when the gateway LAN is not holding e0.
 * Same MAC and the same wire as e0. A lease on e0 does not remove it. */
struct netif *eth_ll_netif(void);
/* The netif as an uplink candidate: NULL with no chip, and in DHCP-server
 * mode (e0 then serves a segment; it is nobody's way out). */
struct netif *eth_uplink_netif(void);

size_t eth_status_json(char *dst, size_t cap);

/* Validate and stage a config ({"mode":..,"ip":..,...}); applied and saved
 * from eth_poll(), not from the request. False with *why on a bad field. */
bool eth_configure(const char *json, const char **why);

/* Compact point-in-time W5500 Ethernet snapshot (used by crashlog). */
typedef struct {
    bool     present;
    bool     link_up;
    bool     full_duplex;
    uint8_t  speed;            /* 10 or 100 */
    int8_t   dhcp_state;
    uint32_t ip4;
    uint32_t tx_timeouts;
    uint32_t resyncs;
    uint32_t txq_full;
    uint32_t tx_dropped;
    uint32_t rx_nomem;
} eth_diag_t;
void eth_diag_snap(eth_diag_t *out);

#else

typedef struct {
    bool     present;
    bool     link_up;
    bool     full_duplex;
    uint8_t  speed;
    int8_t   dhcp_state;
    uint32_t ip4;
    uint32_t tx_timeouts;
    uint32_t resyncs;
    uint32_t txq_full;
    uint32_t tx_dropped;
    uint32_t rx_nomem;
} eth_diag_t;
static inline void eth_diag_snap(eth_diag_t *out) { if (out) { *out = (eth_diag_t){0}; } }

static inline bool eth_init(void) { return false; }
static inline void eth_poll(void) {}
static inline bool eth_present(void) { return false; }
static inline struct netif *eth_netif(void) { return NULL; }
static inline struct netif *eth_ll_netif(void) { return NULL; }
static inline struct netif *eth_uplink_netif(void) { return NULL; }
static inline size_t eth_status_json(char *d, size_t c) { (void)d; (void)c; return 0; }

#endif
#endif

#ifndef BTGW_ETH_PORT_H
#define BTGW_ETH_PORT_H

/*
 * Platform bridge for the unified W5500 Ethernet lwIP glue (src/net/eth_w5500.c).
 * Implemented by src/net/eth_port_pico.c (RP2350) and
 * esp32c5/main/eth_port_esp.c (ESP32-C5 / ESP32-C6).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct netif;

void        eth_port_lock(void);
void        eth_port_unlock(void);
uint32_t    eth_port_now_ms(void);
void        eth_port_mac(uint8_t mac[6]);
const char *eth_port_hostname(void);

/* Config persistence (ALWAYS called outside eth_port_lock()). */
bool        eth_port_cfg_read(const char *path, char *buf, size_t cap);
bool        eth_port_cfg_write(const char *path, const char *json);

/* True when the gateway LAN feature holds link-local companion "el" on e0. */
bool        eth_port_gw_hold_ll(void);

bool        eth_port_mdns_should_drop(const uint8_t *hdr, size_t len);
void        eth_port_mdns_add(struct netif *nif);
void        eth_port_mdns_remove(struct netif *nif);

/* Called OUTSIDE eth_port_lock(). */
void        eth_port_uplink_reselect(void);
void        eth_port_emit_state(const char *json);
void        eth_port_crashlog(const char *tag, const char *detail);
void        eth_port_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif

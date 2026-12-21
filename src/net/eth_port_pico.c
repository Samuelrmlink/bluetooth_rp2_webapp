/* RP2350 platform bridge for unified src/net/eth_w5500.c. */
#include "net/eth_port.h"

#include "autoconf.h"
#if CONFIG_NET_ETH_W5500

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pico/stdlib.h"
#include "pico/unique_id.h"

#include "api/api.h"
#include "config/config.h"
#include "net/gw_lan.h"
#include "net/mdns.h"
#include "net/uplink.h"
#include "util/crashlog.h"

void eth_port_lock(void) {}
void eth_port_unlock(void) {}

uint32_t eth_port_now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

void eth_port_mac(uint8_t mac[6]) {
    pico_unique_board_id_t id;
    pico_get_unique_board_id(&id);
    mac[0] = 0x06;
    memcpy(&mac[1], id.id + 3, 5);
}

const char *eth_port_hostname(void) {
    return mdns_hostname();
}

bool eth_port_cfg_read(const char *path, char *buf, size_t cap) {
    return cfg_file_read(path, buf, cap);
}

bool eth_port_cfg_write(const char *path, const char *json) {
    return cfg_file_write(path, json);
}

bool eth_port_gw_hold_ll(void) {
    return gw_lan_hold_ll();
}

bool eth_port_mdns_should_drop(const uint8_t *hdr, size_t len) {
    return mdns_should_drop(hdr, len);
}

void eth_port_mdns_add(struct netif *nif) {
    mdns_add_netif(nif);
}

void eth_port_mdns_remove(struct netif *nif) {
    mdns_remove_netif(nif);
}

void eth_port_uplink_reselect(void) {
    uplink_reselect();
}

void eth_port_emit_state(const char *json) {
    api_emit("eth.state", json);
}

void eth_port_crashlog(const char *tag, const char *detail) {
    crashlog_record(CRASHLOG_CAT_ETH, tag, detail);
}

void eth_port_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("eth: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

#endif /* CONFIG_NET_ETH_W5500 */

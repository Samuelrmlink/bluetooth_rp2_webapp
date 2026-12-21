/* ESP32-C5 / ESP32-C6 platform bridge for unified src/net/eth_w5500.c. */
#include "net/eth_port.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "lwip/tcpip.h"

#include "fs_lfs.h"
#include "http_api.h"
#include "net/gw_core.h"

static const char *TAG = "eth";

#define GW_CFG_PATH "cfg/gw.json"

void eth_port_lock(void) {
    LOCK_TCPIP_CORE();
}

void eth_port_unlock(void) {
    UNLOCK_TCPIP_CORE();
}

uint32_t eth_port_now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

void eth_port_mac(uint8_t mac[6]) {
    uint8_t id[6];
    if (esp_read_mac(id, ESP_MAC_BASE) != ESP_OK) {
        memset(id, 0, sizeof id);
    }
    mac[0] = 0x06;
    memcpy(&mac[1], id + 1, 5);
}

const char *eth_port_hostname(void) {
    return NULL;
}

bool eth_port_cfg_read(const char *path, char *buf, size_t cap) {
    if (!path || !buf || cap < 2u) { return false; }
    size_t got = 0;
    if (fs_read_file(path, buf, cap - 1u, &got) != 0 || got == 0u) {
        return false;
    }
    buf[got] = '\0';
    return true;
}

bool eth_port_cfg_write(const char *path, const char *json) {
    if (!path || !json) { return false; }
    return fs_write_file(path, json, strlen(json)) == 0;
}

bool eth_port_gw_hold_ll(void) {
    char buf[128];
    size_t got = 0;
    char iface[GW_IFACE_LEN];
    const char *json = NULL;
    if (fs_read_file(GW_CFG_PATH, buf, sizeof buf - 1u, &got) == 0 && got > 0u) {
        buf[got] = '\0';
        json = buf;
    }
    gw_cfg_load(json, true, iface, sizeof iface);
    ESP_LOGI(TAG, "%s -> iface %s", json ? GW_CFG_PATH : "no cfg/gw.json", iface);
    return strcmp(iface, "e0") == 0;
}

bool eth_port_mdns_should_drop(const uint8_t *hdr, size_t len) {
    (void)hdr;
    (void)len;
    return false;
}

void eth_port_mdns_add(struct netif *nif) {
    (void)nif;
}

void eth_port_mdns_remove(struct netif *nif) {
    (void)nif;
}

void eth_port_uplink_reselect(void) {}

void eth_port_emit_state(const char *json) {
    http_api_emit("eth.state", json);
}

void eth_port_crashlog(const char *tag, const char *detail) {
    (void)tag;
    (void)detail;
}

void eth_port_log(const char *fmt, ...) {
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", msg);
}

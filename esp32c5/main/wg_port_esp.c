/* ESP32-C5 / ESP32-C6 platform bridge for unified src/net/wg.c. */
#include "net/wg_port.h"

#include "sdkconfig.h"
#if CONFIG_BTGW_WIREGUARD

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/ip_addr.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"

#include "fs_lfs.h"
#include "http_api.h"
#include "net/wg_cfg.h"
#include "wifi_sta.h"

static const char *TAG = "wg";

void wg_port_lock(void) {
    LOCK_TCPIP_CORE();
}

void wg_port_unlock(void) {
    UNLOCK_TCPIP_CORE();
}

uint64_t wg_port_uptime_us(void) {
    return (uint64_t)esp_timer_get_time();
}

void wg_port_random(void *buf, size_t len) {
    esp_fill_random(buf, len);
}

bool wg_port_fs_exists(const char *path) {
    return fs_stat(path, NULL);
}

int wg_port_fs_read(const char *path, void *buf, size_t cap) {
    size_t got = 0;
    if (fs_read_file(path, buf, cap, &got) != 0) {
        return -1;
    }
    return (int)got;
}

bool wg_port_fs_write(const char *path, const void *buf, size_t len) {
    return fs_write_file(path, buf, len) == 0;
}

char *wg_port_cfg_buf_alloc(size_t cap) {
    return (char *)malloc(cap);
}

void wg_port_cfg_buf_free(char *buf, size_t cap) {
    if (!buf) { return; }
    wg_memzero(buf, cap);
    free(buf);
}

bool wg_port_uplink_up_locked(const struct netif *wg_nif) {
    if (wifi_has_addr()) { return true; }
    for (struct netif *n = netif_list; n != NULL; n = n->next) {
        if (n == wg_nif) { continue; }
        if (n->name[0] == 'l' && n->name[1] == 'o') { continue; }
        if (n->name[0] == 'a' && n->name[1] == 'p') { continue; }
        if (netif_is_up(n) && netif_is_link_up(n) && !ip4_addr_isany_val(*netif_ip4_addr(n))) {
            return true;
        }
    }
    return false;
}

void wg_port_emit_state(const char *json) {
    http_api_emit("wg.state", json);
}

void wg_port_crashlog(const char *tag, const char *detail) {
    (void)tag;
    (void)detail;
}

void wg_port_log(const char *fmt, ...) {
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "%s", msg);
}

uint32_t wg_port_lazy_init_ms(void) {
    return 1500u;
}

#endif /* CONFIG_BTGW_WIREGUARD */

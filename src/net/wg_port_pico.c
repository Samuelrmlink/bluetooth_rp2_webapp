/* RP2350 platform bridge for unified src/net/wg.c. */
#include "net/wg_port.h"

#include "autoconf.h"
#if CONFIG_NET_WIREGUARD

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/rand.h"
#include "pico/time.h"

#include "api/api.h"
#include "fs/fs.h"
#include "net/uplink.h"
#include "net/wg_cfg.h"
#include "util/crashlog.h"

void wg_port_lock(void) {}
void wg_port_unlock(void) {}

uint64_t wg_port_uptime_us(void) {
    return to_us_since_boot(get_absolute_time());
}

void wg_port_random(void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    while (len) {
        uint64_t r = get_rand_64();
        size_t n = len < sizeof r ? len : sizeof r;
        memcpy(p, &r, n);
        p += n;
        len -= n;
    }
}

bool wg_port_fs_exists(const char *path) {
    return fs_stat(path, NULL);
}

int wg_port_fs_read(const char *path, void *buf, size_t cap) {
    size_t size = 0;
    int h = fs_begin_read(path, &size);
    if (h < 0) { return -1; }
    int n = fs_read(h, (uint8_t *)buf, cap);
    fs_end_read(h);
    return n;
}

bool wg_port_fs_write(const char *path, const void *buf, size_t len) {
    if (fs_begin_write(path) != 0) { return false; }
    if (fs_write((const uint8_t *)buf, len) < 0) {
        fs_abort_write();
        return false;
    }
    return fs_end_write() == 0;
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
    (void)wg_nif;
    return uplink_any_up();
}

void wg_port_emit_state(const char *json) {
    api_emit("wg.state", json);
}

void wg_port_crashlog(const char *tag, const char *detail) {
    crashlog_record(CRASHLOG_CAT_WG, tag, detail);
}

void wg_port_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("wg: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

uint32_t wg_port_lazy_init_ms(void) {
    return 0u;
}

#endif /* CONFIG_NET_WIREGUARD */

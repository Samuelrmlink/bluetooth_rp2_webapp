/*
 * The PEX sys and bus groups on the ESP-IDF image (C5 and C6), and the
 * codec group's registration. The codec functions are src/pex/pex_gw_codec.c,
 * compiled unchanged.
 *
 * Same contracts as the RP2350 (src/pex/pex_gw_sys.c, pex_gw_bus.c):
 *   - sys.secret reads one top-level string from cfg/<name>.json, and the
 *     name cannot steer the path.
 *   - A bus op never shadows a built-in op. A module's ops go at unload.
 *   - Events go to every websocket client as {"evt","data"}.
 * Every function here runs with pex_host_lock held: module code runs only
 * inside pex_call (pex_host_poll, or pex_bus_dispatch below).
 */
#include "pex_esp_groups.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#include "ble_pex.h"
#include "fs_lfs.h"
#include "http_api.h"
#include "mdns_adv.h"
#include "pex_host.h"
#include "pex/pex_scan_sched.h"

extern const pex_group_t pex_group_sys, pex_group_bus, pex_group_codec;

const char *pex_json_find(const char *json, const char *path, size_t *len);

/* ---- sys ------------------------------------------------------------------ */

int64_t pex_sys_time(void) {
    time_t t = time(NULL);
    return t > 1600000000 ? (int64_t)t : 0;   /* 0 until the clock is set */
}

const char *pex_sys_hostname(void) { return mdns_adv_hostname(); }

const char *pex_sys_version(void) { return esp_app_get_description()->version; }

int pex_sys_mem(pex_sys_mem_t *o) {
    if (!o) return PEX_EINVAL;
    memset(o, 0, sizeof *o);
    o->c_heap_free = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    pex_mem_stats_t ps;
    if (pex_pool_stats(&ps) == PEX_OK) {
        o->pex_free = ps.pool_free;
        o->pex_size = ps.pool_size;
    }
    return PEX_OK;
}

int pex_sys_secret(const char *name, const char *key, char *out, size_t cap) {
    if (!name || !name[0] || !key || !out || cap == 0) return PEX_EINVAL;
    for (const char *p = name; *p; p++) {
        if (*p == '/' || *p == '\\' || *p == '.') return PEX_EINVAL;
    }
    char path[48];
    snprintf(path, sizeof path, "cfg/%s.json", name);
    static char buf[1024];
    size_t got = 0;
    if (fs_read_file(path, buf, sizeof buf - 1, &got) != 0 || got == 0) return PEX_ENOENT;
    buf[got] = 0;
    char needle[64];
    snprintf(needle, sizeof needle, "\"%s\"", key);
    const char *k = strstr(buf, needle);
    const char *v = k ? strchr(k + strlen(needle), ':') : NULL;
    if (!v) return PEX_ENOENT;
    v++;
    while (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r') v++;
    if (*v != '"') return PEX_ENOENT;
    v++;
    const char *end = strchr(v, '"');
    if (!end) return PEX_ENOENT;
    size_t len = (size_t)(end - v);
    if (len + 1 > cap) return PEX_ENOSPC;
    memcpy(out, v, len);
    out[len] = 0;
    memset(buf, 0, got);
    return (int)len;
}

/* ---- bus ------------------------------------------------------------------ */

#define BUS_OPS 16
typedef struct { char name[40]; pex_mod_t *mod; pex_op_fn fn; void *arg; } bus_op_t;
static bus_op_t s_ops[BUS_OPS];

/* Namespaces http_api.c answers itself. A module cannot take these. */
static const char *const BUILTIN[] = { "pex.", "launch.", "sys.", "wifi.", "fs.", "scan." };

static bool valid_name(const char *n) {
    const char *dot = strchr(n, '.');
    if (!dot || dot == n || !dot[1] || strlen(n) >= sizeof s_ops[0].name) return false;
    for (const char *p = n; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '.')) return false;
    }
    for (size_t i = 0; i < sizeof BUILTIN / sizeof BUILTIN[0]; i++) {
        if (!strncmp(n, BUILTIN[i], strlen(BUILTIN[i]))) return false;
    }
    return true;
}

int pex_bus_op(const char *name, pex_op_fn fn, void *arg) {
    pex_mod_t *m = pex_self();
    if (!name || !fn || !valid_name(name)) return PEX_EINVAL;
    bus_op_t *free_slot = NULL;
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && !strcmp(s_ops[i].name, name)) {
            if (s_ops[i].mod != m) return PEX_EEXIST;
            s_ops[i].fn = fn;
            s_ops[i].arg = arg;
            return PEX_OK;
        }
        if (!s_ops[i].fn && !free_slot) free_slot = &s_ops[i];
    }
    if (!free_slot) return PEX_ENOMEM;
    snprintf(free_slot->name, sizeof free_slot->name, "%s", name);
    free_slot->mod = m;
    free_slot->fn = fn;
    free_slot->arg = arg;
    return PEX_OK;
}

int pex_bus_op_remove(const char *name) {
    pex_mod_t *m = pex_self();
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && name && !strcmp(s_ops[i].name, name) && s_ops[i].mod == m) {
            memset(&s_ops[i], 0, sizeof s_ops[i]);
            return PEX_OK;
        }
    }
    return PEX_ENOENT;
}

int pex_bus_emit(const char *topic, const char *json) {
    if (!topic || !*topic) return PEX_EINVAL;
    http_api_emit(topic, json && *json ? json : "null");
    return PEX_OK;
}

/* A module op's request: the params value alone, NUL-terminated. */
static char bus_params[2048];

int pex_bus_dispatch(const char *op, const char *frame, char *dst, size_t cap, const char **err) {
    pex_host_lock();
    bus_op_t *o = NULL;
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && !strcmp(s_ops[i].name, op)) { o = &s_ops[i]; break; }
    }
    if (!o) { pex_host_unlock(); return PEX_BUS_NO_OP; }
    size_t pl = 0;
    const char *pv = pex_json_find(frame, "params", &pl);
    if (!pv || pl >= sizeof bus_params) { pv = "{}"; pl = 2; }
    memcpy(bus_params, pv, pl);
    bus_params[pl] = 0;
    dst[0] = 0;
    int r = (int)(uint32_t)pex_call(o->mod, (uint32_t)(uintptr_t)o->fn, (uint32_t)(uintptr_t)o->arg,
                                    (uint32_t)(uintptr_t)bus_params, (uint32_t)(uintptr_t)dst,
                                    (uint32_t)(cap - 1));
    pex_host_unlock();
    if (r < 0) {
        dst[cap - 1] = 0;
        *err = r == PEX_EFAULT ? "module_faulted" : dst[0] ? dst : pex_strerror(r);
        return -1;
    }
    if (r == 0 || (size_t)r >= cap) {
        *err = "the module's op returned no JSON or too much";
        return -1;
    }
    dst[r] = 0;
    return 0;
}

size_t pex_bus_ops_json(char *dst, size_t cap) {
    size_t n = (size_t)snprintf(dst, cap, "[");
    bool first = true;
    for (int i = 0; i < BUS_OPS && n < cap; i++) {
        if (!s_ops[i].fn) continue;
        n += (size_t)snprintf(dst + n, cap - n, "%s{\"op\":\"%s\",\"module\":\"%s\"}", first ? "" : ",",
                              s_ops[i].name, pex_name(s_ops[i].mod));
        first = false;
    }
    if (n < cap) n += (size_t)snprintf(dst + n, cap - n, "]");
    return n;
}

/* ---- registration and unload ----------------------------------------------- */

void pex_esp_groups_register(void) {
    const pex_group_t *g[] = { &pex_group_sys, &pex_group_bus, &pex_group_codec };
    for (size_t i = 0; i < sizeof g / sizeof g[0]; i++) {
        if (pex_register_group(g[i]) != PEX_OK) ESP_LOGE("pex", "group %u: %s", (unsigned)i, pex_errmsg());
    }
}

void pex_esp_unload(pex_mod_t *m) {
    pex_scan_sched_unload(m);
    ble_pex_unload(m);
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && s_ops[i].mod == m) memset(&s_ops[i], 0, sizeof s_ops[i]);
    }
}

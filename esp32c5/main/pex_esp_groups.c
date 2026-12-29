/*
 * The PEX sys and bus (v1.2) groups on the ESP-IDF image (C5 and C6), and
 * registration of codec, fs, ui, gpio, and psram groups. The codec functions
 * are src/pex/pex_gw_codec.c, compiled unchanged.
 *
 * Same contracts as the RP2350 (src/pex/pex_gw_sys.c, pex_gw_bus.c):
 *   - sys.secret reads one top-level string from cfg/<name>.json, and the
 *     name cannot steer the path.
 *   - A bus op never shadows a built-in op. A module's ops and stream
 *     handlers go at unload.
 *   - Events go to every websocket client as {"evt","data"}.
 * Every PEX-callable function here runs with pex_host_lock held: module code
 * runs only inside pex_call (pex_host_poll, pex_bus_dispatch, or stream calls).
 */
#include "pex_esp_groups.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "api/pipe_sub.h"
#include "ble_pex.h"
#include "board.h"
#include "fs_lfs.h"
#include "http_api.h"
#include "mdns_adv.h"
#include "pex_host.h"
#include "pex/pex_scan_sched.h"
#include "psram_esp.h"

extern const pex_group_t pex_group_sys, pex_group_bus, pex_group_codec,
                         pex_group_fs, pex_group_ui, pex_group_gpio, pex_group_psram;
#if CONFIG_BTGW_PEX_USB
extern const pex_group_t pex_group_usb;
#endif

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

/* ---- bus (v1.2) ----------------------------------------------------------- */

#define BUS_OPS     64
#define BUS_STREAMS 8

typedef struct {
    char       name[40];
    pex_mod_t *mod;
    pex_op_fn  fn;
    void      *arg;
} bus_op_t;

typedef struct {
    char             name[40];
    pex_mod_t       *mod;
    pex_stream_ops_t ops;
    void            *arg;
    bool             active;
} bus_stream_t;

static bus_op_t           s_ops[BUS_OPS];
static bus_stream_t       s_streams[BUS_STREAMS];
static pex_mod_t         *s_cat_mod[PIPE_PEX_SLOTS];
static pex_bus_builtin_fn s_builtin_hook;

static int mod_ensure_cat_slot(pex_mod_t *m) {
    if (!m) return -1;
    for (int i = 0; i < (int)PIPE_PEX_SLOTS; i++) {
        if (s_cat_mod[i] == m) return i;
    }
    int slot = pipe_catalog_register_mod(pex_name(m));
    if (slot >= 0) {
        s_cat_mod[slot] = m;
        http_api_rebind_all_subs();
    }
    return slot;
}

/* Namespaces http_api.c answers itself. A module cannot take these. */
static const char *const BUILTIN[] = {
    "pex.", "launch.", "sys.", "wifi.", "fs.", "scan.", "ui.", "psram."
#if CONFIG_BTGW_USBH_MAX3421
    , "usb."
#endif
};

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

void pex_bus_set_builtin_hook(pex_bus_builtin_fn fn) {
    s_builtin_hook = fn;
}

int pex_bus_op(const char *name, pex_op_fn fn, void *arg) {
    pex_mod_t *m = pex_self();
    if (!name || !fn || !valid_name(name)) return PEX_EINVAL;
    bus_op_t *free_slot = NULL;
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && !strcmp(s_ops[i].name, name)) {
            if (s_ops[i].mod != m) return PEX_EEXIST;
            s_ops[i].fn  = fn;
            s_ops[i].arg = arg;
            return PEX_OK;
        }
        if (!s_ops[i].fn && !free_slot) free_slot = &s_ops[i];
    }
    if (!free_slot) return PEX_ENOMEM;
    snprintf(free_slot->name, sizeof free_slot->name, "%s", name);
    free_slot->mod = m;
    free_slot->fn  = fn;
    free_slot->arg = arg;
    (void)mod_ensure_cat_slot(m);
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

int pex_bus_declare_events(const pex_ev_desc_t *evs, uint32_t count) {
    pex_mod_t *m = pex_self();
    if (!m || (!evs && count > 0u)) return PEX_EINVAL;
    int slot = mod_ensure_cat_slot(m);
    if (slot < 0) return PEX_ENOMEM;
    if (count > PIPE_PEX_EV_MAX) count = PIPE_PEX_EV_MAX;
    for (uint32_t i = 0; i < count; i++) {
        if (!evs[i].topic || !evs[i].topic[0]) continue;
        pipe_rate_t r = (evs[i].rate <= (uint8_t)PIPE_RATE_BURST)
            ? (pipe_rate_t)evs[i].rate : PIPE_RATE_MED;
        (void)pipe_catalog_declare_event(slot, evs[i].topic, r);
    }
    http_api_rebind_all_subs();
    return PEX_OK;
}

uint64_t pex_bus_caller(void) {
    return pipe_ref_pack(http_api_current_pipe());
}

int32_t pex_bus_caller_id(void) {
    return (int32_t)http_api_current_rpc_id();
}

int pex_bus_emit_to(uint64_t caller, int32_t rid, const char *topic, const char *json) {
    if (!topic || !*topic) return PEX_EINVAL;
    pipe_ref_t ref = pipe_ref_unpack(caller);
    if (!pipe_ref_valid(ref)) return PEX_ENOENT;
    return http_api_emit_to(ref, (long)rid, topic, json && *json ? json : "null")
        ? PEX_OK : PEX_ENOENT;
}

int pex_bus_has_subs(const char *topic) {
    pex_mod_t *m = pex_self();
    if (!m) return 0;
    int slot = mod_ensure_cat_slot(m);
    if (slot < 0) return 0;
    int ev_id = -1;
    if (topic && *topic) {
        ev_id = pipe_catalog_resolve_emit(slot, topic, &slot, NULL);
    }
    return http_api_any_wants_pex(slot, ev_id) ? 1 : 0;
}

int pex_bus_emit(const char *topic, const char *json) {
    if (!topic || !*topic) return PEX_EINVAL;
    pex_mod_t *m = pex_self();
    if (m) {
        int slot = mod_ensure_cat_slot(m);
        if (slot < 0) return PEX_OK;
        pipe_rate_t rate = PIPE_RATE_MED;
        int ev_id = pipe_catalog_resolve_emit(slot, topic, &slot, &rate);
        http_api_emit_pex(slot, ev_id, rate, topic, json && *json ? json : "null");
        return PEX_OK;
    }
    http_api_emit(topic, json && *json ? json : "null");
    return PEX_OK;
}

int pex_bus_call(const char *op, const char *params_json, char *reply, size_t cap) {
    if (!op || !*op || !reply || cap < 2u) return PEX_EINVAL;
    const char *p = (params_json && *params_json) ? params_json : "{}";
    bus_op_t *o = NULL;
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && strcmp(s_ops[i].name, op) == 0) { o = &s_ops[i]; break; }
    }
    if (o) {
        if (o->mod == pex_self()) return PEX_EINVAL;
        reply[0] = '\0';
        int r = (int)(uint32_t)pex_call(o->mod, (uint32_t)(uintptr_t)o->fn, (uint32_t)(uintptr_t)o->arg,
                                        (uint32_t)(uintptr_t)p, (uint32_t)(uintptr_t)reply,
                                        (uint32_t)(cap - 1u));
        if (r >= 0) {
            if ((size_t)r >= cap) r = (int)(cap - 1u);
            reply[r] = '\0';
        } else {
            reply[cap - 1u] = '\0';
        }
        return r;
    }
    if (s_builtin_hook) {
        reply[0] = '\0';
        int r = s_builtin_hook(op, p, reply, cap);
        if (r >= 0) {
            if ((size_t)r >= cap) r = (int)(cap - 1u);
            reply[r] = '\0';
        } else {
            reply[cap - 1u] = '\0';
        }
        return r;
    }
    return PEX_ENOENT;
}

static int bus_file_read(void *ctx, uint32_t off, void *dst, uint32_t n) {
    return fs_pread(*(fs_rd_t **)ctx, off, dst, n);
}

int pex_bus_mod_launch(const char *name, const char *cfg_json) {
    if (!name || !*name) return PEX_EINVAL;
    pex_mod_t *self = pex_self();
    if (self && strcmp(pex_name(self), name) == 0) return PEX_OK;

    const char *cfg = (cfg_json && cfg_json[0]) ? cfg_json : NULL;
    pex_mod_t *m = pex_find(name);
    if (m) {
        pex_info_t in;
        if (pex_info(m, &in) != PEX_OK) return PEX_EIO;
        if (in.state == PEX_ST_RUNNING || in.tasks > 0) return PEX_OK;
        if (!(in.flags & PEX_F_APP)) return PEX_ENOENT;
        int rc = pex_start(m, cfg);
        if (rc == PEX_OK) {
            char ev[96];
            snprintf(ev, sizeof ev, "{\"reason\":\"start\",\"name\":\"%.32s\"}", name);
            http_api_emit("pex.changed", ev);
        }
        return rc == PEX_OK ? PEX_OK : PEX_EIO;
    }

    int lerr = 0;
    pex_load_opts_t opt = { .name = name };
    if (pex_installed_find(name, NULL) >= 0) {
        m = pex_load_installed(name, &opt, &lerr);
        if (!m) return lerr < 0 ? lerr : PEX_EIO;
    } else {
        char path[64];
        snprintf(path, sizeof path, "pex/%s." BTGW_PEX_ARCH ".pex", name);
        uint32_t sz = 0;
        fs_rd_t *rd = fs_open_read(path, &sz);
        if (!rd) return PEX_ENOENT;
        fs_rd_t *slot = rd;
        pex_reader_t reader = { bus_file_read, &slot, sz };
        m = pex_load(&reader, &opt, &lerr);
        fs_close_read(rd);
        if (!m) return lerr < 0 ? lerr : PEX_EIO;
    }

    pex_info_t in;
    if (pex_info(m, &in) != PEX_OK) return PEX_EIO;
    if (!(in.flags & PEX_F_APP)) return PEX_ENOENT;
    int rc = pex_start(m, cfg);
    if (rc == PEX_OK) {
        char ev[96];
        snprintf(ev, sizeof ev, "{\"reason\":\"start\",\"name\":\"%.32s\"}", name);
        http_api_emit("pex.changed", ev);
    }
    return rc == PEX_OK ? PEX_OK : PEX_EIO;
}

int pex_bus_mod_stop(const char *name, int unload) {
    if (!name || !*name) return PEX_EINVAL;
    pex_mod_t *m = pex_find(name);
    if (!m) return PEX_ENOENT;
    if (m == pex_self()) return PEX_EINVAL;
    int rc = pex_stop(m);
    if (rc != PEX_OK && rc != PEX_ESTATE) return rc;
    if (unload) {
        int urc = pex_unload(m);
        if (urc != PEX_OK) return urc;
    }
    char ev[96];
    snprintf(ev, sizeof ev, "{\"reason\":\"%s\",\"name\":\"%.32s\"}", unload ? "unload" : "stop", name);
    http_api_emit("pex.changed", ev);
    return PEX_OK;
}

int pex_bus_mod_state(const char *name, char *state_out, size_t cap) {
    if (!name || !*name || !state_out || cap < 2u) return PEX_EINVAL;
    pex_mod_t *m = pex_find(name);
    if (m) {
        pex_info_t in;
        if (pex_info(m, &in) != PEX_OK) return PEX_EIO;
        const char *st = "loaded";
        switch (in.state) {
            case PEX_ST_RUNNING: st = "running"; break;
            case PEX_ST_STOPPED: st = "stopped"; break;
            case PEX_ST_EXITED:  st = "exited";  break;
            case PEX_ST_FAULTED: st = "faulted"; break;
            default:             st = "loaded";  break;
        }
        snprintf(state_out, cap, "%s", st);
        return PEX_OK;
    }
    if (pex_installed_find(name, NULL) >= 0) {
        snprintf(state_out, cap, "installed");
        return PEX_OK;
    }
    char path[64];
    snprintf(path, sizeof path, "pex/%s." BTGW_PEX_ARCH ".pex", name);
    if (fs_stat(path, NULL)) {
        snprintf(state_out, cap, "installed");
        return PEX_OK;
    }
    state_out[0] = '\0';
    return PEX_ENOENT;
}

int pex_bus_mod_installed(char *json_out, size_t cap) {
    if (!json_out || cap < 4u) return PEX_EINVAL;
    if (pex_installed_json(json_out, cap) < 0) {
        snprintf(json_out, cap, "{\"installed\":[]}");
        return (int)strlen(json_out);
    }
    return (int)strlen(json_out);
}

int pex_bus_stream_reg(const char *name, const pex_stream_ops_t *ops, void *arg) {
    pex_mod_t *m = pex_self();
    if (!name || !ops || !ops->begin || !ops->data || !ops->poll || !valid_name(name)) {
        return PEX_EINVAL;
    }
    bus_stream_t *free_slot = NULL;
    for (int i = 0; i < BUS_STREAMS; i++) {
        if (s_streams[i].mod && strcmp(s_streams[i].name, name) == 0) {
            if (s_streams[i].mod != m) return PEX_EEXIST;
            if (s_streams[i].active) return PEX_EBUSY;
            s_streams[i].ops = *ops;
            s_streams[i].arg = arg;
            return PEX_OK;
        }
        if (!s_streams[i].mod && !free_slot) free_slot = &s_streams[i];
    }
    if (!free_slot) return PEX_ENOMEM;
    snprintf(free_slot->name, sizeof free_slot->name, "%s", name);
    free_slot->mod    = m;
    free_slot->ops    = *ops;
    free_slot->arg    = arg;
    free_slot->active = false;
    return PEX_OK;
}

int pex_bus_stream_unreg(const char *name) {
    pex_mod_t *m = pex_self();
    if (!name) return PEX_EINVAL;
    for (int i = 0; i < BUS_STREAMS; i++) {
        if (s_streams[i].mod == m && strcmp(s_streams[i].name, name) == 0) {
            memset(&s_streams[i], 0, sizeof s_streams[i]);
            return PEX_OK;
        }
    }
    return PEX_ENOENT;
}

bool pex_bus_stream_find(const char *name) {
    if (!name || !*name) return false;
    pex_host_lock();
    bool found = false;
    for (int i = 0; i < BUS_STREAMS; i++) {
        if (s_streams[i].mod && strcmp(s_streams[i].name, name) == 0) {
            found = true;
            break;
        }
    }
    pex_host_unlock();
    return found;
}

int pex_bus_stream_begin(const char *name, const char *query, uint32_t content_len) {
    if (!name || !*name) return PEX_EINVAL;
    pex_host_lock();
    int rc = PEX_ENOENT;
    for (int i = 0; i < BUS_STREAMS; i++) {
        if (s_streams[i].mod && strcmp(s_streams[i].name, name) == 0) {
            if (s_streams[i].active) { rc = PEX_EBUSY; break; }
            const char *q = query ? query : "";
            int r = (int)(uint32_t)pex_call(s_streams[i].mod,
                                            (uint32_t)(uintptr_t)s_streams[i].ops.begin,
                                            (uint32_t)(uintptr_t)s_streams[i].arg,
                                            (uint32_t)(uintptr_t)q, content_len, 0u);
            if (r < 0) { rc = r; break; }
            s_streams[i].active = true;
            rc = i;
            break;
        }
    }
    pex_host_unlock();
    return rc;
}

int pex_bus_stream_data(int handle, const uint8_t *buf, uint32_t len) {
    pex_host_lock();
    if (handle < 0 || handle >= BUS_STREAMS || !s_streams[handle].mod || !s_streams[handle].active) {
        pex_host_unlock();
        return PEX_ESTATE;
    }
    int r = (int)(uint32_t)pex_call(s_streams[handle].mod,
                                    (uint32_t)(uintptr_t)s_streams[handle].ops.data,
                                    (uint32_t)(uintptr_t)s_streams[handle].arg,
                                    (uint32_t)(uintptr_t)buf, len, 0u);
    pex_host_unlock();
    return r;
}

int pex_bus_stream_poll(int handle, int eof, char *reply, size_t cap) {
    pex_host_lock();
    if (handle < 0 || handle >= BUS_STREAMS || !s_streams[handle].mod || !s_streams[handle].active) {
        pex_host_unlock();
        return PEX_ESTATE;
    }
    if (reply && cap > 0u) reply[0] = '\0';
    int r = (int)(uint32_t)pex_call(s_streams[handle].mod,
                                    (uint32_t)(uintptr_t)s_streams[handle].ops.poll,
                                    (uint32_t)(uintptr_t)s_streams[handle].arg,
                                    (uint32_t)eof, (uint32_t)(uintptr_t)reply,
                                    (uint32_t)(cap > 0u ? cap - 1u : 0u));
    if (r != PEX_EPENDING) {
        s_streams[handle].active = false;
        if (reply && cap > 0u) {
            size_t end = (r >= 0 && (size_t)r < cap) ? (size_t)r : (cap - 1u);
            reply[end] = '\0';
        }
    }
    pex_host_unlock();
    return r;
}

void pex_bus_stream_abort(int handle) {
    pex_host_lock();
    if (handle >= 0 && handle < BUS_STREAMS && s_streams[handle].mod) {
        if (s_streams[handle].active && s_streams[handle].ops.abort) {
            (void)pex_call(s_streams[handle].mod,
                           (uint32_t)(uintptr_t)s_streams[handle].ops.abort,
                           (uint32_t)(uintptr_t)s_streams[handle].arg, 0u, 0u, 0u);
        }
        s_streams[handle].active = false;
    }
    pex_host_unlock();
}

int pex_bus_stream_dispatch(const char *name, const char *query, uint32_t content_len,
                            pex_stream_read_fn read_fn, void *read_ctx,
                            char *reply, size_t cap) {
    if (!name || !*name || !read_fn) return PEX_EINVAL;
    if (reply && cap > 0u) reply[0] = '\0';

    int h = pex_bus_stream_begin(name, query, content_len);
    if (h < 0) return h;

    uint8_t stack_chunk[1024];
    uint8_t *heap_chunk = (uint8_t *)malloc(4096u);
    uint8_t *chunk = heap_chunk ? heap_chunk : stack_chunk;
    size_t chunk_cap = heap_chunk ? 4096u : sizeof stack_chunk;

    uint32_t rem = content_len;
    uint32_t idle_spins = 0u;
    while (rem > 0u) {
        size_t want = rem > chunk_cap ? chunk_cap : (size_t)rem;
        int got = read_fn(read_ctx, chunk, want);
        if (got < 0) {
            free(heap_chunk);
            pex_bus_stream_abort(h);
            return PEX_EIO;
        }
        if (got == 0) break;
        rem -= (uint32_t)got;

        size_t off = 0u;
        while (off < (size_t)got) {
            int acc = pex_bus_stream_data(h, chunk + off, (uint32_t)((size_t)got - off));
            if (acc < 0) {
                free(heap_chunk);
                pex_bus_stream_abort(h);
                return acc;
            }
            if (acc > 0) {
                off += (size_t)acc;
                idle_spins = 0u;
            } else {
                int pr = pex_bus_stream_poll(h, 0, reply, cap);
                if (pr != PEX_EPENDING) {
                    free(heap_chunk);
                    return pr;
                }
                /* Sub-millisecond yield instead of a 10 ms FreeRTOS tick stall
                 * (FREERTOS_HZ=100), periodically sleeping 1 tick for IDLE WDT. */
                if (++idle_spins >= 20u) {
                    idle_spins = 0u;
                    vTaskDelay(1);
                } else {
                    esp_rom_delay_us(250u);
                    taskYIELD();
                }
            }
        }
        /* Drive async target programming without stalling TCP draining. */
        int pr = pex_bus_stream_poll(h, 0, reply, cap);
        if (pr != PEX_EPENDING) {
            free(heap_chunk);
            return pr;
        }
    }
    free(heap_chunk);

    idle_spins = 0u;
    for (;;) {
        int pr = pex_bus_stream_poll(h, 1, reply, cap);
        if (pr != PEX_EPENDING) return pr;
        if (++idle_spins >= 20u) {
            idle_spins = 0u;
            vTaskDelay(1);
        } else {
            esp_rom_delay_us(250u);
            taskYIELD();
        }
    }
}

bool pex_bus_has(const char *name) {
    if (!name || !*name) return false;
    pex_host_lock();
    bool found = false;
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && strcmp(s_ops[i].name, name) == 0) { found = true; break; }
    }
    pex_host_unlock();
    return found;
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

/* ---- registration, stop, and unload --------------------------------------- */

void pex_esp_groups_register(void) {
    psram_esp_init();
    const pex_group_t *g[] = {
        &pex_group_sys,
        &pex_group_bus,
        &pex_group_codec,
        &pex_group_fs,
        &pex_group_ui,
        &pex_group_gpio,
        &pex_group_psram,
#if CONFIG_BTGW_PEX_USB
        &pex_group_usb,
#endif
    };
    for (size_t i = 0; i < sizeof g / sizeof g[0]; i++) {
        if (pex_register_group(g[i]) != PEX_OK) {
            ESP_LOGE("pex", "group %s (%u): %s", g[i]->name ? g[i]->name : "?",
                     (unsigned)g[i]->id, pex_errmsg());
        }
    }
}

void pex_esp_stop(pex_mod_t *m) {
    pex_esp_ui_unload(m);
#if CONFIG_BTGW_PEX_USB
    pex_esp_usb_unload(m);
#endif
}

void pex_esp_unload(pex_mod_t *m) {
    pex_scan_sched_unload(m);
    ble_pex_unload(m);
    pex_esp_gpio_unload(m);
    pex_esp_fs_unload(m);
    pex_esp_ui_unload(m);
#if CONFIG_BTGW_PEX_USB
    pex_esp_usb_unload(m);
#endif
    psram_esp_free_owner(m);
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && s_ops[i].mod == m) memset(&s_ops[i], 0, sizeof s_ops[i]);
    }
    for (int i = 0; i < BUS_STREAMS; i++) {
        if (s_streams[i].mod == m) memset(&s_streams[i], 0, sizeof s_streams[i]);
    }
    for (int i = 0; i < (int)PIPE_PEX_SLOTS; i++) {
        if (s_cat_mod[i] == m) {
            s_cat_mod[i] = NULL;
            pipe_catalog_unregister_mod(i);
            http_api_rebind_all_subs();
        }
    }
}

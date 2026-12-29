/*
 * The bus group: native modules serve the web UI. An op a module registers
 * is found after the built-in ones (ops_lookup) and before Lua's (api.c:
 * pex_gw_dispatch ahead of lbind_dispatch); it replies synchronously -- a
 * long job replies {"pending":...} and reports completion with an event,
 * exactly as the built-in ops do.
 */
#include <stdio.h>
#include <string.h>
#include "autoconf.h"
#include "pex/pex_gw.h"
#include "api/api.h"
#include "api/ops.h"
#include "api/pipe_sub.h"
#if CONFIG_RADIO_ESP_C6
#include "net/esp_c6_spi.h"
#endif

#define BUS_OPS 32
typedef struct { char name[40]; pex_mod_t *mod; pex_op_fn fn; void *arg; } bus_op_t;
static bus_op_t s_ops[BUS_OPS];
static pex_mod_t *s_cat_mod[PIPE_PEX_SLOTS];

static int mod_ensure_cat_slot(pex_mod_t *m) {
    if (!m) { return -1; }
    for (int i = 0; i < (int)PIPE_PEX_SLOTS; i++) {
        if (s_cat_mod[i] == m) { return i; }
    }
    int slot = pipe_catalog_register_mod(pex_name(m));
    if (slot >= 0) {
        s_cat_mod[slot] = m;
        api_rebind_all_subs();
    }
    return slot;
}

#define BUS_STREAMS 8
typedef struct {
    char             name[40];
    pex_mod_t       *mod;
    pex_stream_ops_t ops;
    void            *arg;
    bool             active;
} bus_stream_t;
static bus_stream_t s_streams[BUS_STREAMS];

static bool valid_name(const char *n) {
    const char *dot = strchr(n, '.');
    if (!dot || dot == n || !dot[1] || strlen(n) >= sizeof s_ops[0].name) { return false; }
    for (const char *p = n; *p; p++) {
        if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '.')) { return false; }
    }
    return strncmp(n, "pex.", 4) != 0;
}

int pex_bus_op(const char *name, pex_op_fn fn, void *arg) {
    pex_mod_t *m = pex_self();
    if (!name || !fn || !valid_name(name)) { return PEX_EINVAL; }
    if (ops_lookup(name)) { return PEX_EEXIST; }          /* never shadow a built-in */
    bus_op_t *free_slot = NULL;
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && strcmp(s_ops[i].name, name) == 0) {
            if (s_ops[i].mod != m) { return PEX_EEXIST; }
            s_ops[i].fn = fn;
            s_ops[i].arg = arg;
            return PEX_OK;
        }
        if (!s_ops[i].fn && !free_slot) { free_slot = &s_ops[i]; }
    }
    if (!free_slot) { return PEX_ENOMEM; }
    snprintf(free_slot->name, sizeof free_slot->name, "%s", name);
    free_slot->mod = m;
    free_slot->fn = fn;
    free_slot->arg = arg;
    (void)mod_ensure_cat_slot(m);
    return PEX_OK;
}

int pex_bus_op_remove(const char *name) {
    pex_mod_t *m = pex_self();
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && strcmp(s_ops[i].name, name) == 0 && s_ops[i].mod == m) {
            memset(&s_ops[i], 0, sizeof s_ops[i]);
            return PEX_OK;
        }
    }
    return PEX_ENOENT;
}

int pex_bus_declare_events(const pex_ev_desc_t *evs, uint32_t count) {
    pex_mod_t *m = pex_self();
    if (!m || (!evs && count > 0u)) { return PEX_EINVAL; }
    int slot = mod_ensure_cat_slot(m);
    if (slot < 0) { return PEX_ENOMEM; }
    if (count > PIPE_PEX_EV_MAX) { count = PIPE_PEX_EV_MAX; }
    for (uint32_t i = 0; i < count; i++) {
        if (!evs[i].topic || !evs[i].topic[0]) { continue; }
        pipe_rate_t r = (evs[i].rate <= (uint8_t)PIPE_RATE_BURST)
            ? (pipe_rate_t)evs[i].rate : PIPE_RATE_MED;
        (void)pipe_catalog_declare_event(slot, evs[i].topic, r);
    }
    api_rebind_all_subs();
    return PEX_OK;
}

uint64_t pex_bus_caller(void) {
    return pipe_ref_pack(api_current_pipe());
}

int32_t pex_bus_caller_id(void) {
    return (int32_t)api_current_rpc_id();
}

int pex_bus_emit_to(uint64_t caller, int32_t rid, const char *topic, const char *json) {
    if (!topic || !*topic) { return PEX_EINVAL; }
    pipe_ref_t ref = pipe_ref_unpack(caller);
    if (!pipe_ref_valid(ref)) { return PEX_ENOENT; }
    return api_emit_to(ref, (long)rid, topic, json && *json ? json : "null")
        ? PEX_OK : PEX_ENOENT;
}

int pex_bus_has_subs(const char *topic) {
    pex_mod_t *m = pex_self();
    if (!m) { return 0; }
    int slot = mod_ensure_cat_slot(m);
    if (slot < 0) { return 0; }
    int ev_id = -1;
    if (topic && *topic) {
        ev_id = pipe_catalog_resolve_emit(slot, topic, &slot, NULL);
    }
    return api_any_wants_pex(slot, ev_id) ? 1 : 0;
}

int pex_bus_emit(const char *topic, const char *json) {
    if (!topic || !*topic) { return PEX_EINVAL; }
    pex_mod_t *m = pex_self();
    if (m) {
        int slot = mod_ensure_cat_slot(m);
        if (slot < 0) { return PEX_OK; }
        pipe_rate_t rate = PIPE_RATE_MED;
        int ev_id = pipe_catalog_resolve_emit(slot, topic, &slot, &rate);
        int drops = api_emit_pex_status(slot, ev_id, rate, topic, json && *json ? json : "null");
        return drops > 0 ? PEX_ENOSPC : PEX_OK;
    }
    int drops = api_emit_status(topic, json && *json ? json : "null");
    return drops > 0 ? PEX_ENOSPC : PEX_OK;
}

int pex_bus_call(const char *op, const char *params_json, char *reply, size_t cap) {
    if (!op || !*op || !reply || cap < 2u) { return PEX_EINVAL; }
    bus_op_t *o = NULL;
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && strcmp(s_ops[i].name, op) == 0) { o = &s_ops[i]; break; }
    }
    if (!o) {
        if (strcmp(op, "ui.reload") == 0) {
            return pex_gw_ui_reload_call(params_json, reply, cap);
        }
#if CONFIG_RADIO_ESP_C6
        if (strcmp(op, "c6.quiesce") == 0) {
            bool hold = false;
            if (params_json) { (void)api_json_bool(params_json, "hold", &hold); }
            if (!esp_c6_spi_quiesce_owned(hold, pex_self())) { return PEX_EBUSY; }
            int n = snprintf(reply, cap, "{\"quiesced\":%s}",
                             esp_c6_spi_is_quiesced() ? "true" : "false");
            return (n < 0) ? PEX_EINVAL : ((size_t)n < cap ? n : (int)(cap - 1u));
        }
        if (strcmp(op, "c6.health") == 0) {
            return (int)esp_c6_spi_health_json(reply, cap);
        }
#endif
        return PEX_ENOENT;
    }
    if (o->mod == pex_self()) { return PEX_EINVAL; }
    const char *p = (params_json && *params_json) ? params_json : "{}";
    reply[0] = 0;
    int r = (int)(uint32_t)pex_call(o->mod, (uint32_t)(uintptr_t)o->fn, (uint32_t)(uintptr_t)o->arg,
                                    (uint32_t)(uintptr_t)p, (uint32_t)(uintptr_t)reply, (uint32_t)(cap - 1u));
    if (r >= 0) {
        if ((size_t)r >= cap) { r = (int)(cap - 1u); }
        reply[r] = 0;
    } else {
        reply[cap - 1u] = 0;
    }
    return r;
}

int pex_bus_mod_launch(const char *name, const char *cfg_json) {
    if (!name || !*name) { return PEX_EINVAL; }
    pex_mod_t *self = pex_self();
    if (self && strcmp(pex_name(self), name) == 0) { return PEX_OK; }
    int rc = pex_gw_launch_one(name, NULL, cfg_json);
    if (rc == 0 || rc == 1) { return PEX_OK; }
    if (rc == 2) { return PEX_ENOENT; }
    return PEX_EIO;
}

int pex_bus_mod_stop(const char *name, int unload) {
    if (!name || !*name) { return PEX_EINVAL; }
    pex_mod_t *m = pex_find(name);
    if (!m) { return PEX_ENOENT; }
    if (m == pex_self()) { return PEX_EINVAL; }
    int rc = pex_stop(m);
    if (rc != PEX_OK && rc != PEX_ESTATE) { return rc; }
    if (unload) {
        int urc = pex_unload(m);
        if (urc != PEX_OK) { return urc; }
    }
    return PEX_OK;
}

int pex_bus_mod_state(const char *name, char *state_out, size_t cap) {
    if (!name || !*name || !state_out || cap < 2u) { return PEX_EINVAL; }
    pex_mod_t *m = pex_find(name);
    if (m) {
        pex_info_t in;
        if (pex_info(m, &in) != PEX_OK) { return PEX_EIO; }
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
    char path[128];
    if (pex_gw_find(name, path, sizeof path)) {
        snprintf(state_out, cap, "installed");
        return PEX_OK;
    }
    state_out[0] = 0;
    return PEX_ENOENT;
}

int pex_bus_mod_installed(char *json_out, size_t cap) {
    if (!json_out || cap < 4u) { return PEX_EINVAL; }
    if (pex_installed_json(json_out, cap) < 0) {
        snprintf(json_out, cap, "{\"installed\":[]}");
        return (int)strlen(json_out);
    }
    return (int)strlen(json_out);
}

bool pex_gw_bus_has(const char *name) {
    if (!name || !*name) { return false; }
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && strcmp(s_ops[i].name, name) == 0) { return true; }
    }
    return false;
}

int pex_bus_stream_reg(const char *name, const pex_stream_ops_t *ops, void *arg) {
    pex_mod_t *m = pex_self();
    if (!name || !ops || !ops->begin || !ops->data || !ops->poll || !valid_name(name)) {
        return PEX_EINVAL;
    }
    bus_stream_t *free_slot = NULL;
    for (int i = 0; i < BUS_STREAMS; i++) {
        if (s_streams[i].mod && strcmp(s_streams[i].name, name) == 0) {
            if (s_streams[i].mod != m) { return PEX_EEXIST; }
            if (s_streams[i].active) { return PEX_EBUSY; }
            s_streams[i].ops = *ops;
            s_streams[i].arg = arg;
            return PEX_OK;
        }
        if (!s_streams[i].mod && !free_slot) { free_slot = &s_streams[i]; }
    }
    if (!free_slot) { return PEX_ENOMEM; }
    snprintf(free_slot->name, sizeof free_slot->name, "%s", name);
    free_slot->mod = m;
    free_slot->ops = *ops;
    free_slot->arg = arg;
    free_slot->active = false;
    return PEX_OK;
}

int pex_bus_stream_unreg(const char *name) {
    pex_mod_t *m = pex_self();
    if (!name) { return PEX_EINVAL; }
    for (int i = 0; i < BUS_STREAMS; i++) {
        if (s_streams[i].mod == m && strcmp(s_streams[i].name, name) == 0) {
            memset(&s_streams[i], 0, sizeof s_streams[i]);
            return PEX_OK;
        }
    }
    return PEX_ENOENT;
}

int pex_gw_stream_begin(const char *name, const char *query, uint32_t content_len) {
    if (!name || !*name) { return PEX_EINVAL; }
    for (int i = 0; i < BUS_STREAMS; i++) {
        if (s_streams[i].mod && strcmp(s_streams[i].name, name) == 0) {
            if (s_streams[i].active) { return PEX_EBUSY; }
            const char *q = query ? query : "";
            int r = (int)(uint32_t)pex_call(s_streams[i].mod,
                                            (uint32_t)(uintptr_t)s_streams[i].ops.begin,
                                            (uint32_t)(uintptr_t)s_streams[i].arg,
                                            (uint32_t)(uintptr_t)q, content_len, 0u);
            if (r < 0) { return r; }
            s_streams[i].active = true;
            return i;
        }
    }
    return PEX_ENOENT;
}

int pex_gw_stream_data(int handle, const uint8_t *buf, uint32_t len) {
    if (handle < 0 || handle >= BUS_STREAMS || !s_streams[handle].mod || !s_streams[handle].active) {
        return PEX_ESTATE;
    }
    return (int)(uint32_t)pex_call(s_streams[handle].mod,
                                   (uint32_t)(uintptr_t)s_streams[handle].ops.data,
                                   (uint32_t)(uintptr_t)s_streams[handle].arg,
                                   (uint32_t)(uintptr_t)buf, len, 0u);
}

int pex_gw_stream_poll(int handle, int eof, char *reply, size_t cap) {
    if (handle < 0 || handle >= BUS_STREAMS || !s_streams[handle].mod || !s_streams[handle].active) {
        return PEX_ESTATE;
    }
    if (reply && cap > 0) { reply[0] = 0; }
    int r = (int)(uint32_t)pex_call(s_streams[handle].mod,
                                    (uint32_t)(uintptr_t)s_streams[handle].ops.poll,
                                    (uint32_t)(uintptr_t)s_streams[handle].arg,
                                    (uint32_t)eof, (uint32_t)(uintptr_t)reply,
                                    (uint32_t)(cap > 0 ? cap - 1u : 0u));
    if (r != PEX_EPENDING) {
        s_streams[handle].active = false;
        if (reply && cap > 0) {
            size_t end = (r >= 0 && (size_t)r < cap) ? (size_t)r : (cap - 1u);
            reply[end] = 0;
        }
    }
    return r;
}

void pex_gw_stream_abort(int handle) {
    if (handle < 0 || handle >= BUS_STREAMS || !s_streams[handle].mod) { return; }
    if (s_streams[handle].active && s_streams[handle].ops.abort) {
        (void)pex_call(s_streams[handle].mod,
                       (uint32_t)(uintptr_t)s_streams[handle].ops.abort,
                       (uint32_t)(uintptr_t)s_streams[handle].arg, 0u, 0u, 0u);
    }
    s_streams[handle].active = false;
}

void pex_gw_bus_unload(pex_mod_t *m) {
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && s_ops[i].mod == m) { memset(&s_ops[i], 0, sizeof s_ops[i]); }
    }
    for (int i = 0; i < BUS_STREAMS; i++) {
        if (s_streams[i].mod == m) { memset(&s_streams[i], 0, sizeof s_streams[i]); }
    }
    for (int i = 0; i < (int)PIPE_PEX_SLOTS; i++) {
        if (s_cat_mod[i] == m) {
            s_cat_mod[i] = NULL;
            pipe_catalog_unregister_mod(i);
            api_rebind_all_subs();
        }
    }
}

size_t pex_gw_bus_ops_json(char *dst, size_t cap) {
    size_t n = (size_t)snprintf(dst, cap, "[");
    bool first = true;
    for (int i = 0; i < BUS_OPS && n < cap; i++) {
        if (!s_ops[i].fn) { continue; }
        n += (size_t)snprintf(dst + n, cap - n, "%s{\"op\":\"%s\",\"module\":\"%s\"}", first ? "" : ",", s_ops[i].name,
                              pex_name(s_ops[i].mod));
        first = false;
    }
    if (n < cap) { n += (size_t)snprintf(dst + n, cap - n, "]"); }
    return n;
}

bool pex_gw_dispatch(const char *name, const char *params, api_reply_fn reply, void *ctx, long id) {
    bus_op_t *o = NULL;
    for (int i = 0; i < BUS_OPS; i++) {
        if (s_ops[i].fn && strcmp(s_ops[i].name, name) == 0) { o = &s_ops[i]; break; }
    }
    if (!o) { return false; }
    /* the params value alone, NUL-terminated (the request envelope follows it) */
    size_t pl = 0;
    const char *pv = pex_json_find(params, "", &pl);
    char *buf = api_scratch();
    size_t cap = api_scratch_size();
    size_t pcap = cap / 4;
    if (!pv || pl >= pcap) { pv = "{}"; pl = 2; }
    memcpy(buf, pv, pl);
    buf[pl] = 0;
    char *out = buf + pcap;
    out[0] = 0;
    int r = (int)(uint32_t)pex_call(o->mod, (uint32_t)(uintptr_t)o->fn, (uint32_t)(uintptr_t)o->arg,
                                    (uint32_t)(uintptr_t)buf, (uint32_t)(uintptr_t)out, (uint32_t)(cap - pcap - 1));
    if (r < 0) {
        out[cap - pcap - 1] = 0;
        api_reply_err(reply, ctx, id, r == PEX_EFAULT ? "module_faulted" : pex_strerror(r), out[0] ? out : pex_strerror(r));
        return true;
    }
    if ((size_t)r >= cap - pcap || r == 0) {
        api_reply_err(reply, ctx, id, "bad_reply", "the module's op returned no JSON or too much");
        return true;
    }
    out[r] = 0;
    api_reply_ok(reply, ctx, id, out);
    return true;
}

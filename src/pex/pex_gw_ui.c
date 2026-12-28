/*
 * The ui group and the ui.list op. The table lives in pex_ui_tab.c.
 * Nothing here logs: a refusal is the return code, and the event is the
 * only thing a browser sees.
 */
#include "pex/pex_gw.h"

#include <stdio.h>
#include <string.h>

#include "api/ops.h"
#include "fs/fs.h"
#include "pex/pex_ui_tab.h"

static const char *mod_name(void) {
    pex_mod_t *m = pex_self();
    if (!m) { return NULL; }
    pex_info_t in;
    if (pex_info(m, &in) != PEX_OK || !in.name || !in.name[0]) { return NULL; }
    return in.name;
}

static void emit(const char *topic, const char *json, void *ctx) {
    (void)ctx;
    api_emit(topic, json);
}

int pex_ui_register(const char *id, const char *title, const char *entry) {
    const char *name = mod_name();
    if (!name) { return PEX_EINVAL; }
    return pex_ui_tab_register(name, id, title, entry, emit, NULL);
}

int pex_ui_unregister(const char *id) {
    const char *name = mod_name();
    if (!name) { return PEX_EINVAL; }
    return pex_ui_tab_unregister(name, id, emit, NULL);
}

void pex_gw_ui_release(pex_mod_t *m) {
    pex_info_t in;
    if (!m || pex_info(m, &in) != PEX_OK || !in.name || !in.name[0]) { return; }
    pex_ui_tab_release(in.name, emit, NULL);
}

void pex_gw_ui_notify_path(const char *path, const char *reason) {
    (void)pex_ui_tab_notify_path(path, reason, emit, NULL);
}

int pex_gw_ui_reload_call(const char *params_json, char *reply, size_t cap) {
    if (pex_ui_tab_reload_op(params_json, reply, cap, emit, NULL) != 0) {
        return PEX_EINVAL;
    }
    return (int)strlen(reply);
}

static void op_ui_list(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    char *b = api_scratch();
    if (pex_ui_tab_list_json(b, api_scratch_size()) != 0) {
        api_reply_err(reply, ctx, id, "internal", "ui list does not fit");
        return;
    }
    api_reply_ok(reply, ctx, id, b);
}

static void op_ui_reload(const char *params, api_reply_fn reply, void *ctx, long id) {
    char *b = api_scratch();
    if (pex_ui_tab_reload_op(params, b, api_scratch_size(), emit, NULL) != 0) {
        api_reply_err(reply, ctx, id, "bad_request", "invalid ui.reload params");
        return;
    }
    api_reply_ok(reply, ctx, id, b);
}

typedef struct {
    void (*cb)(const char *id, void *cb_ctx);
    void *cb_ctx;
} gw_ui_dir_ctx_t;

static void gw_ui_walk_cb(const char *name, bool is_dir, size_t size, void *ctx) {
    (void)size;
    gw_ui_dir_ctx_t *c = (gw_ui_dir_ctx_t *)ctx;
    if (is_dir && name && name[0] && c && c->cb) {
        c->cb(name, c->cb_ctx);
    }
}

static void gw_list_ui_dirs(void (*cb)(const char *id, void *cb_ctx), void *cb_ctx, void *ctx) {
    (void)ctx;
    gw_ui_dir_ctx_t w = { cb, cb_ctx };
    (void)fs_walk("js/pexui", gw_ui_walk_cb, &w);
}

static int gw_ui_entry_exists(const char *id, void *ctx) {
    (void)ctx;
    char p[80];
    int n = snprintf(p, sizeof p, "js/pexui/%s/index.js", id);
    if (n <= 0 || (size_t)n >= sizeof p) { return 0; }
    if (fs_stat(p, NULL)) { return 1; }
    n = snprintf(p, sizeof p, "js/pexui/%s/index.js.gz", id);
    return (n > 0 && (size_t)n < sizeof p && fs_stat(p, NULL)) ? 1 : 0;
}

static const char *gw_probe_one_module(const char *mod_name) {
    if (!mod_name || !mod_name[0]) { return NULL; }
    pex_mod_t *m = pex_find(mod_name);
    if (m) {
        pex_info_t in;
        if (pex_info(m, &in) == PEX_OK) {
            return (in.state == PEX_ST_RUNNING) ? "running" : "loaded";
        }
        return "loaded";
    }
    if (pex_installed_find(mod_name, NULL) >= 0) { return "installed"; }
    char p[80];
    if (pex_gw_find(mod_name, p, sizeof p) != 0) { return "installed"; }
    return NULL;
}

static const char *gw_probe_module(const char *name, int is_window_id,
                                   char *resolved_mod, size_t mod_cap, void *ctx) {
    (void)ctx;
    if (!name || !name[0]) { return "missing"; }
    if (!is_window_id) {
        const char *st = gw_probe_one_module(name);
        if (resolved_mod && mod_cap) { snprintf(resolved_mod, mod_cap, "%s", name); }
        return st ? st : "missing";
    }
    char cands[6][24];
    int nc = pex_ui_tab_module_candidates(name, cands, 6);
    for (int i = 0; i < nc; i++) {
        const char *st = gw_probe_one_module(cands[i]);
        if (st) {
            if (resolved_mod && mod_cap) { snprintf(resolved_mod, mod_cap, "%s", cands[i]); }
            return st;
        }
    }
    /* Prefix fallback across installed XIP modules (e.g. swd_rtt -> swd_efr32mg21). */
    const char *us = strchr(name, '_');
    if (us && us > name) {
        size_t plen = (size_t)(us - name) + 1; /* include '_' */
        pex_installed_t inst;
        for (int i = 0; pex_installed(i, &inst) == PEX_OK; i++) {
            if (strncmp(inst.name, name, plen) == 0) {
                const char *st = gw_probe_one_module(inst.name);
                if (resolved_mod && mod_cap) { snprintf(resolved_mod, mod_cap, "%s", inst.name); }
                return st ? st : "installed";
            }
        }
    }
    /* Return primary inferred module name even when missing so callers know what is absent. */
    if (resolved_mod && mod_cap && nc > 0) {
        snprintf(resolved_mod, mod_cap, "%s", cands[nc > 1 ? 1 : 0]);
    }
    return "missing";
}

static void op_ui_query(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)pex_gw_ensure();
    char *b = api_scratch();
    pex_ui_probe_t probe = {
        .list_ui_dirs = gw_list_ui_dirs,
        .ui_entry_exists = gw_ui_entry_exists,
        .probe_module = gw_probe_module,
        .ctx = NULL,
    };
    if (pex_ui_tab_query_json(params, &probe, b, api_scratch_size()) != 0) {
        api_reply_err(reply, ctx, id, "internal", "ui query does not fit");
        return;
    }
    api_reply_ok(reply, ctx, id, b);
}

static const op_def_t ui_ops[] = {
    { "ui.list", op_ui_list },
    { "ui.query", op_ui_query },
    { "ui.reload", op_ui_reload },
    { NULL, NULL }
};
static const char *const ui_topics[] = { "ui.added", "ui.removed", "ui.reload", NULL };

const op_module_t op_module_ui = {
    .ns = "ui", .ops = ui_ops, .topics = ui_topics, .init = NULL
};

/*
 * The ui group and the ui.list op. The table lives in pex_ui_tab.c.
 * Nothing here logs: a refusal is the return code, and the event is the
 * only thing a browser sees.
 */
#include "pex/pex_gw.h"

#include <string.h>

#include "api/ops.h"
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

static const op_def_t ui_ops[] = {
    { "ui.list", op_ui_list },
    { "ui.reload", op_ui_reload },
    { NULL, NULL }
};
static const char *const ui_topics[] = { "ui.added", "ui.removed", "ui.reload", NULL };

const op_module_t op_module_ui = {
    .ns = "ui", .ops = ui_ops, .topics = ui_topics, .init = NULL
};

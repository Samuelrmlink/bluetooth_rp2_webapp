#ifndef BTGW_PEX_UI_TAB_H
#define BTGW_PEX_UI_TAB_H
/*
 * The module web-pane table. Strings are copied. The caller emits
 * ui.added and ui.removed. Codes match pex.h: 0, EINVAL -1, ENOMEM -2,
 * ENOENT -11, EEXIST -17.
 */
#include <stddef.h>
#include <stdint.h>

typedef void (*pex_ui_emit_fn)(const char *topic, const char *json, void *ctx);

int pex_ui_tab_register(const char *module, const char *id, const char *title,
                        const char *entry, pex_ui_emit_fn emit, void *ctx);
int pex_ui_tab_unregister(const char *module, const char *id,
                          pex_ui_emit_fn emit, void *ctx);
/* Drop every row this module holds. A second call emits nothing. */
void pex_ui_tab_release(const char *module, pex_ui_emit_fn emit, void *ctx);
/* {"ui":[{id,title,entry,module}, ...]}. 0, or -1 when it does not fit. */
int pex_ui_tab_list_json(char *dst, size_t cap);

/* Classify a board-relative path as a web asset for ui.reload.
 * Returns 1 if it is a web asset (writing scope and optional id), 0 otherwise. */
int pex_ui_tab_classify_path(const char *path, const char **scope_out,
                             char *id_out, size_t id_cap);

/* Emit a ui.reload event with a monotonic revision number (>0). */
uint32_t pex_ui_tab_emit_reload(const char *scope, const char *id,
                                const char *path, const char *reason,
                                pex_ui_emit_fn emit, void *ctx);

/* Classify path and emit ui.reload if it is a web asset. Returns rev or 0. */
uint32_t pex_ui_tab_notify_path(const char *path, const char *reason,
                                pex_ui_emit_fn emit, void *ctx);

/* Handle a ui.reload op: parse optional scope/id/path/reason from params JSON,
 * emit ui.reload, and write the reply JSON into reply. 0 on success, -1 on error. */
int pex_ui_tab_reload_op(const char *params, char *reply, size_t cap,
                         pex_ui_emit_fn emit, void *ctx);

/* Platform probe hooks for ui.query (discovering filesystem js/pexui/<id> entries
 * and probing whether each window's PEX backend module is running, loaded,
 * installed, or missing). Any callback may be NULL. */
typedef struct {
    void (*list_ui_dirs)(void (*cb)(const char *id, void *cb_ctx), void *cb_ctx, void *ctx);
    int  (*ui_entry_exists)(const char *id, void *ctx);
    /* Probe a candidate module name (or window id). Returns "running", "loaded",
     * "installed", or "missing". When matched, writes the resolved module name
     * into resolved_mod (when non-NULL). */
    const char *(*probe_module)(const char *name, int is_window_id,
                                char *resolved_mod, size_t mod_cap, void *ctx);
    void *ctx;
} pex_ui_probe_t;

/* Generate candidate PEX module names for a window id (exact id, underscore
 * prefixes from longest to shortest, and final suffix). Returns count (0..max). */
int pex_ui_tab_module_candidates(const char *id, char out[][24], int max);

/* Handle a ui.query op: returns {"windows":[{id,title,entry,module,registered,
 * ui_present,backend,can_start}, ...]}. Supports optional "id" and "module"
 * filters in params JSON. Returns 0 on success, -1 on buffer overflow. */
int pex_ui_tab_query_json(const char *params, const pex_ui_probe_t *probe,
                          char *dst, size_t cap);

#endif

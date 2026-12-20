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

#endif

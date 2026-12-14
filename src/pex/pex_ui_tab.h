#ifndef BTGW_PEX_UI_TAB_H
#define BTGW_PEX_UI_TAB_H
/*
 * The module web-pane table. Strings are copied. The caller emits
 * ui.added and ui.removed. Codes match pex.h: 0, EINVAL -1, ENOMEM -2,
 * ENOENT -11, EEXIST -17.
 */
#include <stddef.h>

typedef void (*pex_ui_emit_fn)(const char *topic, const char *json, void *ctx);

int pex_ui_tab_register(const char *module, const char *id, const char *title,
                        const char *entry, pex_ui_emit_fn emit, void *ctx);
int pex_ui_tab_unregister(const char *module, const char *id,
                          pex_ui_emit_fn emit, void *ctx);
/* Drop every row this module holds. A second call emits nothing. */
void pex_ui_tab_release(const char *module, pex_ui_emit_fn emit, void *ctx);
/* {"ui":[{id,title,entry,module}, ...]}. 0, or -1 when it does not fit. */
int pex_ui_tab_list_json(char *dst, size_t cap);

#endif

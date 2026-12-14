/*
 * Eight web panes a PEX module can register. The entry path is fixed so a
 * module cannot point the page at js/ext or at a path with "..".
 */
#include "pex/pex_ui_tab.h"

#include <stdio.h>
#include <string.h>

#include "api/api.h"

#define UI_SLOTS 8
#define UI_ID_N 32
#define UI_TITLE_N 49
#define UI_ENTRY_N 64
#define UI_MOD_N 24

#define UI_OK      0
#define UI_EINVAL  (-1)
#define UI_ENOMEM  (-2)
#define UI_ENOENT  (-11)
#define UI_EEXIST  (-17)

typedef struct {
    uint8_t used;
    char id[UI_ID_N];
    char title[UI_TITLE_N];
    char entry[UI_ENTRY_N];
    char module[UI_MOD_N];
} row_t;

static row_t s_row[UI_SLOTS];

static int ident(const char *s, size_t min_n, size_t max_n) {
    if (!s) { return 0; }
    size_t n = strlen(s);
    if (n < min_n || n > max_n) { return 0; }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) { return 0; }
    }
    return 1;
}

static int entry_ok(const char *e) {
    static const char pre[] = "js/pexui/";
    static const char suf[] = "/index.js";
    if (!e) { return 0; }
    size_t n = strlen(e);
    size_t pre_n = sizeof pre - 1;
    size_t suf_n = sizeof suf - 1;
    if (n < pre_n + 1 + suf_n || n >= UI_ENTRY_N) { return 0; }
    if (strncmp(e, pre, pre_n) != 0) { return 0; }
    if (strcmp(e + n - suf_n, suf) != 0) { return 0; }
    size_t name_n = n - pre_n - suf_n;
    char name[33];
    if (name_n < 1 || name_n > 32) { return 0; }
    memcpy(name, e + pre_n, name_n);
    name[name_n] = 0;
    return ident(name, 1, 32);
}

static row_t *find(const char *id) {
    if (!id) { return NULL; }
    for (int i = 0; i < UI_SLOTS; i++) {
        if (s_row[i].used && strcmp(s_row[i].id, id) == 0) { return &s_row[i]; }
    }
    return NULL;
}

static void emit_added(const row_t *r, pex_ui_emit_fn emit, void *ctx) {
    if (!emit) { return; }
    char id[80];
    char title[160];
    char entry[160];
    char mod[64];
    char body[640];
    api_json_escape(id, sizeof id, r->id);
    api_json_escape(title, sizeof title, r->title);
    api_json_escape(entry, sizeof entry, r->entry);
    api_json_escape(mod, sizeof mod, r->module);
    int n = snprintf(body, sizeof body,
                     "{\"id\":\"%s\",\"title\":\"%s\",\"entry\":\"%s\",\"module\":\"%s\"}",
                     id, title, entry, mod);
    if (n > 0 && (size_t)n < sizeof body) { emit("ui.added", body, ctx); }
}

static void emit_removed(const char *id, pex_ui_emit_fn emit, void *ctx) {
    if (!emit) { return; }
    char esc[UI_ID_N * 2];
    char body[96];
    api_json_escape(esc, sizeof esc, id);
    int n = snprintf(body, sizeof body, "{\"id\":\"%s\"}", esc);
    if (n > 0 && (size_t)n < sizeof body) { emit("ui.removed", body, ctx); }
}

int pex_ui_tab_register(const char *module, const char *id, const char *title,
                        const char *entry, pex_ui_emit_fn emit, void *ctx) {
    if (!module || !module[0] || strlen(module) >= UI_MOD_N) { return UI_EINVAL; }
    if (!ident(id, 1, UI_ID_N - 1)) { return UI_EINVAL; }
    if (!title || !title[0] || strlen(title) > 48) { return UI_EINVAL; }
    for (const char *p = title; *p; p++) {
        if ((unsigned char)*p < 0x20) { return UI_EINVAL; }
    }
    if (!entry_ok(entry)) { return UI_EINVAL; }
    row_t *r = find(id);
    if (r && strcmp(r->module, module) != 0) { return UI_EEXIST; }
    if (!r) {
        for (int i = 0; i < UI_SLOTS; i++) {
            if (!s_row[i].used) { r = &s_row[i]; break; }
        }
        if (!r) { return UI_ENOMEM; }
        memset(r, 0, sizeof *r);
        r->used = 1;
        snprintf(r->id, sizeof r->id, "%s", id);
        snprintf(r->module, sizeof r->module, "%s", module);
    }
    snprintf(r->title, sizeof r->title, "%s", title);
    snprintf(r->entry, sizeof r->entry, "%s", entry);
    emit_added(r, emit, ctx);
    return UI_OK;
}

int pex_ui_tab_unregister(const char *module, const char *id,
                          pex_ui_emit_fn emit, void *ctx) {
    if (!module || !module[0]) { return UI_EINVAL; }
    row_t *r = find(id);
    if (!r) { return UI_OK; }
    if (strcmp(r->module, module) != 0) { return UI_ENOENT; }
    char saved[UI_ID_N];
    memcpy(saved, r->id, sizeof saved);
    memset(r, 0, sizeof *r);
    emit_removed(saved, emit, ctx);
    return UI_OK;
}

void pex_ui_tab_release(const char *module, pex_ui_emit_fn emit, void *ctx) {
    if (!module || !module[0]) { return; }
    for (int i = 0; i < UI_SLOTS; i++) {
        if (!s_row[i].used || strcmp(s_row[i].module, module) != 0) { continue; }
        char saved[UI_ID_N];
        memcpy(saved, s_row[i].id, sizeof saved);
        memset(&s_row[i], 0, sizeof s_row[i]);
        emit_removed(saved, emit, ctx);
    }
}

int pex_ui_tab_list_json(char *dst, size_t cap) {
    if (!dst || cap < 8) { return -1; }
    size_t n = 0;
    int wr = snprintf(dst, cap, "{\"ui\":[");
    if (wr < 0 || (size_t)wr >= cap) { return -1; }
    n = (size_t)wr;
    int first = 1;
    for (int i = 0; i < UI_SLOTS; i++) {
        if (!s_row[i].used) { continue; }
        char id[80], title[160], entry[160], mod[64];
        api_json_escape(id, sizeof id, s_row[i].id);
        api_json_escape(title, sizeof title, s_row[i].title);
        api_json_escape(entry, sizeof entry, s_row[i].entry);
        api_json_escape(mod, sizeof mod, s_row[i].module);
        wr = snprintf(dst + n, cap - n,
                      "%s{\"id\":\"%s\",\"title\":\"%s\",\"entry\":\"%s\",\"module\":\"%s\"}",
                      first ? "" : ",", id, title, entry, mod);
        if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
        n += (size_t)wr;
        first = 0;
    }
    wr = snprintf(dst + n, cap - n, "]}");
    if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
    return 0;
}

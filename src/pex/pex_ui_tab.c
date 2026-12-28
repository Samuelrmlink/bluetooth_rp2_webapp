/*
 * Eight web panes a PEX module can register. The entry path is fixed so a
 * module cannot point the page at js/ext or at a path with "..".
 */
#include "pex/pex_ui_tab.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/json_escape.h"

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
static uint32_t s_reload_rev;

static int has_suffix(const char *s, size_t n, const char *suf) {
    size_t k = strlen(suf);
    return n >= k && strcmp(s + n - k, suf) == 0;
}

static int valid_scope(const char *s) {
    if (!s || !s[0]) { return 0; }
    return strcmp(s, "pexui") == 0 || strcmp(s, "ext") == 0 ||
           strcmp(s, "feature") == 0 || strcmp(s, "asset") == 0 ||
           strcmp(s, "core") == 0 || strcmp(s, "all") == 0;
}

static int safe_str(const char *s, size_t max_n) {
    if (!s) { return 1; }
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++, n++) {
        if (*p < 0x20u || n >= max_n) { return 0; }
    }
    return 1;
}

/* Minimal JSON string field extractor (avoids coupling pex_ui_tab to pex_json). */
static int json_str_field(const char *json, const char *key, char *dst, size_t cap) {
    if (!json || !key || !dst || cap == 0) { return 0; }
    dst[0] = 0;
    char pat[32];
    int pn = snprintf(pat, sizeof pat, "\"%s\"", key);
    if (pn <= 0 || (size_t)pn >= sizeof pat) { return 0; }
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        p += (size_t)pn;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; }
        if (*p != ':') { continue; }
        p++;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; }
        if (*p != '"') { return 0; }
        p++;
        size_t o = 0;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) { p++; }
            if (o + 1 < cap) { dst[o++] = *p; }
            p++;
        }
        dst[o] = 0;
        return *p == '"';
    }
    return 0;
}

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
    int existed = (r != NULL);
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
    if (existed) {
        pex_ui_tab_emit_reload("pexui", r->id, r->entry, "register", emit, ctx);
    }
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

int pex_ui_tab_classify_path(const char *path, const char **scope_out,
                             char *id_out, size_t id_cap) {
    if (scope_out) { *scope_out = NULL; }
    if (id_out && id_cap) { id_out[0] = 0; }
    if (!path || !path[0]) { return 0; }
    while (*path == '/') { path++; }
    if (!path[0] || strstr(path, "..") || strstr(path, ".~")) { return 0; }

    size_t n = strlen(path);
    if (strncmp(path, "js/pexui/", 9) == 0) {
        const char *s = path + 9;
        const char *sl = strchr(s, '/');
        size_t kn = sl ? (size_t)(sl - s) : strlen(s);
        if (kn < 1 || kn > 32) { return 0; }
        char name[33];
        memcpy(name, s, kn);
        name[kn] = 0;
        if (!ident(name, 1, 32)) { return 0; }
        if (scope_out) { *scope_out = "pexui"; }
        if (id_out && id_cap) { snprintf(id_out, id_cap, "%s", name); }
        return 1;
    }
    if (strncmp(path, "js/ext/", 7) == 0) {
        const char *s = path + 7;
        const char *sl = strchr(s, '/');
        size_t kn = sl ? (size_t)(sl - s) : strlen(s);
        if (kn < 1 || kn > 32) { return 0; }
        char name[33];
        memcpy(name, s, kn);
        name[kn] = 0;
        if (!ident(name, 1, 32)) { return 0; }
        if (scope_out) { *scope_out = "ext"; }
        if (id_out && id_cap) { snprintf(id_out, id_cap, "%s", name); }
        return 1;
    }
    if (strncmp(path, "p/", 2) == 0) {
        const char *s = path + 2;
        if (strchr(s, '/')) { return 0; }
        size_t sn = strlen(s);
        if (has_suffix(s, sn, ".json.gz")) { sn -= 8; }
        else if (has_suffix(s, sn, ".json")) { sn -= 5; }
        else { return 0; }
        if (sn < 1 || sn > 32) { return 0; }
        char name[33];
        memcpy(name, s, sn);
        name[sn] = 0;
        if (!ident(name, 1, 32)) { return 0; }
        if (scope_out) { *scope_out = "feature"; }
        if (id_out && id_cap) { snprintf(id_out, id_cap, "%s", name); }
        return 1;
    }
    if (strcmp(path, "pack.json") == 0 || strcmp(path, "pack.json.gz") == 0 ||
        strcmp(path, "index.html") == 0 || strcmp(path, "index.html.gz") == 0 ||
        strcmp(path, "features.json") == 0 || strcmp(path, "features.json.gz") == 0 ||
        strncmp(path, "js/", 3) == 0) {
        if (scope_out) { *scope_out = "core"; }
        return 1;
    }
    if (strncmp(path, "css/", 4) == 0) {
        if (scope_out) { *scope_out = "asset"; }
        return 1;
    }
    if (strncmp(path, "cfg/", 4) == 0 || strncmp(path, "pex/", 4) == 0 ||
        strncmp(path, "lua/", 4) == 0 || strncmp(path, "sd/", 3) == 0) {
        return 0;
    }
    if (has_suffix(path, n, ".css") || has_suffix(path, n, ".css.gz") ||
        has_suffix(path, n, ".svg") || has_suffix(path, n, ".svg.gz") ||
        has_suffix(path, n, ".png") || has_suffix(path, n, ".jpg") ||
        has_suffix(path, n, ".jpeg") || has_suffix(path, n, ".webp") ||
        has_suffix(path, n, ".gif") || has_suffix(path, n, ".ico") ||
        has_suffix(path, n, ".woff2")) {
        if (scope_out) { *scope_out = "asset"; }
        return 1;
    }
    return 0;
}

static int format_reload_json(char *dst, size_t cap, const char *scope,
                              const char *id, const char *path,
                              const char *reason, uint32_t rev) {
    char sc[32], eid[80], epath[200], ereas[64];
    api_json_escape(sc, sizeof sc, scope);
    int wr = snprintf(dst, cap, "{\"scope\":\"%s\",\"rev\":%lu", sc, (unsigned long)rev);
    if (wr < 0 || (size_t)wr >= cap) { return -1; }
    size_t n = (size_t)wr;
    if (id && id[0]) {
        api_json_escape(eid, sizeof eid, id);
        wr = snprintf(dst + n, cap - n, ",\"id\":\"%s\"", eid);
        if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
        n += (size_t)wr;
    }
    if (path && path[0]) {
        api_json_escape(epath, sizeof epath, path);
        wr = snprintf(dst + n, cap - n, ",\"path\":\"%s\"", epath);
        if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
        n += (size_t)wr;
    }
    if (reason && reason[0]) {
        api_json_escape(ereas, sizeof ereas, reason);
        wr = snprintf(dst + n, cap - n, ",\"reason\":\"%s\"", ereas);
        if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
        n += (size_t)wr;
    }
    wr = snprintf(dst + n, cap - n, "}");
    if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
    return 0;
}

uint32_t pex_ui_tab_emit_reload(const char *scope, const char *id,
                                const char *path, const char *reason,
                                pex_ui_emit_fn emit, void *ctx) {
    if (!valid_scope(scope)) { return 0; }
    uint32_t rev = ++s_reload_rev;
    if (!rev) { rev = ++s_reload_rev; }
    if (emit) {
        char body[384];
        if (format_reload_json(body, sizeof body, scope, id, path, reason, rev) == 0) {
            emit("ui.reload", body, ctx);
        }
    }
    return rev;
}

uint32_t pex_ui_tab_notify_path(const char *path, const char *reason,
                                pex_ui_emit_fn emit, void *ctx) {
    const char *scope = NULL;
    char id[36];
    if (!pex_ui_tab_classify_path(path, &scope, id, sizeof id)) { return 0; }
    while (*path == '/') { path++; }
    return pex_ui_tab_emit_reload(scope, id[0] ? id : NULL, path,
                                  reason && reason[0] ? reason : "write", emit, ctx);
}

int pex_ui_tab_reload_op(const char *params, char *reply, size_t cap,
                         pex_ui_emit_fn emit, void *ctx) {
    char scope[16] = {0};
    char id[49] = {0};
    char path[128] = {0};
    char reason[32] = {0};
    if (params && params[0]) {
        json_str_field(params, "scope", scope, sizeof scope);
        json_str_field(params, "id", id, sizeof id);
        json_str_field(params, "path", path, sizeof path);
        json_str_field(params, "reason", reason, sizeof reason);
    }
    if (!safe_str(id, 48) || !safe_str(path, 127) || !safe_str(reason, 31) || strstr(path, "..")) {
        return -1;
    }
    const char *sc = scope[0] ? scope : NULL;
    if (!sc) {
        if (path[0]) {
            char cls_id[36];
            if (pex_ui_tab_classify_path(path, &sc, cls_id, sizeof cls_id)) {
                if (!id[0] && cls_id[0]) { snprintf(id, sizeof id, "%s", cls_id); }
            } else {
                sc = "asset";
            }
        } else {
            sc = "all";
        }
    }
    if (!valid_scope(sc)) { return -1; }
    const char *rsn = reason[0] ? reason : "rpc";
    uint32_t rev = pex_ui_tab_emit_reload(sc, id[0] ? id : NULL, path[0] ? path : NULL, rsn, emit, ctx);
    if (!rev) { return -1; }
    if (reply && cap) {
        if (format_reload_json(reply, cap, sc, id[0] ? id : NULL, path[0] ? path : NULL, rsn, rev) != 0) {
            return -1;
        }
    }
    return 0;
}

static int add_cand(char out[][24], int count, int max, const char *s, size_t len) {
    if (!s || len == 0 || len >= 24 || count >= max) { return count; }
    char tmp[24];
    memcpy(tmp, s, len);
    tmp[len] = '\0';
    if (!ident(tmp, 1, 23)) { return count; }
    for (int i = 0; i < count; i++) {
        if (strcmp(out[i], tmp) == 0) { return count; }
    }
    memcpy(out[count], tmp, len + 1);
    return count + 1;
}

int pex_ui_tab_module_candidates(const char *id, char out[][24], int max) {
    if (!id || !id[0] || !out || max <= 0) { return 0; }
    size_t len = strlen(id);
    int n = 0;
    /* 1. Exact match (e.g. rm_mode -> rm_mode, usb_meter -> usb_meter). */
    n = add_cand(out, n, max, id, len);
    /* 2. Underscore-delimited prefixes, longest to shortest (usb_meter_adv -> usb_meter, anker_a1761 -> anker). */
    for (size_t i = len; i > 0; i--) {
        if (id[i - 1] == '_') {
            n = add_cand(out, n, max, id, i - 1);
        }
    }
    /* 3. Final suffix after last underscore (usb_meter_km003c -> km003c). */
    const char *last_u = strrchr(id, '_');
    if (last_u && last_u[1]) {
        n = add_cand(out, n, max, last_u + 1, strlen(last_u + 1));
    }
    return n;
}

#define UI_QUERY_MAX 24

typedef struct {
    char id[UI_ID_N];
    char title[UI_TITLE_N];
    char entry[UI_ENTRY_N];
    char module[UI_MOD_N];
    uint8_t registered;
} query_item_t;

typedef struct {
    query_item_t items[UI_QUERY_MAX];
    int count;
} query_list_t;

static int query_find(const query_list_t *ql, const char *id) {
    for (int i = 0; i < ql->count; i++) {
        if (strcmp(ql->items[i].id, id) == 0) { return i; }
    }
    return -1;
}

static void on_fs_ui_dir(const char *id, void *cb_ctx) {
    query_list_t *ql = (query_list_t *)cb_ctx;
    if (!ql || !id || !ident(id, 1, UI_ID_N - 1)) { return; }
    if (query_find(ql, id) >= 0) { return; }
    if (ql->count >= UI_QUERY_MAX) { return; }
    query_item_t *it = &ql->items[ql->count++];
    memset(it, 0, sizeof *it);
    snprintf(it->id, sizeof it->id, "%s", id);
    snprintf(it->title, sizeof it->title, "%s", id);
    snprintf(it->entry, sizeof it->entry, "js/pexui/%s/index.js", id);
}

int pex_ui_tab_query_json(const char *params, const pex_ui_probe_t *probe,
                          char *dst, size_t cap) {
    if (!dst || cap < 16) { return -1; }
    char filter_id[UI_ID_N] = { 0 };
    char filter_mod[UI_MOD_N] = { 0 };
    if (params && params[0]) {
        (void)json_str_field(params, "id", filter_id, sizeof filter_id);
        (void)json_str_field(params, "module", filter_mod, sizeof filter_mod);
    }

    query_list_t *ql = (query_list_t *)calloc(1, sizeof *ql);
    if (!ql) { return -1; }
    int ret = -1;

    /* 1. Registered live rows first (they carry authoritative title/module/entry). */
    for (int i = 0; i < UI_SLOTS && ql->count < UI_QUERY_MAX; i++) {
        if (!s_row[i].used) { continue; }
        query_item_t *it = &ql->items[ql->count++];
        memset(it, 0, sizeof *it);
        snprintf(it->id, sizeof it->id, "%s", s_row[i].id);
        snprintf(it->title, sizeof it->title, "%s", s_row[i].title);
        snprintf(it->entry, sizeof it->entry, "%s", s_row[i].entry);
        snprintf(it->module, sizeof it->module, "%s", s_row[i].module);
        it->registered = 1;
    }

    /* 2. Filesystem-discovered js/pexui/<id> directories (even when backend stopped/missing). */
    if (probe && probe->list_ui_dirs) {
        probe->list_ui_dirs(on_fs_ui_dir, ql, probe->ctx);
    }

    /* 3. If caller queried a specific id not found yet, include a probe record for it. */
    if (filter_id[0] && ident(filter_id, 1, UI_ID_N - 1) && query_find(ql, filter_id) < 0 &&
        ql->count < UI_QUERY_MAX) {
        query_item_t *it = &ql->items[ql->count++];
        memset(it, 0, sizeof *it);
        snprintf(it->id, sizeof it->id, "%s", filter_id);
        snprintf(it->title, sizeof it->title, "%s", filter_id);
        snprintf(it->entry, sizeof it->entry, "js/pexui/%s/index.js", filter_id);
    }

    size_t n = 0;
    int wr = snprintf(dst, cap, "{\"windows\":[");
    if (wr < 0 || (size_t)wr >= cap) { goto out; }
    n = (size_t)wr;
    int first = 1;

    for (int i = 0; i < ql->count; i++) {
        query_item_t *it = &ql->items[i];
        if (filter_id[0] && strcmp(it->id, filter_id) != 0) { continue; }

        int present = 0;
        if (probe && probe->ui_entry_exists) {
            present = probe->ui_entry_exists(it->id, probe->ctx) ? 1 : 0;
        }
        if (!it->registered && !present && !filter_id[0]) { continue; }

        char resolved[UI_MOD_N] = { 0 };
        const char *backend = "missing";
        if (probe && probe->probe_module) {
            if (it->module[0]) {
                backend = probe->probe_module(it->module, 0, resolved, sizeof resolved, probe->ctx);
            } else {
                backend = probe->probe_module(it->id, 1, resolved, sizeof resolved, probe->ctx);
            }
            if (!backend || !backend[0]) { backend = "missing"; }
        } else if (it->registered) {
            backend = "running";
        }

        const char *mod = it->module[0] ? it->module : resolved;
        if (filter_mod[0] && (!mod[0] || strcmp(mod, filter_mod) != 0)) { continue; }

        int can_start = (strcmp(backend, "installed") == 0 || strcmp(backend, "loaded") == 0) && mod[0];

        char eid[80], etitle[160], eentry[160], emod[64];
        api_json_escape(eid, sizeof eid, it->id);
        api_json_escape(etitle, sizeof etitle, it->title);
        api_json_escape(eentry, sizeof eentry, it->entry);
        api_json_escape(emod, sizeof emod, mod);

        wr = snprintf(dst + n, cap - n,
                      "%s{\"id\":\"%s\",\"title\":\"%s\",\"entry\":\"%s\",\"module\":\"%s\","
                      "\"registered\":%s,\"ui_present\":%s,\"backend\":\"%s\",\"can_start\":%s}",
                      first ? "" : ",",
                      eid, etitle, eentry, emod,
                      it->registered ? "true" : "false",
                      present ? "true" : "false",
                      backend,
                      can_start ? "true" : "false");
        if (wr < 0 || (size_t)wr >= cap - n) { goto out; }
        n += (size_t)wr;
        first = 0;
    }

    wr = snprintf(dst + n, cap - n, "]}");
    if (wr < 0 || (size_t)wr >= cap - n) { goto out; }
    ret = 0;
out:
    free(ql);
    return ret;
}

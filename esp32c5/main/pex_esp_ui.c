/*
 * PEX Group 17 (ui v1.0) on ESP32-C5 / ESP32-C6.
 *
 * Eight web panes a PEX module can register, matching RP2350 src/pex/pex_ui_tab.c
 * and src/pex/pex_gw_ui.c:
 *   - id: 1..31 chars of [A-Za-z0-9_-]
 *   - title: 1..48 chars, no control characters (< 0x20)
 *   - entry: exact format "js/pexui/<name>/index.js" where name is 1..32 of [A-Za-z0-9_-]
 *   - Emits "ui.added" and "ui.removed" events via http_api_emit().
 *   - Exposes pex_esp_ui_list_json() for the WebSocket "ui.list" op.
 *   - Releases all rows belonging to a module on stop/unload via pex_esp_ui_unload().
 */
#include "pex_esp_groups.h"

#include <stdio.h>
#include <string.h>

#include "http_api.h"
#include "pex_host.h"

int pex_json_str(const char *json, const char *path, char *out, size_t cap);

#define UI_SLOTS   8
#define UI_ID_N    32
#define UI_TITLE_N 49
#define UI_ENTRY_N 64
#define UI_MOD_N   24

typedef struct {
    uint8_t used;
    char    id[UI_ID_N];
    char    title[UI_TITLE_N];
    char    entry[UI_ENTRY_N];
    char    module[UI_MOD_N];
} ui_row_t;

static ui_row_t s_rows[UI_SLOTS];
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

static const char *mod_name_of(pex_mod_t *m) {
    if (!m) { return NULL; }
    pex_info_t in;
    if (pex_info(m, &in) != PEX_OK || !in.name || !in.name[0]) { return NULL; }
    return in.name;
}

static int ident_ok(const char *s, size_t min_n, size_t max_n) {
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
    size_t n     = strlen(e);
    size_t pre_n = sizeof pre - 1u;
    size_t suf_n = sizeof suf - 1u;
    if (n < pre_n + 1u + suf_n || n >= UI_ENTRY_N) { return 0; }
    if (strncmp(e, pre, pre_n) != 0) { return 0; }
    if (strcmp(e + n - suf_n, suf) != 0) { return 0; }
    size_t name_n = n - pre_n - suf_n;
    if (name_n < 1u || name_n > 32u) { return 0; }
    char name[33];
    memcpy(name, e + pre_n, name_n);
    name[name_n] = '\0';
    return ident_ok(name, 1u, 32u);
}

static ui_row_t *find_row(const char *id) {
    if (!id) { return NULL; }
    for (int i = 0; i < UI_SLOTS; i++) {
        if (s_rows[i].used && strcmp(s_rows[i].id, id) == 0) { return &s_rows[i]; }
    }
    return NULL;
}

static void json_escape(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0u) { return; }
    size_t o = 0u;
    if (src) {
        for (const unsigned char *p = (const unsigned char *)src; *p && o + 2u < cap; p++) {
            unsigned char c = *p;
            if (c == '"' || c == '\\') {
                if (o + 3u >= cap) { break; }
                dst[o++] = '\\';
                dst[o++] = (char)c;
            } else if (c >= 0x20u) {
                dst[o++] = (char)c;
            }
        }
    }
    dst[o] = '\0';
}

static void emit_added(const ui_row_t *r) {
    char id[80], title[160], entry[160], mod[64], body[640];
    json_escape(id, sizeof id, r->id);
    json_escape(title, sizeof title, r->title);
    json_escape(entry, sizeof entry, r->entry);
    json_escape(mod, sizeof mod, r->module);
    int n = snprintf(body, sizeof body,
                     "{\"id\":\"%s\",\"title\":\"%s\",\"entry\":\"%s\",\"module\":\"%s\"}",
                     id, title, entry, mod);
    if (n > 0 && (size_t)n < sizeof body) {
        http_api_emit("ui.added", body);
    }
}

static void emit_removed(const char *id) {
    char esc[UI_ID_N * 2];
    char body[96];
    json_escape(esc, sizeof esc, id);
    int n = snprintf(body, sizeof body, "{\"id\":\"%s\"}", esc);
    if (n > 0 && (size_t)n < sizeof body) {
        http_api_emit("ui.removed", body);
    }
}

int pex_ui_register(const char *id, const char *title, const char *entry) {
    const char *mod = mod_name_of(pex_self());
    if (!mod || strlen(mod) >= UI_MOD_N) { return PEX_EINVAL; }
    if (!ident_ok(id, 1u, UI_ID_N - 1u)) { return PEX_EINVAL; }
    if (!title || !title[0] || strlen(title) > 48u) { return PEX_EINVAL; }
    for (const char *p = title; *p; p++) {
        if ((unsigned char)*p < 0x20u) { return PEX_EINVAL; }
    }
    if (!entry_ok(entry)) { return PEX_EINVAL; }

    ui_row_t *r = find_row(id);
    if (r && strcmp(r->module, mod) != 0) { return PEX_EEXIST; }
    int existed = (r != NULL);
    if (!r) {
        for (int i = 0; i < UI_SLOTS; i++) {
            if (!s_rows[i].used) { r = &s_rows[i]; break; }
        }
        if (!r) { return PEX_ENOMEM; }
        memset(r, 0, sizeof *r);
        r->used = 1u;
        snprintf(r->id, sizeof r->id, "%s", id);
        snprintf(r->module, sizeof r->module, "%s", mod);
    }
    snprintf(r->title, sizeof r->title, "%s", title);
    snprintf(r->entry, sizeof r->entry, "%s", entry);
    emit_added(r);
    if (existed) {
        (void)pex_esp_ui_emit_reload("pexui", r->id, r->entry, "register");
    }
    return PEX_OK;
}

int pex_ui_unregister(const char *id) {
    const char *mod = mod_name_of(pex_self());
    if (!mod) { return PEX_EINVAL; }
    ui_row_t *r = find_row(id);
    if (!r) { return PEX_OK; }
    if (strcmp(r->module, mod) != 0) { return PEX_ENOENT; }
    char saved[UI_ID_N];
    memcpy(saved, r->id, sizeof saved);
    memset(r, 0, sizeof *r);
    emit_removed(saved);
    return PEX_OK;
}

void pex_esp_ui_unload(pex_mod_t *m) {
    const char *mod = mod_name_of(m);
    if (!mod) { return; }
    for (int i = 0; i < UI_SLOTS; i++) {
        if (!s_rows[i].used || strcmp(s_rows[i].module, mod) != 0) { continue; }
        char saved[UI_ID_N];
        memcpy(saved, s_rows[i].id, sizeof saved);
        memset(&s_rows[i], 0, sizeof s_rows[i]);
        emit_removed(saved);
    }
}

int pex_esp_ui_list_json(char *dst, size_t cap) {
    if (!dst || cap < 10u) { return -1; }
    pex_host_lock();
    int wr = snprintf(dst, cap, "{\"ui\":[");
    if (wr < 0 || (size_t)wr >= cap) {
        pex_host_unlock();
        return -1;
    }
    size_t n = (size_t)wr;
    int first = 1;
    for (int i = 0; i < UI_SLOTS; i++) {
        if (!s_rows[i].used) { continue; }
        char id[80], title[160], entry[160], mod[64];
        json_escape(id, sizeof id, s_rows[i].id);
        json_escape(title, sizeof title, s_rows[i].title);
        json_escape(entry, sizeof entry, s_rows[i].entry);
        json_escape(mod, sizeof mod, s_rows[i].module);
        wr = snprintf(dst + n, cap - n,
                      "%s{\"id\":\"%s\",\"title\":\"%s\",\"entry\":\"%s\",\"module\":\"%s\"}",
                      first ? "" : ",", id, title, entry, mod);
        if (wr < 0 || (size_t)wr >= cap - n) {
            pex_host_unlock();
            return -1;
        }
        n += (size_t)wr;
        first = 0;
    }
    wr = snprintf(dst + n, cap - n, "]}");
    pex_host_unlock();
    if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
    return 0;
}

static int classify_path(const char *path, const char **scope_out,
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
        if (kn < 1u || kn > 32u) { return 0; }
        char name[33];
        memcpy(name, s, kn);
        name[kn] = 0;
        if (!ident_ok(name, 1u, 32u)) { return 0; }
        if (scope_out) { *scope_out = "pexui"; }
        if (id_out && id_cap) { snprintf(id_out, id_cap, "%s", name); }
        return 1;
    }
    if (strncmp(path, "js/ext/", 7) == 0) {
        const char *s = path + 7;
        const char *sl = strchr(s, '/');
        size_t kn = sl ? (size_t)(sl - s) : strlen(s);
        if (kn < 1u || kn > 32u) { return 0; }
        char name[33];
        memcpy(name, s, kn);
        name[kn] = 0;
        if (!ident_ok(name, 1u, 32u)) { return 0; }
        if (scope_out) { *scope_out = "ext"; }
        if (id_out && id_cap) { snprintf(id_out, id_cap, "%s", name); }
        return 1;
    }
    if (strncmp(path, "p/", 2) == 0) {
        const char *s = path + 2;
        if (strchr(s, '/')) { return 0; }
        size_t sn = strlen(s);
        if (has_suffix(s, sn, ".json.gz")) { sn -= 8u; }
        else if (has_suffix(s, sn, ".json")) { sn -= 5u; }
        else { return 0; }
        if (sn < 1u || sn > 32u) { return 0; }
        char name[33];
        memcpy(name, s, sn);
        name[sn] = 0;
        if (!ident_ok(name, 1u, 32u)) { return 0; }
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
    json_escape(sc, sizeof sc, scope);
    int wr = snprintf(dst, cap, "{\"scope\":\"%s\",\"rev\":%lu", sc, (unsigned long)rev);
    if (wr < 0 || (size_t)wr >= cap) { return -1; }
    size_t n = (size_t)wr;
    if (id && id[0]) {
        json_escape(eid, sizeof eid, id);
        wr = snprintf(dst + n, cap - n, ",\"id\":\"%s\"", eid);
        if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
        n += (size_t)wr;
    }
    if (path && path[0]) {
        json_escape(epath, sizeof epath, path);
        wr = snprintf(dst + n, cap - n, ",\"path\":\"%s\"", epath);
        if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
        n += (size_t)wr;
    }
    if (reason && reason[0]) {
        json_escape(ereas, sizeof ereas, reason);
        wr = snprintf(dst + n, cap - n, ",\"reason\":\"%s\"", ereas);
        if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
        n += (size_t)wr;
    }
    wr = snprintf(dst + n, cap - n, "}");
    if (wr < 0 || (size_t)wr >= cap - n) { return -1; }
    return 0;
}

uint32_t pex_esp_ui_emit_reload(const char *scope, const char *id,
                                const char *path, const char *reason) {
    if (!valid_scope(scope)) { return 0u; }
    uint32_t rev = ++s_reload_rev;
    if (!rev) { rev = ++s_reload_rev; }
    char body[384];
    if (format_reload_json(body, sizeof body, scope, id, path, reason, rev) == 0) {
        http_api_emit("ui.reload", body);
    }
    return rev;
}

uint32_t pex_esp_ui_notify_path(const char *path, const char *reason) {
    const char *scope = NULL;
    char id[36];
    if (!classify_path(path, &scope, id, sizeof id)) { return 0u; }
    while (*path == '/') { path++; }
    return pex_esp_ui_emit_reload(scope, id[0] ? id : NULL, path,
                                  reason && reason[0] ? reason : "write");
}

int pex_esp_ui_reload_op(const char *frame, char *dst, size_t cap, const char **err) {
    char scope[16] = {0};
    char id[49] = {0};
    char path[128] = {0};
    char reason[32] = {0};
    if (frame && frame[0]) {
        pex_json_str(frame, "params.scope", scope, sizeof scope);
        pex_json_str(frame, "params.id", id, sizeof id);
        pex_json_str(frame, "params.path", path, sizeof path);
        pex_json_str(frame, "params.reason", reason, sizeof reason);
    }
    if (!safe_str(id, 48u) || !safe_str(path, 127u) || !safe_str(reason, 31u) || strstr(path, "..")) {
        if (err) { *err = "need valid ui.reload params"; }
        return -1;
    }
    const char *sc = scope[0] ? scope : NULL;
    if (!sc) {
        if (path[0]) {
            char cls_id[36];
            if (classify_path(path, &sc, cls_id, sizeof cls_id)) {
                if (!id[0] && cls_id[0]) { snprintf(id, sizeof id, "%s", cls_id); }
            } else {
                sc = "asset";
            }
        } else {
            sc = "all";
        }
    }
    if (!valid_scope(sc)) {
        if (err) { *err = "need valid scope"; }
        return -1;
    }
    const char *rsn = reason[0] ? reason : "rpc";
    uint32_t rev = pex_esp_ui_emit_reload(sc, id[0] ? id : NULL, path[0] ? path : NULL, rsn);
    if (!rev || format_reload_json(dst, cap, sc, id[0] ? id : NULL, path[0] ? path : NULL, rsn, rev) != 0) {
        if (err) { *err = "ui reload reply too large"; }
        return -1;
    }
    return 0;
}

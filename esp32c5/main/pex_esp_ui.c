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

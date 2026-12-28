/*
 * PEX Group 17 (ui v1.0) on ESP32-C5 / ESP32-C6.
 * Thin lock + event wrapper around the shared table in src/pex/pex_ui_tab.c.
 */
#include "pex_esp_groups.h"

#include <stdio.h>
#include <string.h>

#include "fs_lfs.h"
#include "http_api.h"
#include "pex/pex_ui_tab.h"
#include "pex_host.h"

static const char *mod_name_of(pex_mod_t *m) {
    if (!m) { return NULL; }
    pex_info_t in;
    if (pex_info(m, &in) != PEX_OK || !in.name || !in.name[0]) { return NULL; }
    return in.name;
}

static void esp_ui_emit(const char *topic, const char *json, void *ctx) {
    (void)ctx;
    http_api_emit(topic, json);
}

int pex_ui_register(const char *id, const char *title, const char *entry) {
    const char *mod = mod_name_of(pex_self());
    if (!mod) { return PEX_EINVAL; }
    return pex_ui_tab_register(mod, id, title, entry, esp_ui_emit, NULL);
}

int pex_ui_unregister(const char *id) {
    const char *mod = mod_name_of(pex_self());
    if (!mod) { return PEX_EINVAL; }
    return pex_ui_tab_unregister(mod, id, esp_ui_emit, NULL);
}

void pex_esp_ui_unload(pex_mod_t *m) {
    const char *mod = mod_name_of(m);
    if (!mod) { return; }
    pex_ui_tab_release(mod, esp_ui_emit, NULL);
}

int pex_esp_ui_list_json(char *dst, size_t cap) {
    pex_host_lock();
    int rc = pex_ui_tab_list_json(dst, cap);
    pex_host_unlock();
    return rc;
}

uint32_t pex_esp_ui_emit_reload(const char *scope, const char *id,
                                const char *path, const char *reason) {
    pex_host_lock();
    uint32_t rev = pex_ui_tab_emit_reload(scope, id, path, reason, esp_ui_emit, NULL);
    pex_host_unlock();
    return rev;
}

uint32_t pex_esp_ui_notify_path(const char *path, const char *reason) {
    pex_host_lock();
    uint32_t rev = pex_ui_tab_notify_path(path, reason, esp_ui_emit, NULL);
    pex_host_unlock();
    return rev;
}

/* Extract the bounded "params":{...} subobject from a JSON-RPC frame so
 * pex_ui_tab_reload_op does not match top-level keys (such as "id"). */
static const char *extract_params_obj(const char *frame, char *buf, size_t cap) {
    if (!frame || !buf || cap < 3u) { return "{}"; }
    const char *p = strstr(frame, "\"params\"");
    if (!p) { return "{}"; }
    p += 8;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; }
    if (*p != ':') { return "{}"; }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') { p++; }
    if (*p != '{') { return "{}"; }
    const char *start = p;
    int depth = 0;
    bool in_str = false;
    while (*p) {
        if (in_str) {
            if (*p == '\\' && p[1]) { p += 2; continue; }
            if (*p == '"') { in_str = false; }
        } else {
            if (*p == '"') { in_str = true; }
            else if (*p == '{') { depth++; }
            else if (*p == '}') {
                depth--;
                if (depth == 0) {
                    size_t len = (size_t)(p - start + 1);
                    if (len >= cap) { return "{}"; }
                    memcpy(buf, start, len);
                    buf[len] = '\0';
                    return buf;
                }
            }
        }
        p++;
    }
    return "{}";
}

int pex_esp_ui_reload_op(const char *frame, char *dst, size_t cap, const char **err) {
    char pbuf[320];
    const char *params = extract_params_obj(frame, pbuf, sizeof pbuf);
    pex_host_lock();
    int rc = pex_ui_tab_reload_op(params, dst, cap, esp_ui_emit, NULL);
    pex_host_unlock();
    if (rc != 0 && err) {
        *err = "invalid ui.reload params";
    }
    return rc;
}

typedef struct {
    void (*cb)(const char *id, void *cb_ctx);
    void *cb_ctx;
} esp_ui_dir_ctx_t;

static void esp_ui_walk_cb(const char *name, bool is_dir, size_t size, void *ctx) {
    (void)size;
    esp_ui_dir_ctx_t *c = (esp_ui_dir_ctx_t *)ctx;
    if (is_dir && name && name[0] && c && c->cb) {
        c->cb(name, c->cb_ctx);
    }
}

static void esp_list_ui_dirs(void (*cb)(const char *id, void *cb_ctx), void *cb_ctx, void *ctx) {
    (void)ctx;
    esp_ui_dir_ctx_t w = { cb, cb_ctx };
    (void)fs_list_dir("js/pexui", esp_ui_walk_cb, &w);
}

static int esp_ui_entry_exists(const char *id, void *ctx) {
    (void)ctx;
    char p[80];
    int n = snprintf(p, sizeof p, "js/pexui/%s/index.js", id);
    if (n <= 0 || (size_t)n >= sizeof p) { return 0; }
    if (fs_stat(p, NULL)) { return 1; }
    n = snprintf(p, sizeof p, "js/pexui/%s/index.js.gz", id);
    return (n > 0 && (size_t)n < sizeof p && fs_stat(p, NULL)) ? 1 : 0;
}

static const char *esp_probe_one_module(const char *mod_name) {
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
#if CONFIG_IDF_TARGET_ESP32C6
    const char *arch = "c6";
#else
    const char *arch = "c5";
#endif
    int n = snprintf(p, sizeof p, "pex/%s.%s.pex", mod_name, arch);
    if (n > 0 && (size_t)n < sizeof p && fs_stat(p, NULL)) { return "installed"; }
    return NULL;
}

static const char *esp_probe_module(const char *name, int is_window_id,
                                    char *resolved_mod, size_t mod_cap, void *ctx) {
    (void)ctx;
    if (!name || !name[0]) { return "missing"; }
    if (!is_window_id) {
        const char *st = esp_probe_one_module(name);
        if (resolved_mod && mod_cap) { snprintf(resolved_mod, mod_cap, "%s", name); }
        return st ? st : "missing";
    }
    char cands[6][24];
    int nc = pex_ui_tab_module_candidates(name, cands, 6);
    for (int i = 0; i < nc; i++) {
        const char *st = esp_probe_one_module(cands[i]);
        if (st) {
            if (resolved_mod && mod_cap) { snprintf(resolved_mod, mod_cap, "%s", cands[i]); }
            return st;
        }
    }
    const char *us = strchr(name, '_');
    if (us && us > name) {
        size_t plen = (size_t)(us - name) + 1;
        pex_installed_t inst;
        for (int i = 0; pex_installed(i, &inst) == PEX_OK; i++) {
            if (strncmp(inst.name, name, plen) == 0) {
                const char *st = esp_probe_one_module(inst.name);
                if (resolved_mod && mod_cap) { snprintf(resolved_mod, mod_cap, "%s", inst.name); }
                return st ? st : "installed";
            }
        }
    }
    if (resolved_mod && mod_cap && nc > 0) {
        snprintf(resolved_mod, mod_cap, "%s", cands[nc > 1 ? 1 : 0]);
    }
    return "missing";
}

int pex_esp_ui_query_op(const char *frame, char *dst, size_t cap, const char **err) {
    char pbuf[320];
    const char *params = extract_params_obj(frame, pbuf, sizeof pbuf);
    pex_ui_probe_t probe = {
        .list_ui_dirs = esp_list_ui_dirs,
        .ui_entry_exists = esp_ui_entry_exists,
        .probe_module = esp_probe_module,
        .ctx = NULL,
    };
    pex_host_lock();
    int rc = pex_ui_tab_query_json(params, &probe, dst, cap);
    pex_host_unlock();
    if (rc != 0 && err) {
        *err = "ui query too large";
    }
    return rc;
}

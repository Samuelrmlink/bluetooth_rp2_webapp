/*
 * PEX Group 17 (ui v1.0) on ESP32-C5 / ESP32-C6.
 * Thin lock + event wrapper around the shared table in src/pex/pex_ui_tab.c.
 */
#include "pex_esp_groups.h"

#include <string.h>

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

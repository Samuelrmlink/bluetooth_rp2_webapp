/*
 * Static web assets from LittleFS, as the RP2350's resolve_static() serves
 * them (src/net/http.c): <name>.gz is preferred and answered with
 * Content-Encoding: gzip, a directory serves its index.html, and the type
 * comes from the name without .gz.
 *
 * A board carries only the assets it needs, or none. With no index at the
 * root, GET / keeps the JSON answer that tells a client this board is an
 * API endpoint only. cfg/ is never served.
 */
#include "web_static.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "fs_lfs.h"

#define PATH_MAX_WEB 160
#if CONFIG_SPIRAM
#define STATIC_HEAP_CHUNK 4096u
#else
#define STATIC_HEAP_CHUNK 2048u
#define STATIC_HEAP_RESERVE 6144u
#endif

static const struct { const char *ext, *type; } TYPES[] = {
    { ".html", "text/html; charset=utf-8" },
    { ".js", "text/javascript; charset=utf-8" },
    { ".mjs", "text/javascript; charset=utf-8" },
    { ".css", "text/css; charset=utf-8" },
    { ".json", "application/json" },
    { ".svg", "image/svg+xml" },
    { ".png", "image/png" },
    { ".jpg", "image/jpeg" },
    { ".ico", "image/x-icon" },
    { ".wasm", "application/wasm" },
    { ".txt", "text/plain; charset=utf-8" },
    { ".map", "application/json" },
};

static const char *type_of(const char *name) {
    size_t n = strlen(name);
    for (size_t i = 0; i < sizeof TYPES / sizeof TYPES[0]; i++) {
        size_t e = strlen(TYPES[i].ext);
        if (n >= e && !strcmp(name + n - e, TYPES[i].ext)) return TYPES[i].type;
    }
    return "application/octet-stream";
}

/* URI -> LittleFS path with no leading slash; "" is the root. */
static bool rel_path(const char *uri, char *dst, size_t cap) {
    while (*uri == '/') uri++;
    size_t n = strcspn(uri, "?#");
    if (n >= cap) return false;
    memcpy(dst, uri, n);
    dst[n] = 0;
    /* %xx: the UI's file names are plain, but a browser may encode a space. */
    char *w = dst;
    for (char *r = dst; *r; r++) {
        if (r[0] == '%' && r[1] && r[2]) {
            char hex[3] = { r[1], r[2], 0 };
            char *end = NULL;
            long v = strtol(hex, &end, 16);
            if (end == hex + 2 && v > 0) { *w++ = (char)v; r += 2; continue; }
        }
        *w++ = *r;
    }
    *w = 0;
    if (strstr(dst, "..") || strchr(dst, '\\')) return false;
    if (!strcmp(dst, "cfg") || !strncmp(dst, "cfg/", 4)) return false;
    return true;
}

/* path, or path/index.html for a directory. Then .gz first. */
static bool resolve(const char *rel, char *file, size_t cap, bool *gz, size_t *size) {
    char base[PATH_MAX_WEB];
    size_t n = strlen(rel);
    if (n == 0) snprintf(base, sizeof base, "index.html");
    else if (rel[n - 1] == '/' || fs_is_dir(rel)) snprintf(base, sizeof base, "%.*s/index.html", (int)(rel[n - 1] == '/' ? n - 1 : n), rel);
    else snprintf(base, sizeof base, "%s", rel);
    if ((size_t)snprintf(file, cap, "%s.gz", base) < cap && fs_stat(file, size)) { *gz = true; return true; }
    if ((size_t)snprintf(file, cap, "%s", base) < cap && fs_stat(file, size)) { *gz = false; return true; }
    return false;
}

bool web_static_has_index(void) {
    return fs_stat("index.html.gz", NULL) || fs_stat("index.html", NULL);
}

static bool uri_is_versioned(const char *uri) {
    if (!uri) return false;
    const char *q = strchr(uri, '?');
    if (!q) return false;
    const char *p = strstr(q, "?v=");
    if (!p) p = strstr(q, "&v=");
    return p && p[3] && p[3] != '&' && p[3] != '#';
}

esp_err_t web_static_get(httpd_req_t *req, esp_err_t (*no_assets)(httpd_req_t *)) {
    char rel[PATH_MAX_WEB], file[PATH_MAX_WEB + 16];
    bool gz = false;
    size_t size = 0;
    if (!rel_path(req->uri, rel, sizeof rel) || !resolve(rel, file, sizeof file, &gz, &size)) {
        if (!rel[0] || !strcmp(rel, "index.html")) return no_assets(req);
        httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
        httpd_resp_set_status(req, "404 Not Found");
        httpd_resp_set_type(req, "text/plain");
        return httpd_resp_send(req, "not found", HTTPD_RESP_USE_STRLEN);
    }
    fs_rd_t *f = fs_open_read(file, NULL);
    if (!f) {
        httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_send(req, NULL, 0);
    }
    /* The type is the name's, without .gz. */
    char typed[PATH_MAX_WEB + 16];
    snprintf(typed, sizeof typed, "%s", file);
    if (gz) typed[strlen(typed) - 3] = 0;
    httpd_resp_set_type(req, type_of(typed));
    if (gz) httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control",
                       uri_is_versioned(req->uri)
                           ? "public, max-age=31536000, immutable"
                           : "no-cache");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    uint8_t stack_chunk[512];
    uint8_t *heap_chunk = (uint8_t *)malloc(STATIC_HEAP_CHUNK);
    uint8_t *chunk = heap_chunk ? heap_chunk : stack_chunk;
    uint32_t chunk_cap = heap_chunk ? STATIC_HEAP_CHUNK : (uint32_t)sizeof stack_chunk;
    uint32_t off = 0;
    esp_err_t er = ESP_OK;
    while (off < size) {
#if !CONFIG_SPIRAM
        /* On no-PSRAM targets (ESP32-C6), leave >= 6 KB of internal SRAM free
         * so WireGuard TX encryption pbufs (1.5 KB) and Wi-Fi TX buffers never
         * starve while streaming large static assets, without stalling when
         * multiple sockets sit queued (~10-12 KB free). */
        for (int wait = 0; wait < 10; wait++) {
            if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= STATIC_HEAP_RESERVE) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
#endif
        uint32_t n = size - off > chunk_cap ? chunk_cap : (uint32_t)(size - off);
        if (fs_pread(f, off, chunk, n) != (int)n) { er = ESP_FAIL; break; }
        if (httpd_resp_send_chunk(req, (const char *)chunk, n) != ESP_OK) { er = ESP_FAIL; break; }
        off += n;
    }
    free(heap_chunk);
    fs_close_read(f);
    if (er == ESP_OK) httpd_resp_send_chunk(req, NULL, 0);
    return er;
}

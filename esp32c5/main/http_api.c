/* Websocket and filesystem HTTP for a board that does not serve web assets.
 * The envelope matches the RP2350 API: {"id","op","params"} answers
 * {"id","ok","result"} or {"id","ok":false,"error":{"code","message"}}.
 * Files go over /api/fs, and also over the websocket as fs.read / fs.write
 * one WS_FILE_RAW chunk at a time. A chunk waits (`busy`) while a telemetry
 * event is queued, and that event is flushed first. */
#include "http_api.h"
#include "board.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "ble_pex.h"
#include "ble_web.h"
#include "cfg_wifi.h"
#include "fs_lfs.h"
#include "mdns_adv.h"
#include "net/ws_link.h"
#include "peer_fwd.h"
#include "pex_esp_groups.h"
#include "pex_host.h"
#include "pex/pex_scan_sched.h"
#include "role_hw.h"
#include "web_static.h"
#include "wifi_sta.h"

static const char *TAG = "http";
static httpd_handle_t srv;
static SemaphoreHandle_t mu;
/* The event queue's own lock. http_api_emit takes only this one, so a PEX
 * module emitting from the poll task (which holds pex_host_lock) never waits
 * for mu, which the websocket handler holds while it takes pex_host_lock for
 * a pex.* or module op. One lock for both was an ABBA deadlock. Order: mu,
 * then evq_mu; nothing takes another lock while holding evq_mu. */
static SemaphoreHandle_t evq_mu;
/* Sized per board (Kconfig "Buffer sizes"); allocated in http_api_start,
 * from PSRAM when the board has it and BTGW_BUFS_IN_PSRAM is on. */
#define REQ_SZ ((size_t)CONFIG_BTGW_HTTP_REQ_BUF)
#define OUT_SZ ((size_t)CONFIG_BTGW_HTTP_OUT_BUF)
#define RESULT_SZ ((size_t)CONFIG_BTGW_HTTP_RESULT_BUF)
#define EVQ_BYTES ((size_t)CONFIG_BTGW_EVENT_QUEUE)
_Static_assert(CONFIG_BTGW_HTTP_OUT_BUF >= CONFIG_BTGW_HTTP_RESULT_BUF + 256,
               "BTGW_HTTP_OUT_BUF must hold the op result plus its envelope");
static char *req_buf;
static char *out_buf;

int pex_json_str(const char *json, const char *path, char *out, size_t cap);
int pex_json_len(const char *json, const char *path);
int pex_json_int(const char *json, const char *path, int64_t *out);
int pex_json_bool(const char *json, const char *path, int *out);

static void cors(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, PUT, POST, DELETE, OPTIONS");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

static esp_err_t send_status(httpd_req_t *req, const char *status, const char *type, const char *body) {
    cors(req);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, type);
    return httpd_resp_send(req, body ? body : "", body ? HTTPD_RESP_USE_STRLEN : 0);
}

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *body) {
    return send_status(req, status, "application/json", body);
}

static void url_decode(char *s) {
    char *w = s;
    for (char *r = s; *r; r++) {
        if (r[0] == '%' && isxdigit((unsigned char)r[1]) && isxdigit((unsigned char)r[2])) {
            char hex[3] = { r[1], r[2], 0 };
            *w++ = (char)strtol(hex, NULL, 16);
            r += 2;
        } else {
            *w++ = *r;
        }
    }
    *w = 0;
}

/* /api/fs/<path> -> path without a leading slash. *dir is set when the URL
 * names a directory (it ends in '/'). cfg/ is refused by the caller. */
static bool fs_rel(const httpd_req_t *req, char *dst, size_t cap, bool *dir) {
    const char *uri = req->uri;
    if (strncmp(uri, "/api/fs", 7) != 0) return false;
    const char *p = uri + 7;
    if (*p == '/') p++;
    snprintf(dst, cap, "%s", p);
    char *q = strchr(dst, '?');
    if (q) *q = 0;
    size_t n = strlen(dst);
    *dir = n > 0 && dst[n - 1] == '/';
    if (*dir) dst[n - 1] = 0;
    url_decode(dst);
    if (strstr(dst, "..") || strchr(dst, '\\')) return false;
    return true;
}

static bool cfg_hidden(const char *path) {
    return strcmp(path, "cfg") == 0 || strncmp(path, "cfg/", 4) == 0;
}

static uint32_t fnv1a_feed(uint32_t h, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

static int file_hash(const char *path, size_t size, uint32_t *out) {
    fs_rd_t *f = fs_open_read(path, NULL);
    if (!f) return -1;
    uint32_t h = 2166136261u;
    uint8_t buf[256];
    uint32_t off = 0;
    while (off < size) {
        uint32_t n = size - off > sizeof buf ? sizeof buf : (uint32_t)(size - off);
        if (fs_pread(f, off, buf, n) != (int)n) { fs_close_read(f); return -1; }
        h = fnv1a_feed(h, buf, n);
        off += n;
    }
    fs_close_read(f);
    *out = h;
    return 0;
}

static esp_err_t fs_get(httpd_req_t *req) {
    char path[160];
    bool as_dir = false;
    if (!fs_rel(req, path, sizeof path, &as_dir)) return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad name\"}");
    if (cfg_hidden(path)) return send_json(req, "403 Forbidden", "{\"ok\":false,\"error\":\"cfg is not served\"}");
    if (!path[0] || as_dir || fs_is_dir(path)) {
        /* A folder that isn't there is a 404, as on the RP2350: the web app
         * treats 404 as "empty" (apps/, js/ext/) and anything else as a fault. */
        if (path[0] && !fs_is_dir(path))
            return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
        xSemaphoreTakeRecursive(mu, portMAX_DELAY);
        int n = fs_list_json(path, out_buf, OUT_SZ);
        esp_err_t e = n < 0
            ? send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"fs unavailable\"}")
            : send_json(req, "200 OK", out_buf);
        xSemaphoreGiveRecursive(mu);
        return e;
    }
    size_t sz = 0;
    if (!fs_stat(path, &sz)) return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    fs_rd_t *f = fs_open_read(path, NULL);
    if (!f) return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    cors(req);
    httpd_resp_set_status(req, "200 OK");
    httpd_resp_set_type(req, "application/octet-stream");
    uint8_t chunk[1024];
    uint32_t off = 0;
    esp_err_t er = ESP_OK;
    while (off < sz) {
        uint32_t n = sz - off > sizeof chunk ? sizeof chunk : (uint32_t)(sz - off);
        if (fs_pread(f, off, chunk, n) != (int)n) { er = ESP_FAIL; break; }
        if (httpd_resp_send_chunk(req, (const char *)chunk, n) != ESP_OK) { er = ESP_FAIL; break; }
        off += n;
    }
    fs_close_read(f);
    if (er == ESP_OK) httpd_resp_send_chunk(req, NULL, 0);
    return er;
}

static esp_err_t fs_put(httpd_req_t *req) {
    char path[160];
    bool as_dir = false;
    if (!fs_rel(req, path, sizeof path, &as_dir) || !path[0])
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad name\"}");
    if (cfg_hidden(path)) return send_json(req, "403 Forbidden", "{\"ok\":false,\"error\":\"cfg is not served\"}");
    if (as_dir) {
        if (fs_mkdir_p(path)) return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"could not make the folder\"}");
        return send_json(req, "200 OK", "{\"ok\":true,\"dir\":true}");
    }
    if (req->content_len > 1024 * 1024)
        return send_json(req, "413 Payload Too Large", "{\"ok\":false,\"error\":\"file too large\"}");
    fs_wr_t *w = fs_open_write(path);
    if (!w) return send_json(req, "409 Conflict", "{\"ok\":false,\"error\":\"fs write busy or failed\"}");
    int left = req->content_len;
    char chunk[1024];
    bool bad = false;
    while (left > 0) {
        int n = httpd_req_recv(req, chunk, left > (int)sizeof chunk ? (int)sizeof chunk : left);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0 || fs_pwrite(w, chunk, (uint32_t)n)) { bad = true; break; }
        left -= n;
    }
    if (fs_close_write(w, bad) || bad)
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"write failed\"}");
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t fs_del(httpd_req_t *req) {
    char path[160];
    bool as_dir = false;
    if (!fs_rel(req, path, sizeof path, &as_dir) || !path[0])
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad name\"}");
    if (cfg_hidden(path)) return send_json(req, "403 Forbidden", "{\"ok\":false,\"error\":\"cfg is not served\"}");
    if (!fs_stat(path, NULL) && !fs_is_dir(path))
        return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    if (fs_delete(path)) return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"delete failed\"}");
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t fs_rename_op(httpd_req_t *req) {
    int n = req->content_len;
    if (n <= 0 || n >= (int)REQ_SZ) return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad name\"}");
    int got = 0;
    while (got < n) {
        int r = httpd_req_recv(req, req_buf + got, n - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad name\"}");
        got += r;
    }
    req_buf[got] = 0;
    char from[140], to[140];
    if (!pex_json_str(req_buf, "from", from, sizeof from) || !pex_json_str(req_buf, "to", to, sizeof to))
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad name\"}");
    if (cfg_hidden(from) || cfg_hidden(to))
        return send_json(req, "403 Forbidden", "{\"ok\":false,\"error\":\"cfg is not served\"}");
    int err = fs_rename(from, to);
    if (err == 1) return send_json(req, "409 Conflict", "{\"ok\":false,\"error\":\"exists\"}");
    if (err < 0) {
        if (!fs_stat(from, NULL) && !fs_is_dir(from))
            return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"rename failed\"}");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t opt_any(httpd_req_t *req) {
    cors(req);
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t no_assets(httpd_req_t *req) {
    return send_json(req, "404 Not Found",
                     "{\"ok\":false,\"error\":\"this board has no web assets\",\"assets\":0,\"ws\":\"/ws\",\"api\":\"/api\"}");
}

static esp_err_t static_get(httpd_req_t *req) {
    return web_static_get(req, no_assets);
}

static long json_id(const char *s) {
    const char *p = strstr(s ? s : "", "\"id\"");
    if (!p) return 0;
    p += 4;
    while (*p && *p != ':') p++;
    if (*p == ':') p++;
    while (*p == ' ') p++;
    return strtol(p, NULL, 10);
}

static void reply_ok(char *dst, size_t cap, long id, const char *result) {
    snprintf(dst, cap, "{\"id\":%ld,\"ok\":true,\"result\":%s}", id, result && *result ? result : "null");
}

static void reply_err(char *dst, size_t cap, long id, const char *code, const char *msg) {
    snprintf(dst, cap, "{\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
             id, code ? code : "error", msg ? msg : "");
}

static void reboot_timer(void *arg) { (void)arg; esp_restart(); }

static int op_sys(const char *op, const char *frame, char *dst, size_t cap, const char **err) {
    if (!strcmp(op, "sys.info")) {
        snprintf(dst, cap,
                 "{\"firmware\":\"" BTGW_FIRMWARE "\",\"board\":\"" BTGW_BOARD "\",\"uptime_ms\":%llu,"
                 "\"assets\":%d,\"hostname\":\"%s\",\"transports\":[\"wifi\"],"
                 "\"modules\":[\"fs\",\"wifi\",\"pex\",\"ota\",\"launch\"%s],"
                 "\"fs\":{\"mounted\":true,\"block\":4096}}",
                 (unsigned long long)(esp_timer_get_time() / 1000), web_static_has_index() ? 1 : 0,
                 mdns_adv_hostname(),
#if CONFIG_C5_BLE
                 ",\"bt\",\"scan\""
#else
                 ""
#endif
                 );
        return 0;
    }
    if (!strcmp(op, "sys.reboot")) {
        const esp_timer_create_args_t args = { .callback = reboot_timer, .name = "reboot" };
        esp_timer_handle_t t = NULL;
        if (esp_timer_create(&args, &t) != ESP_OK || esp_timer_start_once(t, 150 * 1000) != ESP_OK) {
            *err = "could not schedule the reboot";
            return -1;
        }
        snprintf(dst, cap, "{\"rebooting\":true}");
        return 0;
    }
    if (!strcmp(op, "sys.mem")) {
        /* Read-only sizing data for the per-board Kconfig: internal heap now,
         * its low-water mark, the largest block, and each task's least free
         * stack since boot (bytes). */
        static const char *const TASKS[] = { "poll", "eth", "smp", "httpd", "nimble_host", "tiT", "wifi", "main" };
        size_t n = (size_t)snprintf(dst, cap,
            "{\"heap_free\":%u,\"heap_min\":%u,\"heap_largest\":%u,\"psram_free\":%u,\"stack_free\":{",
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        bool first = true;
        for (size_t i = 0; i < sizeof TASKS / sizeof TASKS[0] && n + 40 < cap; i++) {
            TaskHandle_t t = xTaskGetHandle(TASKS[i]);
            if (!t) continue;
            n += (size_t)snprintf(dst + n, cap - n, "%s\"%s\":%u", first ? "" : ",", TASKS[i],
                                  (unsigned)uxTaskGetStackHighWaterMark(t));
            first = false;
        }
        snprintf(dst + n, cap - n, "}}");
        return 0;
    }
    if (!strcmp(op, "sys.secret_put")) {
        /* Same op as the RP2350 (src/api/api.c): write cfg/<name>.json, which
         * /api/fs never serves. The name is a bare identifier. The reply
         * carries the length, not the content. */
        char name[32];
        static char body[1024];
        if (!pex_json_str(frame, "params.name", name, sizeof name) || !name[0]) { *err = "need \"name\""; return -1; }
        for (const char *q = name; *q; q++) {
            bool ok = (*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                      (*q >= '0' && *q <= '9') || *q == '_' || *q == '-';
            if (!ok) { *err = "name must be letters, digits, underscore or dash"; return -1; }
        }
        if (!pex_json_str(frame, "params.body", body, sizeof body)) {
            *err = "need \"body\" (the file contents, as a JSON string)";
            return -1;
        }
        char path[64];
        snprintf(path, sizeof path, "cfg/%s.json", name);
        size_t len = strlen(body);
        int w = fs_write_file(path, body, len);
        memset(body, 0, len);
        if (w) { *err = "write failed"; return -1; }
        snprintf(dst, cap, "{\"stored\":\"%s\",\"bytes\":%u,\"readable\":false}", path, (unsigned)len);
        return 0;
    }
    *err = "not supported on this image";
    return -1;
}

static int op_wifi(const char *op, const char *frame, char *dst, size_t cap, const char **err) {
    if (!strcmp(op, "wifi.status")) { wifi_status_json(dst, cap); return 0; }
    if (!strcmp(op, "wifi.scan")) {
        bool started = wifi_scan_start();
        snprintf(dst, cap, "{\"started\":%s,\"scanning\":%s}", started ? "true" : "false", wifi_scanning() ? "true" : "false");
        return 0;
    }
    if (!strcmp(op, "wifi.scan_results")) { wifi_scan_json(dst, cap); return 0; }
    if (!strcmp(op, "wifi.networks")) { cfg_networks_json(dst, cap, wifi_current_ssid()); return 0; }
    if (!strcmp(op, "wifi.connect")) {
        char ssid[33], psk[64];
        if (!pex_json_str(frame, "params.ssid", ssid, sizeof ssid) || !ssid[0]) { *err = "need \"ssid\""; return -1; }
        bool have = pex_json_str(frame, "params.psk", psk, sizeof psk);
        if (!wifi_join(ssid, have ? psk : NULL)) { *err = "the credential store refused that ssid/psk"; return -1; }
        snprintf(dst, cap, "{\"joining\":true,\"ssid\":\"%s\"}", ssid);
        return 0;
    }
    if (!strcmp(op, "wifi.forget")) {
        char ssid[33];
        if (!pex_json_str(frame, "params.ssid", ssid, sizeof ssid) || !ssid[0]) { *err = "need \"ssid\""; return -1; }
        bool had = cfg_net_forget(ssid);
        snprintf(dst, cap, "{\"forgotten\":%s}", had ? "true" : "false");
        return 0;
    }
    if (!strcmp(op, "wifi.mode")) {
        char mode[16];
        if (pex_json_str(frame, "params.mode", mode, sizeof mode)) {
            if (!cfg_set_mode(mode)) { *err = "mode must be one of auto, sta, ap, both, off"; return -1; }
            wifi_apply_cfg();
        }
        snprintf(dst, cap, "{\"mode\":\"%s\"}", cfg_mode());
        return 0;
    }
    if (!strcmp(op, "wifi.ap")) {
        char ssid[33], psk[64];
        if (pex_json_str(frame, "params.ssid", ssid, sizeof ssid)) {
            bool have = pex_json_str(frame, "params.psk", psk, sizeof psk);
            if (!cfg_set_ap(ssid, have ? psk : NULL)) { *err = "the store refused that ap config"; return -1; }
            wifi_apply_cfg();
        }
        snprintf(dst, cap, "{\"ssid\":\"%s\"}", cfg_ap_ssid());
        return 0;
    }
    *err = "not supported on this image";
    return -1;
}

static int op_fs_stat(const char *frame, char *dst, size_t cap, const char **err) {
    int n = pex_json_len(frame, "params.paths");
    if (n < 0) { *err = "need \"paths\""; return -1; }
    if (n > 32) { *err = "at most 32 paths"; return -1; }
    size_t o = (size_t)snprintf(dst, cap, "{\"files\":[");
    for (int i = 0; i < n; i++) {
        char key[32], path[140];
        snprintf(key, sizeof key, "params.paths.%d", i);
        if (!pex_json_str(frame, key, path, sizeof path)) { *err = "need \"paths\""; return -1; }
        size_t sz = 0;
        bool ok = !cfg_hidden(path) && fs_stat(path, &sz);
        uint32_t h = 0;
        bool hashed = ok && file_hash(path, sz, &h) == 0;
        int w;
        if (!ok) w = snprintf(dst + o, cap - o, "%s{\"path\":\"%s\",\"missing\":true}", i ? "," : "", path);
        else if (hashed) w = snprintf(dst + o, cap - o, "%s{\"path\":\"%s\",\"size\":%u,\"hash\":\"%08lx\"}",
                                      i ? "," : "", path, (unsigned)sz, (unsigned long)h);
        else w = snprintf(dst + o, cap - o, "%s{\"path\":\"%s\",\"size\":%u}", i ? "," : "", path, (unsigned)sz);
        if (w < 0 || o + (size_t)w >= cap - 4) { *err = "stat"; return -1; }
        o += (size_t)w;
    }
    snprintf(dst + o, cap - o, "]}");
    return 0;
}

/* Events the websocket pushes. tel.sample is one a second; a PEX module's
 * bus events (profile.anker.telemetry) are up to a few KB. A file op answers
 * busy while any of these are still queued, and the flush below sends one
 * before that busy reply.
 *
 * The queue is one FIFO of lines, each stored as a 2-byte length and the
 * text. A line that does not fit drops the oldest lines first; a line longer
 * than the whole queue is dropped. http_api_emit writes in place, so the
 * 4 KB poll task does not carry a line buffer. tel_n counts queued lines. */
static uint8_t *evq;
static size_t evq_used;
static int tel_n;
static int flush_posted;
static int64_t next_tel;

static int ws_file_frame(const char *frame) {
    char op[48];
    if (!pex_json_str(frame, "op", op, sizeof op)) return 0;
    return strcmp(op, "fs.read") == 0 || strcmp(op, "fs.write") == 0;
}

/* Caller holds evq_mu. */
static void evq_drop_first(void) {
    if (tel_n <= 0 || evq_used < 2) { evq_used = 0; tel_n = 0; return; }
    size_t n = 2 + ((size_t)evq[0] | ((size_t)evq[1] << 8));
    if (n > evq_used) n = evq_used;
    memmove(evq, evq + n, evq_used - n);
    evq_used -= n;
    tel_n--;
}

static void flush_one_locked(void) {
    int fds[6];
    size_t nfd = 6;
    int wsfd[6];
    int nw = 0;
    size_t i;
    httpd_ws_frame_t frame;
    int sent = 0;
    if (tel_n <= 0 || !srv || !evq_mu) return;
    if (httpd_get_client_list(srv, &nfd, fds) != ESP_OK) return;
    for (i = 0; i < nfd && nw < 6; i++) {
        if (httpd_ws_get_fd_info(srv, fds[i]) == HTTPD_WS_CLIENT_WEBSOCKET) wsfd[nw++] = fds[i];
    }
    /* Held across the send: the frame points into evq. */
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    if (tel_n <= 0) { xSemaphoreGiveRecursive(evq_mu); return; }
    if (nw == 0) {
        evq_drop_first();
        xSemaphoreGiveRecursive(evq_mu);
        return;
    }
    memset(&frame, 0, sizeof frame);
    frame.type = HTTPD_WS_TYPE_TEXT;
    frame.payload = evq + 2;
    frame.len = (size_t)evq[0] | ((size_t)evq[1] << 8);
    for (i = 0; i < (size_t)nw; i++) {
        if (httpd_ws_send_frame_async(srv, wsfd[i], &frame) == ESP_OK) sent = 1;
    }
    if (sent) evq_drop_first();
    xSemaphoreGiveRecursive(evq_mu);
}

static void tel_work(void *arg) {
    (void)arg;
    if (!mu) { flush_posted = 0; return; }
    xSemaphoreTakeRecursive(mu, portMAX_DELAY);
    flush_one_locked();
    flush_posted = 0;
    xSemaphoreGiveRecursive(mu);
}

void http_api_emit(const char *topic, const char *json) {
    if (!topic || !evq_mu || !evq) return;
    if (!json || !*json) json = "null";
    /* {"evt":"<topic>","data":<json>} */
    size_t len = 18 + strlen(topic) + strlen(json);
    if (len > 0xffff || len + 2 > EVQ_BYTES) return;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    while (tel_n > 0 && evq_used + 2 + len + 1 > EVQ_BYTES) evq_drop_first();
    uint8_t *at = evq + evq_used;
    /* +1: snprintf's NUL lands past the line and is not counted. */
    int n = snprintf((char *)at + 2, EVQ_BYTES - evq_used - 2, "{\"evt\":\"%s\",\"data\":%s}", topic, json);
    if (n > 0 && (size_t)n == len) {
        at[0] = (uint8_t)(len & 0xff);
        at[1] = (uint8_t)(len >> 8);
        evq_used += 2 + len;
        tel_n++;
    }
    xSemaphoreGiveRecursive(evq_mu);
}

void http_api_poll(void) {
    int64_t now = esp_timer_get_time();
    char data[80];
    peer_fwd_poll();
    if (now >= next_tel) {
        next_tel = now + 1000000;
        snprintf(data, sizeof data, "{\"heap\":%lu,\"uptime_ms\":%llu}",
                 (unsigned long)esp_get_free_heap_size(),
                 (unsigned long long)(now / 1000));
        http_api_emit("tel.sample", data);
    }
    /* scan.device for devices heard since the last pass (a few per pass, so
     * a busy room does not push out everything else), and scan.done once
     * when scanning stops. */
    static int was_scanning;
    static char dev[768];
    int scanning = pex_bt_scanning() > 0;
    for (int k = 0; k < 3 && scanning; k++) {
        if (ble_scan_next_dirty(dev, sizeof dev) <= 0) break;
        http_api_emit("scan.device", dev);
    }
    if (was_scanning && !scanning) http_api_emit("scan.done", "{}");
    was_scanning = scanning;
    if (!srv || !mu || flush_posted || tel_n <= 0) return;
    flush_posted = 1;
    if (httpd_queue_work(srv, tel_work, NULL) != ESP_OK) flush_posted = 0;
}

static int op_fs_read(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    char path[140];
    int64_t offset = 0, len = WS_FILE_RAW;
    uint32_t size = 0, off, n;
    fs_rd_t *f;
    static uint8_t raw[WS_FILE_RAW];
    static char b64[((WS_FILE_RAW + 2) / 3) * 4 + 1];
    int w;
    unsigned avail = tel_n > 0 ? 0u : WS_LINK_SND_BUF;
    if (!ws_link_allow_bulk(WS_LINK_SND_BUF, avail, 900u)) {
        *code = "busy";
        *err = "telemetry has the link";
        return -1;
    }
    if (!pex_json_str(frame, "params.path", path, sizeof path) || !path[0] || cfg_hidden(path) ||
        strstr(path, "..") || strchr(path, '"')) {
        *code = "bad_request";
        *err = "need \"path\"";
        return -1;
    }
    pex_json_int(frame, "params.offset", &offset);
    pex_json_int(frame, "params.len", &len);
    if (offset < 0) { *code = "bad_request"; *err = "bad offset"; return -1; }
    if (len <= 0 || len > WS_FILE_RAW) len = WS_FILE_RAW;
    f = fs_open_read(path, &size);
    if (!f) { *code = "not_found"; *err = "not found"; return -1; }
    off = (uint32_t)offset;
    if (off >= size) {
        fs_close_read(f);
        snprintf(dst, cap, "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":0,\"eof\":true,\"data\":\"\"}",
                 path, (unsigned long)off, (unsigned long)size);
        return 0;
    }
    n = (uint32_t)len;
    if (off + n > size) n = size - off;
    if (fs_pread(f, off, raw, n) != (int)n) {
        fs_close_read(f);
        *code = "io";
        *err = "read failed";
        return -1;
    }
    fs_close_read(f);
    if (!ws_b64_encode(raw, n, b64, sizeof b64)) { *code = "io"; *err = "encode"; return -1; }
    w = snprintf(dst, cap,
                 "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":%lu,\"eof\":%s,\"data\":\"%s\"}",
                 path, (unsigned long)off, (unsigned long)size, (unsigned long)n, (off + n >= size) ? "true" : "false", b64);
    if (w < 0 || (size_t)w >= cap) { *code = "too_large"; *err = "read"; return -1; }
    return 0;
}

static int op_fs_write(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    char path[140];
    static char data[((WS_FILE_RAW + 2) / 3) * 4 + 1];
    static uint8_t raw[WS_FILE_RAW];
    int64_t offset = 0;
    int trunc_b = 0;
    int trunc;
    int n;
    int wr;
    uint32_t sz = 0;
    unsigned avail = tel_n > 0 ? 0u : WS_LINK_SND_BUF;
    if (!ws_link_allow_bulk(WS_LINK_SND_BUF, avail, 900u)) {
        *code = "busy";
        *err = "telemetry has the link";
        return -1;
    }
    if (!pex_json_str(frame, "params.path", path, sizeof path) || !path[0] || cfg_hidden(path) ||
        strstr(path, "..") || strchr(path, '"')) {
        *code = "bad_request";
        *err = "need \"path\"";
        return -1;
    }
    pex_json_int(frame, "params.offset", &offset);
    if (offset < 0) { *code = "bad_request"; *err = "bad offset"; return -1; }
    if (pex_json_bool(frame, "params.truncate", &trunc_b)) trunc = trunc_b && offset == 0;
    else trunc = offset == 0;
    if (!pex_json_str(frame, "params.data", data, sizeof data)) {
        if (strstr(frame, "\"data\"")) { *code = "bad_request"; *err = "bad data"; return -1; }
        data[0] = 0;
    }
    n = ws_b64_decode(data, strlen(data), raw, sizeof raw);
    if (n < 0) { *code = "bad_request"; *err = "bad data"; return -1; }
    wr = fs_write_at(path, (uint32_t)offset, raw, (uint32_t)n, trunc, &sz);
    if (wr < 0) {
        *code = wr == -2 ? "not_found" : "io";
        *err = wr == -2 ? "not found" : "write failed";
        return -1;
    }
    snprintf(dst, cap, "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":%u}",
             path, (unsigned long)offset, (unsigned long)sz, (unsigned)wr);
    return 0;
}

static char *result_buf;

/* scan.* as on the RP2350 (src/bt/bt.c): start, stop, and a paged list of
 * {devices, scanning, total, next}. scan.device events come from
 * http_api_poll. Filters in scan.start are accepted and not applied: the
 * page filters what it shows. */
static int op_scan(const char *op, const char *frame, char *dst, size_t cap, const char **err) {
    if (!strcmp(op, "scan.start")) {
        char transport[12] = "le";
        pex_json_str(frame, "params.transport", transport, sizeof transport);
        if (strcmp(transport, "le")) { *err = "only \"le\" on this chip"; return -1; }
        int64_t dur = 0;
        int active = 1;
        pex_json_int(frame, "params.duration_ms", &dur);
        pex_json_bool(frame, "params.active", &active);
#if !CONFIG_C5_BLE
        *err = "BLE is not in this image";
        return -1;
#endif
        /* The gateway's request in the shared scan scheduler, as the RP2350's
         * scan.start (src/bt/bt.c): it shares the radio with module scans. */
        le_scan_filter_t f;
        memset(&f, 0, sizeof f);
        f.active = active != 0;
        pex_host_lock();
        int rc = pex_scan_sched_gateway(dur > 0 ? (uint32_t)dur : 0, active, &f);
        pex_host_unlock();
        if (rc < 0) { *err = "controller is not up"; return -1; }
        snprintf(dst, cap, "{\"scanning\":true,\"active\":%s,\"duration_ms\":%lld}",
                 active ? "true" : "false", (long long)dur);
        return 0;
    }
    if (!strcmp(op, "scan.stop")) {
        pex_host_lock();
        pex_scan_sched_gateway_stop();
        pex_host_unlock();
        snprintf(dst, cap, "{\"scanning\":false}");
        return 0;
    }
    if (!strcmp(op, "scan.list")) {
        int64_t off = 0, lim = 1000;
        pex_json_int(frame, "params.offset", &off);
        pex_json_int(frame, "params.limit", &lim);
        if (off < 0) off = 0;
        if (lim < 1) lim = 1;
        static char one[768];
        int total = ble_scan_count();
        size_t n = (size_t)snprintf(dst, cap, "{\"devices\":[");
        int i = (int)off;
        long sent = 0;
        for (; i < total && sent < lim; i++) {
            int k = ble_scan_json(i, one, sizeof one);
            if (k <= 0) continue;
            if (n + (size_t)k + 96 >= cap) break;
            n += (size_t)snprintf(dst + n, cap - n, "%s%s", sent ? "," : "", one);
            sent++;
        }
        char next[16];
        if (i < total) snprintf(next, sizeof next, "%d", i);
        else snprintf(next, sizeof next, "null");
        snprintf(dst + n, cap - n, "],\"scanning\":%s,\"total\":%d,\"next\":%s}",
                 pex_bt_scanning() > 0 ? "true" : "false", total, next);
        return 0;
    }
    *err = "not supported on this image";
    return -1;
}

/* The RP2350's error codes (src/api/api.c, src/pex/pex_gw.c) for this image's
 * messages. The web app acts on the code, not the text: it skips an optional
 * feature on "unknown_op" (ui.list, script.list), and loads a module before
 * starting it on "not_loaded" (editor/pexrun.js). */
static const char *err_code(const char *msg) {
    static const struct { const char *msg; const char *code; bool prefix; } map[] = {
        { "not supported on this image", "unknown_op", false },
        { "not loaded", "not_loaded", false },
        { "not found", "not_found", false },
        { "no quiet slot", "not_found", false },
        { "need ", "bad_request", true },
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        if (map[i].prefix ? !strncmp(msg, map[i].msg, strlen(map[i].msg)) : !strcmp(msg, map[i].msg))
            return map[i].code;
    }
    size_t n = strlen(msg);
    if (n > 9 && !strcmp(msg + n - 9, "too large")) return "too_large";
    return "error";
}

static int dispatch_op(const char *frame, char *dst, size_t cap) {
    long id = json_id(frame);
    char op[48];
    if (!pex_json_str(frame, "op", op, sizeof op)) {
        reply_err(dst, cap, id, "bad_request", "missing \"op\"");
        return (int)strlen(dst);
    }
    char *result = result_buf;
    const char *err = NULL;
    const char *code = "error";
    int rc;
    if (!strncmp(op, "pex.", 4)) rc = pex_host_op(op, frame, result, RESULT_SZ, &err);
    else if (!strcmp(op, "launch.status")) { launch_status_json(result, RESULT_SZ); rc = 0; }
    else if (!strcmp(op, "launch.set")) rc = launch_set_json(frame, result, RESULT_SZ, &err);
    else if (!strcmp(op, "launch.now")) {
        launch_now();
        pex_host_poll();
        snprintf(result, RESULT_SZ, "{\"started\":true}");
        rc = 0;
    } else if (!strncmp(op, "sys.", 4)) rc = op_sys(op, frame, result, RESULT_SZ, &err);
    else if (!strncmp(op, "wifi.", 5)) rc = op_wifi(op, frame, result, RESULT_SZ, &err);
    else if (!strncmp(op, "scan.", 5)) rc = op_scan(op, frame, result, RESULT_SZ, &err);
    else if (ble_web_owns(op)) rc = ble_web_op(op, frame, result, RESULT_SZ, &err, &code);
    else if (!strcmp(op, "fs.stat")) rc = op_fs_stat(frame, result, RESULT_SZ, &err);
    else if (!strcmp(op, "fs.read")) rc = op_fs_read(frame, result, RESULT_SZ, &err, &code);
    else if (!strcmp(op, "fs.write")) rc = op_fs_write(frame, result, RESULT_SZ, &err, &code);
    else if ((rc = pex_bus_dispatch(op, frame, result, RESULT_SZ, &err)) == PEX_BUS_NO_OP) {
        err = "not supported on this image";
        rc = -1;
    }
    if (rc && err && !strcmp(code, "error")) code = err_code(err);
    if (rc) reply_err(dst, cap, id, code, err ? err : "failed");
    else reply_ok(dst, cap, id, result);
    return (int)strlen(dst);
}

static esp_err_t ws_handler(httpd_req_t *req) {
    if (req->method == HTTP_GET) return ESP_OK;
    httpd_ws_frame_t frame = { .type = HTTPD_WS_TYPE_TEXT };
    if (httpd_ws_recv_frame(req, &frame, 0) != ESP_OK) return ESP_FAIL;
    if (frame.len == 0 || frame.len >= REQ_SZ) return ESP_OK;
    frame.payload = (uint8_t *)req_buf;
    if (httpd_ws_recv_frame(req, &frame, frame.len) != ESP_OK) return ESP_FAIL;
    req_buf[frame.len] = 0;
    if (frame.type == HTTPD_WS_TYPE_TEXT &&
        peer_fwd_handle(req_buf, httpd_req_to_sockfd(req))) {
        return ESP_OK;
    }
    xSemaphoreTakeRecursive(mu, portMAX_DELAY);
    if (ws_file_frame(req_buf) &&
        !ws_link_allow_bulk(WS_LINK_SND_BUF, tel_n > 0 ? 0u : WS_LINK_SND_BUF, 900u)) {
        long id = json_id(req_buf);
        flush_one_locked();
        reply_err(out_buf, OUT_SZ, id, "busy", "telemetry has the link");
        httpd_ws_frame_t busy = {
            .type = HTTPD_WS_TYPE_TEXT,
            .payload = (uint8_t *)out_buf,
            .len = strlen(out_buf),
        };
        esp_err_t be = httpd_ws_send_frame(req, &busy);
        xSemaphoreGiveRecursive(mu);
        return be;
    }
    int n = dispatch_op(req_buf, out_buf, OUT_SZ);
    httpd_ws_frame_t out = {
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)out_buf,
        .len = (size_t)n,
    };
    esp_err_t e = httpd_ws_send_frame(req, &out);
    xSemaphoreGiveRecursive(mu);
    return e;
}

#if CONFIG_C5_BLE
static uint32_t query_from(const char *uri) {
    const char *q = uri ? strchr(uri, '?') : NULL;
    if (!q) return 0;
    const char *p = strstr(q, "from=");
    if (!p) return 0;
    return (uint32_t)strtoul(p + 5, NULL, 10);
}

static esp_err_t role_console(httpd_req_t *req) {
    char page[1500];
    role_hw_console(query_from(req->uri), page, sizeof page);
    return send_status(req, "200 OK", "text/plain", page);
}

static esp_err_t role_input(httpd_req_t *req) {
    char line[96];
    int n = 0;
    int left = req->content_len;
    if (left < 0) left = 0;
    while (n < left) {
        int want = left - n;
        if (n >= (int)sizeof line - 1) want = left - n;
        char sink[64];
        char *dst = n < (int)sizeof line - 1 ? line + n : sink;
        int cap = n < (int)sizeof line - 1 ? (int)sizeof line - 1 - n : (int)sizeof sink;
        if (want > cap) want = cap;
        int r = httpd_req_recv(req, dst, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) break;
        if (dst == line + n) n += r;
    }
    line[n < (int)sizeof line ? n : (int)sizeof line - 1] = 0;
    role_hw_submit(line);
    return send_status(req, "204 No Content", "text/plain", "");
}

static esp_err_t role_reset(httpd_req_t *req) {
    (void)req;
    role_hw_restart();
    return send_status(req, "204 No Content", "text/plain", "");
}
#endif

static void *buf_alloc(size_t n) {
#if CONFIG_BTGW_BUFS_IN_PSRAM
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
#endif
    return heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void http_api_start(void) {
    req_buf = buf_alloc(REQ_SZ);
    out_buf = buf_alloc(OUT_SZ);
    result_buf = buf_alloc(RESULT_SZ);
    evq = buf_alloc(EVQ_BYTES);
    if (!req_buf || !out_buf || !result_buf || !evq) {
        ESP_LOGE(TAG, "no RAM for the websocket buffers (%u bytes); HTTP is off",
                 (unsigned)(REQ_SZ + OUT_SZ + RESULT_SZ + EVQ_BYTES));
        free(req_buf); free(out_buf); free(result_buf); free(evq);
        req_buf = out_buf = result_buf = NULL;
        evq = NULL;
        return;
    }
    evq_mu = xSemaphoreCreateRecursiveMutex();
    ble_web_start();
    mu = xSemaphoreCreateRecursiveMutex();
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.max_uri_handlers = 16;
    cfg.lru_purge_enable = true;
    cfg.stack_size = CONFIG_BTGW_HTTPD_STACK;
    /* Peer dials are raw lwIP pcbs, not httpd client sockets. httpd also takes
     * a listen and a control socket; SMP and mDNS take one UDP socket each.
     * A browser keeps up to 6 keep-alive connections to a host beside the
     * websocket, so 6 sessions out of 10 lwIP sockets left the websocket
     * handshake refused (accept fails, the connection is reset). */
    cfg.max_open_sockets = CONFIG_LWIP_MAX_SOCKETS - 6;
    _Static_assert(CONFIG_LWIP_MAX_SOCKETS - 6 >= 7, "CONFIG_LWIP_MAX_SOCKETS too small for httpd + websocket");
    if (httpd_start(&srv, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd did not start");
        return;
    }
    peer_fwd_bind(srv);
    const httpd_uri_t routes[] = {
        { .uri = "/ws", .method = HTTP_GET, .handler = ws_handler, .is_websocket = true },
        { .uri = "/api/fs", .method = HTTP_GET, .handler = fs_get },
        { .uri = "/api/fs/*", .method = HTTP_GET, .handler = fs_get },
        { .uri = "/api/fs/*", .method = HTTP_PUT, .handler = fs_put },
        { .uri = "/api/fs/*", .method = HTTP_DELETE, .handler = fs_del },
        { .uri = "/api/fs/rename", .method = HTTP_POST, .handler = fs_rename_op },
#if CONFIG_C5_BLE
        { .uri = "/console", .method = HTTP_GET, .handler = role_console },
        { .uri = "/input", .method = HTTP_POST, .handler = role_input },
        { .uri = "/reset", .method = HTTP_POST, .handler = role_reset },
#endif
        /* Last GET: the /ws and /api routes above match first. */
        { .uri = "/*", .method = HTTP_GET, .handler = static_get },
        { .uri = "/*", .method = HTTP_OPTIONS, .handler = opt_any },
    };
    for (size_t i = 0; i < sizeof routes / sizeof routes[0]; i++) {
        if (httpd_register_uri_handler(srv, &routes[i]) != ESP_OK)
            ESP_LOGW(TAG, "did not register %s", routes[i].uri);
    }
    ESP_LOGI(TAG, "websocket /ws, /api/fs and %s on port 80",
             web_static_has_index() ? "web assets" : "no web assets yet");
}

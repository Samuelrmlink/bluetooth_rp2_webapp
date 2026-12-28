/* Websocket and filesystem HTTP for a board that does not serve web assets.
 * The envelope matches the RP2350 API: {"id","op","params"} answers
 * {"id","ok","result"} or {"id","ok":false,"error":{"code","message"}}.
 * Files go over /api/fs, and also over the websocket as fs.read / fs.write
 * one WS_FILE_RAW chunk at a time. A chunk waits (`busy`) while a telemetry
 * event is queued, and that event is flushed first. */
#include "http_api.h"
#include "board.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "sdkconfig.h"
#include "api/json_escape.h"
#include "api/pipe_sub.h"
#include "api/topic_mask.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "ble_pex.h"
#include "ble_web.h"
#include "cfg_wifi.h"
#include "fs_lfs.h"
#include "fs/fs_untar.h"
#include "img_mgmt.h"
#include "ota_pkg_esp.h"
#include "ota/ota_tbyb.h"
#include "mdns_adv.h"
#include "net/eth_w5500.h"
#include "net/http_range.h"
#include "net/wg.h"
#include "net/ws_link.h"
#include "ota/smp.h"
#include "peer_fwd.h"
#include "peer_http_proxy.h"
#include "pex_esp_groups.h"
#include "pex_host.h"
#include "pex/pex_scan_sched.h"
#include "psram_esp.h"
#include "role_hw.h"
#include "serial_cli.h"
#include "smp_udp.h"
#include "web_static.h"
#include "wifi_sta.h"
#if CONFIG_BTGW_USBH_MAX3421
#include "usb/usbh_esp_core.h"
#endif
#if CONFIG_BTGW_SD_SPI
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include "sd_c5.h"
#endif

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
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type, Range");
    httpd_resp_set_hdr(req, "Access-Control-Expose-Headers", "Content-Range, Accept-Ranges, Content-Length");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

static esp_err_t send_416(httpd_req_t *req, uint64_t total) {
    char cr[48];
    snprintf(cr, sizeof cr, "bytes */%llu", (unsigned long long)total);
    cors(req);
    httpd_resp_set_status(req, "416 Range Not Satisfiable");
    httpd_resp_set_hdr(req, "Accept-Ranges", "bytes");
    httpd_resp_set_hdr(req, "Content-Range", cr);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, "{\"ok\":false,\"error\":\"range not satisfiable\"}", HTTPD_RESP_USE_STRLEN);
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
 * names a directory (it ends in '/'). Matches RP2350: cfg/ is accessible via
 * /api/fs and WS fs.* while static GET /cfg/<file> stays blocked in web_static.c. */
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

static bool path_is_gz(const char *p) {
    if (!p) return false;
    size_t n = strlen(p);
    return n > 3 && (p[n - 3] == '.') &&
           (p[n - 2] == 'g' || p[n - 2] == 'G') &&
           (p[n - 1] == 'z' || p[n - 1] == 'Z');
}

static esp_err_t fs_get(httpd_req_t *req) {
    char path[160];
    bool as_dir = false;
    if (!fs_rel(req, path, sizeof path, &as_dir)) return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad name\"}");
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
    char range_hdr[64] = "";
    bool has_range = (httpd_req_get_hdr_value_str(req, "Range", range_hdr, sizeof range_hdr) == ESP_OK);
    http_range_t rng;
    http_range_status_t rst = has_range ? http_range_parse_str(range_hdr, (uint64_t)sz, &rng) : HTTP_RANGE_NONE;
    if (rst == HTTP_RANGE_UNSATISFIABLE) {
        return send_416(req, (uint64_t)sz);
    }
    fs_rd_t *f = fs_open_read(path, NULL);
    if (!f) return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    cors(req);
    httpd_resp_set_hdr(req, "Accept-Ranges", "bytes");
    char content_range[64];
    uint32_t off = 0;
    uint32_t end_off = (uint32_t)sz;
    if (rst == HTTP_RANGE_OK) {
        snprintf(content_range, sizeof content_range, "bytes %llu-%llu/%llu",
                 (unsigned long long)rng.start, (unsigned long long)rng.end, (unsigned long long)sz);
        httpd_resp_set_status(req, "206 Partial Content");
        httpd_resp_set_hdr(req, "Content-Range", content_range);
        off = (uint32_t)rng.start;
        end_off = (uint32_t)(rng.start + rng.len);
    } else {
        httpd_resp_set_status(req, "200 OK");
    }
    httpd_resp_set_type(req, "application/octet-stream");
    uint8_t chunk[1024];
    esp_err_t er = ESP_OK;
    bool hdr_checked = (rst == HTTP_RANGE_OK);
    while (off < end_off) {
        uint32_t n = end_off - off > sizeof chunk ? sizeof chunk : (uint32_t)(end_off - off);
        if (fs_pread(f, off, chunk, n) != (int)n) { er = ESP_FAIL; break; }
        if (!hdr_checked) {
            hdr_checked = true;
            if (path_is_gz(path) && n >= 2 && chunk[0] == 0x1fu && chunk[1] == 0x8bu) {
                httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
            }
        }
        if (httpd_resp_send_chunk(req, (const char *)chunk, (ssize_t)n) != ESP_OK) { er = ESP_FAIL; break; }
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
    pex_esp_ui_notify_path(path, "write");
    return send_json(req, "200 OK", "{\"ok\":true}");
}

typedef struct {
    fs_untar_t untar;
    uint8_t    buf[4096];
    fs_wr_t   *wr;
    char       cur_path[140];
    bool       io_err;
    bool       allow_cfg;
} esp_untar_ctx_t;

static int esp_untar_begin_cb(void *vctx, const char *path, uint32_t size) {
    esp_untar_ctx_t *c = (esp_untar_ctx_t *)vctx;
    bool is_cfg = strcmp(path, "cfg") == 0 || strncmp(path, "cfg/", 4) == 0;
    bool is_staged = strcmp(path, "staged") == 0 || strncmp(path, "staged/", 7) == 0;
    if ((is_cfg && !c->allow_cfg) || is_staged || strstr(path, "..")) {
        fs_untar_set_err(&c->untar, "forbidden path");
        return -1;
    }
    /* On tight LittleFS volumes (e.g. 384 KB on ESP32-C6), LittleFS copy-on-write
     * keeps the old file's blocks allocated until the replacement closes, so
     * fs_open_write() can succeed and then hit ENOSPC mid-write. If free space
     * cannot hold both copies (plus 16 KB metadata headroom), delete the old
     * copy upfront so its blocks are reclaimed before writing. */
    if (fs_stat(path, NULL)) {
        uint32_t used = 0, total = 0;
        if (fs_usage(&used, &total, NULL, NULL, NULL) == 0) {
            uint32_t free_b = total > used ? (total - used) : 0u;
            if (free_b < size + 16384u) {
                (void)fs_delete(path);
            }
        }
    }
    c->wr = fs_open_write(path);
    if (!c->wr && fs_stat(path, NULL)) {
        (void)fs_delete(path);
        c->wr = fs_open_write(path);
    }
    if (!c->wr) {
        c->io_err = true;
        fs_untar_set_err(&c->untar, "fs open failed");
        return -1;
    }
    snprintf(c->cur_path, sizeof c->cur_path, "%s", path);
    return 0;
}

static int esp_untar_write_cb(void *vctx, const uint8_t *data, size_t len) {
    esp_untar_ctx_t *c = (esp_untar_ctx_t *)vctx;
    if (fs_pwrite(c->wr, data, (uint32_t)len) != 0) {
        c->io_err = true;
        fs_untar_set_err(&c->untar, "write failed");
        return -1;
    }
    return 0;
}

static int esp_untar_end_cb(void *vctx, const char *path, bool ok) {
    esp_untar_ctx_t *c = (esp_untar_ctx_t *)vctx;
    if (!c->wr) return 0;
    fs_wr_t *w = c->wr;
    c->wr = NULL;
    int err = fs_close_write(w, !ok);
    if (!ok || err != 0) {
        if (c->cur_path[0]) {
            (void)fs_delete(c->cur_path);
        }
        c->cur_path[0] = 0;
        if (ok) {
            c->io_err = true;
            fs_untar_set_err(&c->untar, "close failed");
            return -1;
        }
        return 0;
    }
    c->cur_path[0] = 0;
    pex_esp_ui_notify_path(path, "write");
    return 0;
}

static esp_err_t fs_tar_upload(httpd_req_t *req) {
    if (req->content_len == 0) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"empty body\"}");
    }
    esp_untar_ctx_t *c = calloc(1, sizeof *c);
    if (!c) {
        return send_json(req, "503 Service Unavailable", "{\"ok\":false,\"error\":\"out of memory\"}");
    }
    fs_untar_init(&c->untar, esp_untar_begin_cb, esp_untar_write_cb, esp_untar_end_cb, c);
    int left = (int)req->content_len;
    bool recv_err = false;
    int feed_err = 0;
    while (left > 0) {
        int want = left > (int)sizeof c->buf ? (int)sizeof c->buf : left;
        int n = httpd_req_recv(req, (char *)c->buf, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) { recv_err = true; break; }
        left -= n;
        feed_err = fs_untar_feed(&c->untar, c->buf, (size_t)n);
        if (feed_err < 0) break;
    }
    if (recv_err || feed_err < 0 || fs_untar_finish(&c->untar) < 0) {
        fs_untar_abort(&c->untar);
        const char *status = c->io_err ? "500 Internal Server Error" : "400 Bad Request";
        const char *emsg = recv_err ? "connection interrupted" :
                           (c->untar.err[0] ? c->untar.err : "tar upload failed");
        char esc[140];
        api_json_escape(esc, sizeof esc, emsg);
        char resp[200];
        snprintf(resp, sizeof resp, "{\"ok\":false,\"error\":\"%s\"}", esc);
        free(c);
        return send_json(req, status, resp);
    }
    char resp[96];
    snprintf(resp, sizeof resp, "{\"ok\":true,\"files\":%u,\"bytes\":%u}",
             (unsigned)c->untar.files_written, (unsigned)c->untar.bytes_written);
    free(c);
    return send_json(req, "200 OK", resp);
}

static esp_err_t fs_del(httpd_req_t *req) {
    char path[160];
    bool as_dir = false;
    if (!fs_rel(req, path, sizeof path, &as_dir) || !path[0])
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad name\"}");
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
    int err = fs_rename(from, to);
    if (err == 1) return send_json(req, "409 Conflict", "{\"ok\":false,\"error\":\"exists\"}");
    if (err < 0) {
        if (!fs_stat(from, NULL) && !fs_is_dir(from))
            return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"rename failed\"}");
    }
    pex_esp_ui_notify_path(to, "rename");
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t opt_any(httpd_req_t *req) {
    cors(req);
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

static bool query_param(const char *uri, const char *key, char *dst, size_t cap) {
    if (!uri || !key || !dst || cap == 0) return false;
    dst[0] = 0;
    const char *q = strchr(uri, '?');
    if (!q) return false;
    q++;
    size_t klen = strlen(key);
    while (*q) {
        const char *amp = strchr(q, '&');
        size_t seg = amp ? (size_t)(amp - q) : strlen(q);
        if (seg > klen && !strncmp(q, key, klen) && q[klen] == '=') {
            size_t vlen = seg - klen - 1;
            if (vlen >= cap) vlen = cap - 1;
            memcpy(dst, q + klen + 1, vlen);
            dst[vlen] = 0;
            url_decode(dst);
            return true;
        }
        if (!amp) break;
        q = amp + 1;
    }
    return false;
}

static esp_err_t psram_cache_post(httpd_req_t *req) {
    if (!psram_esp_available()) {
        return send_json(req, "503 Service Unavailable",
                         "{\"ok\":false,\"present\":false,\"error\":\"no psram\"}");
    }
    char name[64] = "", target[24] = "", sha_hex[72] = "", pin_s[16] = "";
    if (!query_param(req->uri, "name", name, sizeof name) || !name[0]) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"missing name\"}");
    }
    query_param(req->uri, "target", target, sizeof target);
    query_param(req->uri, "sha256", sha_hex, sizeof sha_hex);
    query_param(req->uri, "pin", pin_s, sizeof pin_s);
    uint8_t expect_sha[32];
    bool have_sha = false;
    if (sha_hex[0]) {
        if (!psram_esp_parse_sha256_hex(sha_hex, expect_sha)) {
            return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad sha256\"}");
        }
        have_sha = true;
    }
    uint32_t flags = (!strcmp(pin_s, "1") || !strcmp(pin_s, "true")) ? PSRAM_ESP_CACHE_FLAG_PINNED : 0u;
    int h = psram_esp_cache_begin(name, target, (uint32_t)req->content_len, flags);
    if (h < 0) {
        const char *st = (h == PSRAM_ENOMEM || h == PSRAM_ENOSPC) ? "507 Insufficient Storage"
                       : (h == PSRAM_EBUSY) ? "503 Service Unavailable" : "400 Bad Request";
        return send_json(req, st, "{\"ok\":false,\"error\":\"psram cache begin failed\"}");
    }
    uint8_t chunk[1024];
    int left = req->content_len;
    bool bad = false;
    while (left > 0) {
        int want = left > (int)sizeof chunk ? (int)sizeof chunk : left;
        int n = httpd_req_recv(req, (char *)chunk, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0 || psram_esp_cache_write(h, chunk, (uint32_t)n) != PSRAM_OK) {
            bad = true;
            break;
        }
        left -= n;
    }
    if (bad) {
        psram_esp_cache_abort(h);
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"stream write failed\"}");
    }
    int crc = psram_esp_cache_commit(h, have_sha ? expect_sha : NULL);
    if (crc == PSRAM_ECRC) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"sha256 mismatch\"}");
    }
    if (crc != PSRAM_OK) {
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"commit failed\"}");
    }
    psram_esp_cache_info_t info;
    char body[512];
    if (psram_esp_cache_stat(name, &info) == PSRAM_OK) {
        char ent[400];
        psram_esp_entry_json(&info, ent, sizeof ent);
        snprintf(body, sizeof body, "{\"ok\":true,\"entry\":%s}", ent);
    } else {
        snprintf(body, sizeof body, "{\"ok\":true}");
    }
    return send_json(req, "200 OK", body);
}

typedef struct {
    httpd_req_t *req;
    int left;
} pex_http_stream_ctx_t;

static int pex_http_stream_read(void *ctx, uint8_t *buf, size_t max_len) {
    pex_http_stream_ctx_t *s = (pex_http_stream_ctx_t *)ctx;
    if (s->left <= 0) return 0;
    int want = s->left > (int)max_len ? (int)max_len : s->left;
    for (;;) {
        int n = httpd_req_recv(s->req, (char *)buf, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) return -1;
        s->left -= n;
        return n;
    }
}

static esp_err_t pex_stream_post(httpd_req_t *req) {
    const char *prefix = "/api/pex/stream/";
    if (strncmp(req->uri, prefix, strlen(prefix)) != 0) {
        return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    }
    const char *p = req->uri + strlen(prefix);
    const char *q = strchr(p, '?');
    char name[48];
    size_t nlen = q ? (size_t)(q - p) : strlen(p);
    if (nlen == 0 || nlen >= sizeof name) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad stream name\"}");
    }
    memcpy(name, p, nlen);
    name[nlen] = 0;
    if (!pex_bus_stream_find(name)) {
        return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"no such stream\"}");
    }
    pex_http_stream_ctx_t sctx = { .req = req, .left = req->content_len };
    char reply[512];
    reply[0] = 0;
    /* Disable Wi-Fi modem sleep during active binary streaming (SWD flashing)
     * so DTIM sleep cycles do not inject 50-150 ms RTT stalls mid-transfer. */
    wifi_ps_type_t prev_ps = WIFI_PS_MIN_MODEM;
    bool ps_saved = (esp_wifi_get_ps(&prev_ps) == ESP_OK);
    if (ps_saved && prev_ps != WIFI_PS_NONE) {
        (void)esp_wifi_set_ps(WIFI_PS_NONE);
    }
    int rc = pex_bus_stream_dispatch(name, q ? q + 1 : "", (uint32_t)req->content_len,
                                     pex_http_stream_read, &sctx, reply, sizeof reply);
    if (ps_saved && prev_ps != WIFI_PS_NONE) {
        (void)esp_wifi_set_ps(prev_ps);
    }
    if (rc < 0) {
        const char *st = (rc == PEX_EINVAL) ? "400 Bad Request"
                       : (rc == PEX_EBUSY) ? "409 Conflict"
                       : (rc == PEX_ENOENT) ? "404 Not Found" : "500 Internal Server Error";
        char errbuf[256];
        snprintf(errbuf, sizeof errbuf, "{\"ok\":false,\"error\":\"%.200s\"}",
                 reply[0] ? reply : pex_strerror(rc));
        return send_json(req, st, errbuf);
    }
    return send_json(req, "200 OK", reply[0] ? reply : "{\"ok\":true}");
}

static esp_err_t pex_install_post(httpd_req_t *req) {
    if (req->content_len <= 0) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"empty body\"}");
    }
    pex_host_lock();
    pex_install_t *sess = pex_install_begin(0);
    if (!sess) {
        char msg[160];
        snprintf(msg, sizeof msg, "%.150s", pex_errmsg());
        pex_host_unlock();
        char body[224];
        snprintf(body, sizeof body, "{\"ok\":false,\"error\":\"%s\"}", msg[0] ? msg : "install begin failed");
        const char *st = strstr(msg, "busy") ? "409 Conflict"
                       : strstr(msg, "no PEX flash") ? "503 Service Unavailable" : "400 Bad Request";
        return send_json(req, st, body);
    }
    uint8_t chunk[1024];
    int left = req->content_len;
    bool already = false;
    int werr = PEX_OK;
    char errmsg[160] = "";
    while (left > 0) {
        int want = left > (int)sizeof chunk ? (int)sizeof chunk : left;
        int n = httpd_req_recv(req, (char *)chunk, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) {
            werr = PEX_EIO;
            snprintf(errmsg, sizeof errmsg, "connection closed during upload");
            break;
        }
        left -= n;
        if (already || werr != PEX_OK) continue;
        int rc = pex_install_write(sess, chunk, (uint32_t)n);
        if (rc == PEX_DONE) {
            already = true;
        } else if (rc != PEX_OK) {
            werr = rc;
            snprintf(errmsg, sizeof errmsg, "%.150s", pex_errmsg());
            /* Drain remaining bytes so the client reads our HTTP JSON error cleanly. */
        }
    }
    if (werr != PEX_OK) {
        pex_install_abort(sess);
        pex_host_unlock();
        const char *st = (werr == PEX_ENOSPC) ? "507 Insufficient Storage"
                       : (werr == PEX_EBUSY) ? "409 Conflict"
                       : (werr == PEX_EIO) ? "500 Internal Server Error" : "400 Bad Request";
        char body[224];
        snprintf(body, sizeof body, "{\"ok\":false,\"error\":\"%s\"}",
                 errmsg[0] ? errmsg : pex_strerror(werr));
        return send_json(req, st, body);
    }
    int slot = pex_install_end(sess);
    if (slot < 0) {
        snprintf(errmsg, sizeof errmsg, "%.150s", pex_errmsg());
        pex_host_unlock();
        const char *st = (slot == PEX_ENOSPC) ? "507 Insufficient Storage"
                       : (slot == PEX_EBUSY) ? "409 Conflict" : "400 Bad Request";
        char body[224];
        snprintf(body, sizeof body, "{\"ok\":false,\"error\":\"%s\"}",
                 errmsg[0] ? errmsg : pex_strerror(slot));
        return send_json(req, st, body);
    }
    pex_host_unlock();
    http_api_emit("pex.changed", "{\"reason\":\"install\"}");
    char body[160];
    snprintf(body, sizeof body,
             "{\"ok\":true,\"installed\":true,\"slot\":%d,\"already\":%s,\"bytes\":%d}",
             slot, already ? "true" : "false", req->content_len);
    return send_json(req, "200 OK", body);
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
    char esc[256];
    api_json_escape(esc, sizeof esc, msg ? msg : "");
    snprintf(dst, cap, "{\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
             id, code ? code : "error", esc);
}

static void reboot_timer(void *arg) { (void)arg; esp_restart(); }

static const char *http_status_str(int code) {
    switch (code) {
    case 409: return "409 Conflict";
    case 500: return "500 Internal Server Error";
    case 503: return "503 Service Unavailable";
    default:  return "400 Bad Request";
    }
}

static esp_err_t ota_http_pkg_err(httpd_req_t *req, const ota_pkg_last_info_t *pi, int fallback_rc) {
    char resp[256];
    if (pi->err_code == OTA_PKG_ERR_BASE_FILE) {
        char esid[48], edst[96];
        api_json_escape(esid, sizeof esid, pi->fail_step_id);
        api_json_escape(edst, sizeof edst, pi->fail_dst);
        snprintf(resp, sizeof resp,
                 "{\"ok\":false,\"error\":\"base_mismatch\",\"rc\":%d,"
                 "\"step_id\":\"%s\",\"dst\":\"%s\",\"verified_files\":%lu}",
                 pi->err_code, esid, edst, (unsigned long)pi->verified_count);
        return send_json(req, "409 Conflict", resp);
    }
    if (pi->err_code != 0) {
        char emsg[96];
        api_json_escape(emsg, sizeof emsg, pi->err_msg[0] ? pi->err_msg : "ota package failed");
        snprintf(resp, sizeof resp,
                 "{\"ok\":false,\"error\":\"%s\",\"rc\":%d,\"verified_files\":%lu}",
                 emsg, pi->err_code, (unsigned long)pi->verified_count);
        return send_json(req, "400 Bad Request", resp);
    }
    int code = 400;
    const char *msg = img_mgmt_err_str(fallback_rc, &code);
    snprintf(resp, sizeof resp, "{\"ok\":false,\"error\":\"%s\"}", msg);
    return send_json(req, http_status_str(code), resp);
}

static esp_err_t ota_http_post(httpd_req_t *req) {
    if (req->content_len <= 0) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"empty body\"}");
    }
    char qv[16] = "";
    bool allow_unsigned = query_param(req->uri, "allow_unsigned", qv, sizeof qv) &&
                          (strcmp(qv, "1") == 0 || strcmp(qv, "true") == 0);
    img_mgmt_stream_set_allow_unsigned(allow_unsigned);

    uint32_t total = (uint32_t)req->content_len;
    int brc = img_mgmt_stream_begin(total, NULL);
    if (brc != 0) {
        img_mgmt_stream_set_allow_unsigned(false);
        int code = 400;
        const char *msg = img_mgmt_err_str(brc, &code);
        char resp[128];
        snprintf(resp, sizeof resp, "{\"ok\":false,\"error\":\"%s\"}", msg);
        return send_json(req, http_status_str(code), resp);
    }

    size_t buf_cap = 4096u;
    uint8_t *buf = (uint8_t *)malloc(buf_cap);
    if (!buf) {
        buf_cap = 2048u;
        buf = (uint8_t *)malloc(buf_cap);
    }
    if (!buf) {
        img_mgmt_stream_abort();
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"out of memory\"}");
    }

    wifi_ps_type_t prev_ps = WIFI_PS_MIN_MODEM;
    bool ps_saved = (esp_wifi_get_ps(&prev_ps) == ESP_OK);
    if (ps_saved && prev_ps != WIFI_PS_NONE) {
        (void)esp_wifi_set_ps(WIFI_PS_NONE);
    }

    uint32_t left = total;
    int feed_err = 0;
    bool recv_err = false;
    int timeouts = 0;
    while (left > 0) {
        int want = left > (uint32_t)buf_cap ? (int)buf_cap : (int)left;
        int n = httpd_req_recv(req, (char *)buf, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts > 6) {
                recv_err = true;
                break;
            }
            continue;
        }
        if (n <= 0) {
            recv_err = true;
            break;
        }
        timeouts = 0;
        left -= (uint32_t)n;
        feed_err = img_mgmt_stream_feed(buf, (size_t)n);
        if (feed_err != 0) break;
    }

    free(buf);
    if (ps_saved && prev_ps != WIFI_PS_NONE) {
        (void)esp_wifi_set_ps(prev_ps);
    }

    if (recv_err || feed_err != 0) {
        ota_pkg_last_info_t pi;
        ota_pkg_esp_last_info(&pi);
        img_mgmt_stream_abort();
        if (recv_err) {
            return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"connection interrupted\"}");
        }
        return ota_http_pkg_err(req, &pi, feed_err);
    }

    uint8_t hash[32];
    memset(hash, 0, sizeof hash);
    int frc = img_mgmt_stream_finish(hash);
    ota_pkg_last_info_t pi;
    ota_pkg_esp_last_info(&pi);
    if (frc != 0) {
        return ota_http_pkg_err(req, &pi, frc);
    }

    bool is_pkg = (pi.pkg_id[0] != '\0');
    bool has_fw = is_pkg ? pi.has_fw_flash : true;
    bool do_arm = !(query_param(req->uri, "arm", qv, sizeof qv) && strcmp(qv, "0") == 0);
    bool do_reboot = query_param(req->uri, "reboot", qv, sizeof qv) &&
                     (strcmp(qv, "1") == 0 || strcmp(qv, "true") == 0);
    bool armed = false;
    bool rebooting = false;
    if (has_fw && do_arm) {
        int arc = img_mgmt_arm_inactive();
        if (arc != 0) {
            int code = 500;
            const char *msg = img_mgmt_err_str(arc, &code);
            char resp[128];
            snprintf(resp, sizeof resp, "{\"ok\":false,\"error\":\"%s\"}", msg);
            return send_json(req, http_status_str(code), resp);
        }
        armed = true;
    }
    if (has_fw && do_reboot) {
        rebooting = true;
    }

    char hhex[65];
    ota_hex_encode(hash, 32, hhex);
    char resp[288];
    snprintf(resp, sizeof resp,
             "{\"ok\":true,\"bytes\":%u,\"pkg_id\":\"%s\",\"verified_files\":%lu,"
             "\"host_fw\":%s,\"armed\":%s,\"rebooting\":%s,\"hash\":\"%s\"}",
             (unsigned)total, pi.pkg_id, (unsigned long)pi.verified_count,
             has_fw ? "true" : "false", armed ? "true" : "false",
             rebooting ? "true" : "false", hhex);
    esp_err_t er = send_json(req, "200 OK", resp);
    if (rebooting) {
        const esp_timer_create_args_t args = { .callback = reboot_timer, .name = "ota_reboot" };
        esp_timer_handle_t t = NULL;
        if (esp_timer_create(&args, &t) == ESP_OK) {
            (void)esp_timer_start_once(t, 500 * 1000);
        } else {
            ESP_LOGE(TAG, "ota reboot timer create failed");
        }
    }
    return er;
}

/* ---- Per-client Pipe Protocol v2 egress firewalls (WS, BLE-WS, Serial) -- */
typedef enum {
    HTTP_CLI_WS     = 0,
    HTTP_CLI_BLE    = 1,
    HTTP_CLI_SERIAL = 2,
} http_cli_kind_t;

#define MAX_WS_SUBS  10
#define MAX_BLE_SUBS 4

typedef struct {
    bool used;
    int fd;
    uint32_t epoch;
    pipe_sub_t sub;
} ws_sub_t;

typedef struct {
    bool used;
    uint16_t conn;
    uint32_t epoch;
    pipe_sub_t sub;
} ble_sub_t;

typedef struct {
    volatile bool active;
    uint32_t epoch;
    pipe_sub_t sub;
} serial_sub_t;

static ws_sub_t ws_subs[MAX_WS_SUBS];
static ble_sub_t ble_subs[MAX_BLE_SUBS];
static serial_sub_t serial_subs[2];
static uint32_t s_pipe_epoch = 1u;
static uint32_t evq_dropped;
static pipe_ref_t s_cur_pipe;
static long s_cur_rpc_id;

static uint32_t next_pipe_epoch(void) {
    uint32_t e = s_pipe_epoch++;
    if (s_pipe_epoch == 0u) s_pipe_epoch = 1u;
    return e;
}

static uint32_t api_now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

static void ws_sub_register(int fd, bool legacy_sub) {
    if (fd < 0 || !evq_mu) return;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    int free_i = -1;
    for (int i = 0; i < MAX_WS_SUBS; i++) {
        if (ws_subs[i].used && ws_subs[i].fd == fd) {
            pipe_sub_reset(&ws_subs[i].sub);
            if (legacy_sub) ws_subs[i].sub.core_mask = TOPIC_MASK_LEGACY_WS;
            ws_subs[i].epoch = next_pipe_epoch();
            xSemaphoreGiveRecursive(evq_mu);
            return;
        }
        if (!ws_subs[i].used && free_i < 0) free_i = i;
    }
    if (free_i >= 0) {
        ws_subs[free_i].used = true;
        ws_subs[free_i].fd = fd;
        ws_subs[free_i].epoch = next_pipe_epoch();
        pipe_sub_reset(&ws_subs[free_i].sub);
        if (legacy_sub) ws_subs[free_i].sub.core_mask = TOPIC_MASK_LEGACY_WS;
    }
    xSemaphoreGiveRecursive(evq_mu);
}

static void ws_sub_ensure(int fd) {
    if (fd < 0 || !evq_mu) return;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    int free_i = -1;
    for (int i = 0; i < MAX_WS_SUBS; i++) {
        if (ws_subs[i].used && ws_subs[i].fd == fd) {
            xSemaphoreGiveRecursive(evq_mu);
            return;
        }
        if (!ws_subs[i].used && free_i < 0) free_i = i;
    }
    if (free_i >= 0) {
        ws_subs[free_i].used = true;
        ws_subs[free_i].fd = fd;
        ws_subs[free_i].epoch = next_pipe_epoch();
        pipe_sub_reset(&ws_subs[free_i].sub);
    }
    xSemaphoreGiveRecursive(evq_mu);
}

static void ws_sub_unregister(int fd) {
    if (fd < 0 || !evq_mu) return;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_SUBS; i++) {
        if (ws_subs[i].used && ws_subs[i].fd == fd) {
            ws_subs[i].used = false;
            ws_subs[i].fd = -1;
            ws_subs[i].epoch = 0u;
            pipe_sub_reset(&ws_subs[i].sub);
        }
    }
    xSemaphoreGiveRecursive(evq_mu);
}

static void ble_sub_ensure(uint16_t conn) {
    if (!evq_mu) return;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    int free_i = -1;
    for (int i = 0; i < MAX_BLE_SUBS; i++) {
        if (ble_subs[i].used && ble_subs[i].conn == conn) {
            xSemaphoreGiveRecursive(evq_mu);
            return;
        }
        if (!ble_subs[i].used && free_i < 0) free_i = i;
    }
    if (free_i >= 0) {
        ble_subs[free_i].used = true;
        ble_subs[free_i].conn = conn;
        ble_subs[free_i].epoch = next_pipe_epoch();
        pipe_sub_reset(&ble_subs[free_i].sub);
    }
    xSemaphoreGiveRecursive(evq_mu);
}

static void ble_sub_sync(void) {
    if (!evq_mu) return;
    uint16_t live[MAX_BLE_SUBS];
    int nlive = ble_pex_ws_list_subs(live, MAX_BLE_SUBS);
    uint16_t closed[MAX_BLE_SUBS];
    int nclosed = 0;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    for (int i = 0; i < MAX_BLE_SUBS; i++) {
        if (!ble_subs[i].used) continue;
        bool found = false;
        for (int j = 0; j < nlive; j++) {
            if (live[j] == ble_subs[i].conn) { found = true; break; }
        }
        if (!found) {
            if (nclosed < MAX_BLE_SUBS) closed[nclosed++] = ble_subs[i].conn;
            ble_subs[i].used = false;
            ble_subs[i].conn = 0;
            ble_subs[i].epoch = 0u;
            pipe_sub_reset(&ble_subs[i].sub);
        }
    }
    for (int j = 0; j < nlive; j++) {
        bool exists = false;
        int free_i = -1;
        for (int i = 0; i < MAX_BLE_SUBS; i++) {
            if (ble_subs[i].used && ble_subs[i].conn == live[j]) { exists = true; break; }
            if (!ble_subs[i].used && free_i < 0) free_i = i;
        }
        if (!exists && free_i >= 0) {
            ble_subs[free_i].used = true;
            ble_subs[free_i].conn = live[j];
            ble_subs[free_i].epoch = next_pipe_epoch();
            pipe_sub_reset(&ble_subs[free_i].sub);
        }
    }
    xSemaphoreGiveRecursive(evq_mu);
    for (int k = 0; k < nclosed; k++) {
        peer_fwd_client_closed(PEER_CLI_BLE, (int32_t)closed[k]);
    }
}

void http_api_serial_open(int port_id) {
    if (port_id < 0 || port_id > 1) return;
    if (evq_mu) xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    pipe_sub_reset(&serial_subs[port_id].sub);
    serial_subs[port_id].epoch = next_pipe_epoch();
    serial_subs[port_id].active = true;
    if (evq_mu) xSemaphoreGiveRecursive(evq_mu);
}

void http_api_serial_closed(int port_id) {
    if (port_id < 0 || port_id > 1) return;
    if (evq_mu) xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    serial_subs[port_id].active = false;
    serial_subs[port_id].epoch = 0u;
    pipe_sub_reset(&serial_subs[port_id].sub);
    if (evq_mu) xSemaphoreGiveRecursive(evq_mu);
    peer_fwd_client_closed(PEER_CLI_SERIAL, port_id);
}

bool http_api_serial_wants(int port_id, uint16_t topic_bit) {
    if (port_id < 0 || port_id > 1) return false;
    return serial_subs[port_id].active && (serial_subs[port_id].sub.core_mask & topic_bit) != 0;
}

/* Caller holds evq_mu. */
static pipe_sub_t *cli_sub_ptr_locked(http_cli_kind_t kind, int id, bool create) {
    if (kind == HTTP_CLI_WS) {
        if (id < 0) return NULL;
        int free_i = -1;
        for (int i = 0; i < MAX_WS_SUBS; i++) {
            if (ws_subs[i].used && ws_subs[i].fd == id) return &ws_subs[i].sub;
            if (!ws_subs[i].used && free_i < 0) free_i = i;
        }
        if (create && free_i >= 0) {
            ws_subs[free_i].used = true;
            ws_subs[free_i].fd = id;
            ws_subs[free_i].epoch = next_pipe_epoch();
            pipe_sub_reset(&ws_subs[free_i].sub);
            return &ws_subs[free_i].sub;
        }
        return NULL;
    }
    if (kind == HTTP_CLI_BLE) {
        int free_i = -1;
        for (int i = 0; i < MAX_BLE_SUBS; i++) {
            if (ble_subs[i].used && ble_subs[i].conn == (uint16_t)id) return &ble_subs[i].sub;
            if (!ble_subs[i].used && free_i < 0) free_i = i;
        }
        if (create && free_i >= 0) {
            ble_subs[free_i].used = true;
            ble_subs[free_i].conn = (uint16_t)id;
            ble_subs[free_i].epoch = next_pipe_epoch();
            pipe_sub_reset(&ble_subs[free_i].sub);
            return &ble_subs[free_i].sub;
        }
        return NULL;
    }
    if (kind == HTTP_CLI_SERIAL && id >= 0 && id <= 1) {
        if (create && !serial_subs[id].active) {
            pipe_sub_reset(&serial_subs[id].sub);
            serial_subs[id].epoch = next_pipe_epoch();
            serial_subs[id].active = true;
        }
        return serial_subs[id].active ? &serial_subs[id].sub : NULL;
    }
    return NULL;
}

static pipe_ref_t cli_make_pipe_ref(http_cli_kind_t kind, int id) {
    pipe_ref_t ref = { 0 };
    if (!evq_mu) return ref;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    if (kind == HTTP_CLI_WS && id >= 0) {
        for (int i = 0; i < MAX_WS_SUBS; i++) {
            if (ws_subs[i].used && ws_subs[i].fd == id) {
                ref.kind   = PIPE_KIND_WS;
                ref.slot   = (uint8_t)i;
                ref.handle = (uint16_t)(id & 0xFFFF);
                ref.epoch  = ws_subs[i].epoch;
                break;
            }
        }
    } else if (kind == HTTP_CLI_BLE) {
        for (int i = 0; i < MAX_BLE_SUBS; i++) {
            if (ble_subs[i].used && ble_subs[i].conn == (uint16_t)id) {
                ref.kind   = PIPE_KIND_BLE;
                ref.slot   = (uint8_t)i;
                ref.handle = ble_subs[i].conn;
                ref.epoch  = ble_subs[i].epoch;
                break;
            }
        }
    } else if (kind == HTTP_CLI_SERIAL && id >= 0 && id <= 1 && serial_subs[id].active) {
        ref.kind   = PIPE_KIND_SERIAL;
        ref.slot   = (uint8_t)id;
        ref.handle = (uint16_t)id;
        ref.epoch  = serial_subs[id].epoch;
    }
    xSemaphoreGiveRecursive(evq_mu);
    return ref;
}

pipe_ref_t http_api_current_pipe(void) {
    return s_cur_pipe;
}

long http_api_current_rpc_id(void) {
    return s_cur_rpc_id;
}

void http_api_rebind_all_subs(void) {
    if (!evq_mu) return;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_SUBS; i++) {
        if (ws_subs[i].used) pipe_sub_rebind(&ws_subs[i].sub);
    }
    for (int i = 0; i < MAX_BLE_SUBS; i++) {
        if (ble_subs[i].used) pipe_sub_rebind(&ble_subs[i].sub);
    }
    for (int p = 0; p < 2; p++) {
        if (serial_subs[p].active) pipe_sub_rebind(&serial_subs[p].sub);
    }
    xSemaphoreGiveRecursive(evq_mu);
}

/* Caller holds evq_mu. */
static bool ws_any_wants_core_locked(uint16_t bit) {
    for (int i = 0; i < MAX_WS_SUBS; i++) {
        if (ws_subs[i].used && (ws_subs[i].sub.core_mask & bit)) return true;
    }
    return false;
}

static bool ble_any_wants_core_locked(uint16_t bit) {
    for (int i = 0; i < MAX_BLE_SUBS; i++) {
        if (ble_subs[i].used && (ble_subs[i].sub.core_mask & bit)) return true;
    }
    return false;
}

static bool serial_any_wants_core_locked(uint16_t bit) {
    for (int p = 0; p < 2; p++) {
        if (serial_subs[p].active && (serial_subs[p].sub.core_mask & bit)) return true;
    }
    return false;
}

static bool ws_any_wants_pex_locked(int slot, int ev_id) {
    for (int i = 0; i < MAX_WS_SUBS; i++) {
        if (ws_subs[i].used && pipe_sub_wants_pex(&ws_subs[i].sub, slot, ev_id)) return true;
    }
    return false;
}

static bool ble_any_wants_pex_locked(int slot, int ev_id) {
    for (int i = 0; i < MAX_BLE_SUBS; i++) {
        if (ble_subs[i].used && pipe_sub_wants_pex(&ble_subs[i].sub, slot, ev_id)) return true;
    }
    return false;
}

static bool serial_any_wants_pex_locked(int slot, int ev_id) {
    for (int p = 0; p < 2; p++) {
        if (serial_subs[p].active && pipe_sub_wants_pex(&serial_subs[p].sub, slot, ev_id)) return true;
    }
    return false;
}

static bool any_client_wants(uint16_t bit) {
    if (!evq_mu || !bit) return false;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    bool want = ws_any_wants_core_locked(bit) || ble_any_wants_core_locked(bit) ||
                serial_any_wants_core_locked(bit);
    xSemaphoreGiveRecursive(evq_mu);
    return want;
}

bool http_api_any_wants_pex(int slot, int ev_id) {
    if (!evq_mu) return false;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    bool want = ws_any_wants_pex_locked(slot, ev_id) ||
                ble_any_wants_pex_locked(slot, ev_id) ||
                serial_any_wants_pex_locked(slot, ev_id);
    xSemaphoreGiveRecursive(evq_mu);
    return want;
}

int http_api_client_count(void) {
    if (!evq_mu) return 0;
    int n = 0;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    for (int i = 0; i < MAX_WS_SUBS; i++) if (ws_subs[i].used) n++;
    for (int i = 0; i < MAX_BLE_SUBS; i++) if (ble_subs[i].used) n++;
    for (int p = 0; p < 2; p++) if (serial_subs[p].active) n++;
    xSemaphoreGiveRecursive(evq_mu);
    return n;
}

static int op_sys(const char *op, const char *frame, char *dst, size_t cap,
                  const char **err, http_cli_kind_t cli_kind, int cli_id) {
    (void)err;
    if (!strcmp(op, "sys.services")) {
        int compact = 0;
        pex_json_bool(frame, "params.compact", &compact);
        pipe_catalog_format_json(compact != 0, dst, cap);
        return 0;
    }
    if (!strcmp(op, "sys.sub") || !strcmp(op, "sys.unsub")) {
        bool is_unsub = (op[4] == 'u');
        size_t pl = 0;
        const char *pv = pex_json_find(frame, "params", &pl);
        char pbuf[512];
        if (pv && pl < sizeof pbuf) {
            memcpy(pbuf, pv, pl);
            pbuf[pl] = '\0';
        } else {
            strcpy(pbuf, "{}");
        }
        pipe_sub_t snap;
        pipe_sub_reset(&snap);
        if (evq_mu) {
            xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
            pipe_sub_t *sub = cli_sub_ptr_locked(cli_kind, cli_id, true);
            if (sub) {
                pipe_sub_apply_json(sub, pbuf, is_unsub);
                snap = *sub;
            }
            xSemaphoreGiveRecursive(evq_mu);
        }
        pipe_sub_format_json(&snap, dst, cap);
        return 0;
    }
    if (!strcmp(op, "sys.ping")) {
        uint16_t cur = 0u;
        if (evq_mu) {
            xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
            pipe_sub_t *sub = cli_sub_ptr_locked(cli_kind, cli_id, false);
            if (sub) cur = sub->core_mask;
            xSemaphoreGiveRecursive(evq_mu);
        }
        snprintf(dst, cap, "{\"uptime_ms\":%llu,\"dropped\":%lu,\"sub_mask\":%u,\"rev\":%lu}",
                 (unsigned long long)(esp_timer_get_time() / 1000),
                 (unsigned long)evq_dropped, (unsigned)cur,
                 (unsigned long)pipe_catalog_rev());
        return 0;
    }
    if (!strcmp(op, "sys.info")) {
        uint32_t fs_used = 0, fs_total = 0, fs_blk = 4096, fs_blks = 0, fs_ublks = 0;
        bool fs_ok = fs_usage(&fs_used, &fs_total, &fs_blk, &fs_blks, &fs_ublks) == 0;
        char ps_buf[220];
        psram_esp_info_json(ps_buf, sizeof ps_buf);
        const esp_app_desc_t *app = esp_app_get_description();
        const char *ver = (app && app->version[0]) ? app->version : "dev";
#ifndef BTGW_ARCH_STR
#define BTGW_ARCH_STR BTGW_BOARD
#endif
#ifndef BTGW_CPU_STR
#define BTGW_CPU_STR "RISC-V"
#endif
#ifndef BTGW_PEX_ARCH_STR
#define BTGW_PEX_ARCH_STR BTGW_PEX_ARCH
#endif
#ifndef BTGW_BUILD_NUMBER
#define BTGW_BUILD_NUMBER "dev-" BTGW_BOARD
#endif
#ifndef BTGW_GIT_SHA_STR
#define BTGW_GIT_SHA_STR ""
#endif
#ifndef BTGW_GIT_BRANCH_STR
#define BTGW_GIT_BRANCH_STR ""
#endif
#ifndef BTGW_BUILD_DATE_STR
#define BTGW_BUILD_DATE_STR __DATE__ " " __TIME__
#endif
#ifndef BTGW_COMPILER_STR
#define BTGW_COMPILER_STR ""
#endif
#ifndef BTGW_SDK_STR
#define BTGW_SDK_STR ""
#endif
#ifndef BTGW_BUILD_TYPE_STR
#define BTGW_BUILD_TYPE_STR ""
#endif
        const char *sdk_str = (BTGW_SDK_STR[0]) ? BTGW_SDK_STR : ((app && app->idf_ver[0]) ? app->idf_ver : "");
        _Static_assert(SMP_BUF == 1600, "smp_max must match SMP_BUF");
        snprintf(dst, cap,
                 "{\"firmware\":\"" BTGW_FIRMWARE "\",\"board\":\"" BTGW_BOARD "\",\"arch\":\"" BTGW_ARCH_STR "\",\"version\":\"%s\","
                 "\"build_number\":\"" BTGW_BUILD_NUMBER "\",\"build\":{\"number\":\"" BTGW_BUILD_NUMBER "\","
                 "\"arch\":\"" BTGW_ARCH_STR "\",\"cpu\":\"" BTGW_CPU_STR "\",\"pex_arch\":\"" BTGW_PEX_ARCH_STR "\","
                 "\"git\":\"" BTGW_GIT_SHA_STR "\",\"branch\":\"" BTGW_GIT_BRANCH_STR "\","
                 "\"date\":\"" BTGW_BUILD_DATE_STR "\",\"compiler\":\"" BTGW_COMPILER_STR "\","
                 "\"sdk\":\"%s\",\"type\":\"" BTGW_BUILD_TYPE_STR "\"},\"uptime_ms\":%llu,"
#if CONFIG_C5_BLE
                 "\"assets\":%d,\"hostname\":\"%s\",\"smp_max\":1600,\"transports\":[\"wifi\",\"le\"],\"clients\":%d,"
#else
                 "\"assets\":%d,\"hostname\":\"%s\",\"smp_max\":1600,\"transports\":[\"wifi\"],\"clients\":%d,"
#endif
#if CONFIG_BTGW_USBH_MAX3421
                 "\"modules\":[\"fs\",\"wifi\",\"mdns\",\"pex\",\"ota\",\"launch\",\"ui\",\"psram\",\"eth\",\"usb\"%s%s%s],"
#else
                 "\"modules\":[\"fs\",\"wifi\",\"mdns\",\"pex\",\"ota\",\"launch\",\"ui\",\"psram\",\"eth\"%s%s%s],"
#endif
                 "\"events\":[\"fs.changed\",\"pex.changed\",\"sys.sub\",\"sys.ping\",\"eth.state\""
#if CONFIG_BTGW_WIREGUARD
                 ",\"wg.state\""
#endif
#if CONFIG_BTGW_SD_SPI
                 ",\"sd.state\",\"sd.progress\""
#endif
                 "],"
                 "\"fs\":{\"mounted\":%s,\"block\":%lu,\"size\":%lu,\"used\":%lu,\"free\":%lu,\"blocks\":%lu,\"used_blocks\":%lu},"
                 "\"psram\":%s}",
                 ver, sdk_str,
                 (unsigned long long)(esp_timer_get_time() / 1000), web_static_has_index() ? 1 : 0,
                 mdns_adv_hostname(), http_api_client_count(),
#if CONFIG_C5_BLE
                 ",\"bt\",\"scan\"",
#else
                 "",
#endif
#if CONFIG_BTGW_SD_SPI
                 ",\"sd\"",
#else
                 "",
#endif
#if CONFIG_BTGW_WIREGUARD
                 ",\"wg\""
#else
                 ""
#endif
                 , fs_ok ? "true" : "false",
                 (unsigned long)fs_blk, (unsigned long)fs_total, (unsigned long)fs_used,
                 (unsigned long)(fs_total >= fs_used ? fs_total - fs_used : 0u),
                 (unsigned long)fs_blks, (unsigned long)fs_ublks, ps_buf);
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
        static const char *const TASKS[] = {
            "poll", "eth", "smp", "httpd", "nimble_host", "tiT", "wifi", "main"
#if CONFIG_BTGW_USBH_MAX3421
            , "usbh"
#endif
        };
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
        if (!pex_json_str(frame, "params.name", name, sizeof name) || !name[0]) { *err = "need \"name\""; return -1; }
        for (const char *q = name; *q; q++) {
            bool ok = (*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') ||
                      (*q >= '0' && *q <= '9') || *q == '_' || *q == '-';
            if (!ok) { *err = "name must be letters, digits, underscore or dash"; return -1; }
        }
        char *body = (char *)malloc(1024u);
        if (!body) { *err = "out of memory"; return -1; }
        if (!pex_json_str(frame, "params.body", body, 1024u)) {
            free(body);
            *err = "need \"body\" (the file contents, as a JSON string)";
            return -1;
        }
        char path[64];
        snprintf(path, sizeof path, "cfg/%s.json", name);
        size_t len = strlen(body);
        int w = fs_write_file(path, body, len);
        memset(body, 0, len);
        free(body);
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
        int save_only = 0;
        pex_json_bool(frame, "params.save_only", &save_only);
        if (save_only) {
            if (!cfg_net_upsert(ssid, have ? psk : "")) { *err = "the credential store refused that ssid/psk"; return -1; }
            cfg_tick();
            snprintf(dst, cap, "{\"saved\":true,\"joining\":false,\"ssid\":\"%s\"}", ssid);
            return 0;
        }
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

static void fs_norm_path(char *p);

#if CONFIG_BTGW_SD_SPI
static bool fs_is_sd_path(const char *path, const char **rel_out) {
    if (!path) return false;
    if (strcmp(path, "sd") == 0) {
        if (rel_out) *rel_out = "";
        return true;
    }
    if (strncmp(path, "sd/", 3) == 0) {
        if (rel_out) *rel_out = path + 3;
        return true;
    }
    return false;
}

static int sd_mkdir_p_vfs(const char *rel) {
    if (!rel || !rel[0]) return 0;
    char tmp[160];
    if (snprintf(tmp, sizeof tmp, "%s", rel) >= (int)sizeof tmp) return -1;
    for (char *p = tmp; ; p++) {
        if (*p == '/' || *p == '\0') {
            char saved = *p;
            *p = '\0';
            if (tmp[0]) {
                char vpath[180];
                if (!sd_c5_vfs_path(tmp, vpath, sizeof vpath)) return -1;
                struct stat st;
                if (stat(vpath, &st) != 0) {
                    if (mkdir(vpath, 0755) != 0 && errno != EEXIST) return -1;
                } else if (!S_ISDIR(st.st_mode)) {
                    return -1;
                }
            }
            *p = saved;
            if (!saved) break;
        }
    }
    return 0;
}

static int sd_ensure_parent_vfs(const char *rel) {
    if (!rel) return 0;
    const char *slash = strrchr(rel, '/');
    if (!slash || slash == rel) return 0;
    char parent[160];
    size_t len = (size_t)(slash - rel);
    if (len >= sizeof parent) return -1;
    memcpy(parent, rel, len);
    parent[len] = '\0';
    return sd_mkdir_p_vfs(parent);
}

static int sd_file_hash_vfs(const char *vpath, uint32_t *out) {
    FILE *fp = fopen(vpath, "rb");
    if (!fp) return -1;
    uint32_t h = 2166136261u;
    uint8_t buf[256];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        h = fnv1a_feed(h, buf, n);
    }
    int err = ferror(fp);
    fclose(fp);
    if (err) return -1;
    *out = h;
    return 0;
}

static bool sd_http_rel(const httpd_req_t *req, char *dst, size_t cap, bool *dir) {
    const char *uri = req->uri;
    if (strncmp(uri, "/api/sd/files", 13) != 0) return false;
    const char *p = uri + 13;
    if (*p && *p != '/' && *p != '?') return false;
    if (*p == '/') p++;
    snprintf(dst, cap, "%s", p);
    char *q = strchr(dst, '?');
    if (q) *q = 0;
    size_t n = strlen(dst);
    *dir = n > 0 && dst[n - 1] == '/';
    if (*dir) dst[n - 1] = 0;
    url_decode(dst);
    if (strstr(dst, "..") || strchr(dst, '\\') || strchr(dst, ':')) return false;
    return true;
}

static esp_err_t sd_status_get(httpd_req_t *req) {
    char *jbuf = (char *)malloc(1280);
    if (!jbuf) return httpd_resp_send_500(req);
    int n = sd_c5_status_json(jbuf, 1280);
    if (n < 0) {
        free(jbuf);
        return httpd_resp_send_500(req);
    }
    cors(req);
    httpd_resp_set_type(req, "application/json");
    esp_err_t rc = httpd_resp_send(req, jbuf, n);
    free(jbuf);
    return rc;
}

static esp_err_t sd_files_get(httpd_req_t *req) {
    char rel[160];
    bool as_dir = false;
    if (!sd_http_rel(req, rel, sizeof rel, &as_dir)) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad path\"}");
    }
    if (!sd_c5_mounted()) {
        return send_json(req, "503 Service Unavailable", "{\"ok\":false,\"error\":\"SD card not mounted\"}");
    }
    char vpath[180];
    if (!sd_c5_vfs_path(rel, vpath, sizeof vpath)) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad path\"}");
    }
    struct stat st;
    bool have_st = (stat(vpath, &st) == 0);
    if (!rel[0] || as_dir || (have_st && S_ISDIR(st.st_mode))) {
        if (rel[0] && (!have_st || !S_ISDIR(st.st_mode))) {
            return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
        }
        DIR *dp = opendir(vpath);
        if (!dp) return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
        xSemaphoreTakeRecursive(mu, portMAX_DELAY);
        size_t o = (size_t)snprintf(out_buf, OUT_SZ, "{\"ok\":true,\"files\":[");
        bool first = true;
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char ep[sizeof vpath + sizeof de->d_name + 2u];
            snprintf(ep, sizeof ep, "%s/%s", vpath, de->d_name);
            struct stat est;
            bool is_dir = false;
            size_t sz = 0;
            if (stat(ep, &est) == 0) {
                is_dir = S_ISDIR(est.st_mode);
                sz = is_dir ? 0u : (size_t)est.st_size;
            }
            char esc[200];
            api_json_escape(esc, sizeof esc, de->d_name);
            int w = snprintf(out_buf + o, OUT_SZ - o,
                             "%s{\"name\":\"%s\",\"size\":%lu,\"dir\":%s}",
                             first ? "" : ",", esc, (unsigned long)sz, is_dir ? "true" : "false");
            if (w < 0 || o + (size_t)w + 4u >= OUT_SZ) break;
            o += (size_t)w;
            first = false;
        }
        closedir(dp);
        snprintf(out_buf + o, OUT_SZ - o, "]}");
        esp_err_t e = send_json(req, "200 OK", out_buf);
        xSemaphoreGiveRecursive(mu);
        return e;
    }
    if (!have_st) return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    uint64_t total = st.st_size > 0 ? (uint64_t)st.st_size : 0u;
    char range_hdr[64] = "";
    bool has_range = (httpd_req_get_hdr_value_str(req, "Range", range_hdr, sizeof range_hdr) == ESP_OK);
    http_range_t rng;
    http_range_status_t rst = has_range ? http_range_parse_str(range_hdr, total, &rng) : HTTP_RANGE_NONE;
    if (rst == HTTP_RANGE_UNSATISFIABLE) {
        return send_416(req, total);
    }
    FILE *fp = fopen(vpath, "rb");
    if (!fp) return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    if (rst == HTTP_RANGE_OK && rng.start > 0) {
        if (rng.start > (uint64_t)LONG_MAX || fseek(fp, (long)rng.start, SEEK_SET) != 0) {
            fclose(fp);
            return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"seek failed\"}");
        }
    }
    cors(req);
    httpd_resp_set_hdr(req, "Accept-Ranges", "bytes");
    char content_range[64];
    uint64_t left = total;
    if (rst == HTTP_RANGE_OK) {
        snprintf(content_range, sizeof content_range, "bytes %llu-%llu/%llu",
                 (unsigned long long)rng.start, (unsigned long long)rng.end, (unsigned long long)total);
        httpd_resp_set_status(req, "206 Partial Content");
        httpd_resp_set_hdr(req, "Content-Range", content_range);
        left = rng.len;
    } else {
        httpd_resp_set_status(req, "200 OK");
    }
    httpd_resp_set_type(req, "application/octet-stream");
    uint8_t chunk[1024];
    esp_err_t er = ESP_OK;
    bool hdr_checked = (rst == HTTP_RANGE_OK);
    while (rst == HTTP_RANGE_OK ? (left > 0) : true) {
        size_t want = sizeof chunk;
        if (rst == HTTP_RANGE_OK && left < want) want = (size_t)left;
        size_t n = fread(chunk, 1, want, fp);
        if (n == 0) {
            if (rst == HTTP_RANGE_OK && left > 0) er = ESP_FAIL;
            break;
        }
        if (!hdr_checked) {
            hdr_checked = true;
            if (path_is_gz(rel) && n >= 2 && chunk[0] == 0x1fu && chunk[1] == 0x8bu) {
                httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
            }
        }
        if (httpd_resp_send_chunk(req, (const char *)chunk, (ssize_t)n) != ESP_OK) { er = ESP_FAIL; break; }
        if (rst == HTTP_RANGE_OK) left -= n;
    }
    if (ferror(fp)) er = ESP_FAIL;
    fclose(fp);
    if (er == ESP_OK) httpd_resp_send_chunk(req, NULL, 0);
    return er;
}

static esp_err_t sd_files_put(httpd_req_t *req) {
    char rel[160];
    bool as_dir = false;
    if (!sd_http_rel(req, rel, sizeof rel, &as_dir) || !rel[0]) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad path\"}");
    }
    if (!sd_c5_mounted()) {
        return send_json(req, "503 Service Unavailable", "{\"ok\":false,\"error\":\"SD card not mounted\"}");
    }
    if (as_dir) {
        if (sd_mkdir_p_vfs(rel) != 0) {
            return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"mkdir failed\"}");
        }
        return send_json(req, "200 OK", "{\"ok\":true,\"dir\":true}");
    }
    if (sd_ensure_parent_vfs(rel) != 0) {
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"parent mkdir failed\"}");
    }
    char vpath[180];
    if (!sd_c5_vfs_path(rel, vpath, sizeof vpath)) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad path\"}");
    }
    FILE *fp = fopen(vpath, "wb");
    if (!fp) return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"open failed\"}");
    int left = req->content_len;
    char chunk[1024];
    bool bad = false;
    while (left > 0) {
        int n = httpd_req_recv(req, chunk, left > (int)sizeof chunk ? (int)sizeof chunk : left);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0 || fwrite(chunk, 1, (size_t)n, fp) != (size_t)n) { bad = true; break; }
        left -= n;
    }
    if (fclose(fp) != 0 || bad) {
        if (bad) unlink(vpath);
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"write failed\"}");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t sd_files_del(httpd_req_t *req) {
    char rel[160];
    bool as_dir = false;
    if (!sd_http_rel(req, rel, sizeof rel, &as_dir) || !rel[0]) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad path\"}");
    }
    if (!sd_c5_mounted()) {
        return send_json(req, "503 Service Unavailable", "{\"ok\":false,\"error\":\"SD card not mounted\"}");
    }
    char vpath[180];
    if (!sd_c5_vfs_path(rel, vpath, sizeof vpath)) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad path\"}");
    }
    struct stat st;
    if (stat(vpath, &st) != 0) {
        return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    }
    int rc = S_ISDIR(st.st_mode) ? rmdir(vpath) : unlink(vpath);
    if (rc != 0) {
        if (errno == ENOTEMPTY) {
            return send_json(req, "409 Conflict", "{\"ok\":false,\"error\":\"directory not empty\"}");
        }
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"delete failed\"}");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static int recv_small_body(httpd_req_t *req, char *buf, size_t cap) {
    int n = req->content_len;
    if (n < 0 || (size_t)n >= cap) return -1;
    int got = 0;
    while (got < n) {
        int r = httpd_req_recv(req, buf + got, n - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) return -1;
        got += r;
    }
    buf[got] = 0;
    return got;
}

static esp_err_t sd_rename_post(httpd_req_t *req) {
    if (!sd_c5_mounted()) {
        return send_json(req, "503 Service Unavailable", "{\"ok\":false,\"error\":\"SD card not mounted\"}");
    }
    char body[384];
    if (recv_small_body(req, body, sizeof body) <= 0) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad request\"}");
    }
    char from[140], to[140];
    if (!pex_json_str(body, "from", from, sizeof from) || !pex_json_str(body, "to", to, sizeof to)) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"need from and to\"}");
    }
    fs_norm_path(from);
    fs_norm_path(to);
    char vfrom[180], vto[180];
    if (!from[0] || !to[0] || !sd_c5_vfs_path(from, vfrom, sizeof vfrom) || !sd_c5_vfs_path(to, vto, sizeof vto)) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad path\"}");
    }
    struct stat st;
    if (stat(vfrom, &st) != 0) return send_json(req, "404 Not Found", "{\"ok\":false,\"error\":\"not found\"}");
    if (stat(vto, &st) == 0) return send_json(req, "409 Conflict", "{\"ok\":false,\"error\":\"exists\"}");
    if (sd_ensure_parent_vfs(to) != 0 || rename(vfrom, vto) != 0) {
        return send_json(req, "500 Internal Server Error", "{\"ok\":false,\"error\":\"rename failed\"}");
    }
    return send_json(req, "200 OK", "{\"ok\":true}");
}

static esp_err_t sd_format_post(httpd_req_t *req) {
    char body[192] = "{}";
    if (req->content_len > 0 && recv_small_body(req, body, sizeof body) < 0) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad request\"}");
    }
    char fs[16] = "";
    int64_t cluster = 0;
    pex_json_str(body, "fs", fs, sizeof fs);
    pex_json_int(body, "cluster", &cluster);
    char err[96] = "";
    if (!sd_c5_format_start(fs, cluster > 0 ? (uint32_t)cluster : 0u, err, sizeof err)) {
        char esc[128], out[192];
        api_json_escape(esc, sizeof esc, err[0] ? err : "format rejected");
        snprintf(out, sizeof out, "{\"ok\":false,\"error\":\"%s\"}", esc);
        const char *st = strstr(err, "running") ? "409 Conflict"
                       : strstr(err, "no card") ? "503 Service Unavailable" : "400 Bad Request";
        return send_json(req, st, out);
    }
    return send_json(req, "202 Accepted", "{\"ok\":true}");
}

static esp_err_t sd_bench_post(httpd_req_t *req) {
    char body[128] = "{}";
    if (req->content_len > 0 && recv_small_body(req, body, sizeof body) < 0) {
        return send_json(req, "400 Bad Request", "{\"ok\":false,\"error\":\"bad request\"}");
    }
    int64_t mb = 10;
    pex_json_int(body, "mb", &mb);
    char err[96] = "";
    if (!sd_c5_bench_start(mb > 0 ? (uint32_t)mb : 10u, err, sizeof err)) {
        char esc[128], out[192];
        api_json_escape(esc, sizeof esc, err[0] ? err : "bench rejected");
        snprintf(out, sizeof out, "{\"ok\":false,\"error\":\"%s\"}", esc);
        const char *st = strstr(err, "running") ? "409 Conflict"
                       : strstr(err, "mounted") ? "503 Service Unavailable" : "400 Bad Request";
        return send_json(req, st, out);
    }
    return send_json(req, "202 Accepted", "{\"ok\":true}");
}

static int op_sd(const char *op, const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    if (!strcmp(op, "sd.format")) {
        char fs[16] = "";
        int64_t cluster = 0;
        pex_json_str(frame, "params.fs", fs, sizeof fs);
        pex_json_int(frame, "params.cluster", &cluster);
        static char sd_err[96];
        sd_err[0] = 0;
        if (!sd_c5_format_start(fs, cluster > 0 ? (uint32_t)cluster : 0u, sd_err, sizeof sd_err)) {
            *code = "sd_error";
            *err = sd_err[0] ? sd_err : "format rejected";
            return -1;
        }
        snprintf(dst, cap, "{\"ok\":true}");
        return 0;
    }
    if (!strcmp(op, "sd.bench")) {
        int64_t mb = 10;
        pex_json_int(frame, "params.mb", &mb);
        static char sd_err[96];
        sd_err[0] = 0;
        if (!sd_c5_bench_start(mb > 0 ? (uint32_t)mb : 10u, sd_err, sizeof sd_err)) {
            *code = "sd_error";
            *err = sd_err[0] ? sd_err : "bench rejected";
            return -1;
        }
        snprintf(dst, cap, "{\"ok\":true}");
        return 0;
    }
    if (!strcmp(op, "sd.remount")) {
        (void)sd_c5_remount();
    } else if (strcmp(op, "sd.status") != 0) {
        *code = "unknown_op";
        *err = "not supported on this image";
        return -1;
    }
    if (sd_c5_status_json(dst, cap) < 0) {
        *err = "status too large";
        return -1;
    }
    return 0;
}
#endif

static int op_fs_stat(const char *frame, char *dst, size_t cap, const char **err) {
    char one_path[140];
    if (pex_json_str(frame, "params.path", one_path, sizeof one_path)) {
        fs_norm_path(one_path);
        if (!one_path[0]) {
            snprintf(dst, cap, "{\"path\":\"\",\"exists\":true,\"dir\":true,\"size\":0}");
            return 0;
        }
#if CONFIG_BTGW_SD_SPI
        const char *sd_rel = NULL;
        if (fs_is_sd_path(one_path, &sd_rel)) {
            char vpath[180];
            struct stat st;
            bool ok = sd_c5_mounted() && sd_c5_vfs_path(sd_rel, vpath, sizeof vpath) && stat(vpath, &st) == 0;
            bool is_dir = ok && S_ISDIR(st.st_mode);
            snprintf(dst, cap, "{\"path\":\"%s\",\"exists\":%s,\"dir\":%s,\"size\":%lu}",
                     one_path, ok ? "true" : "false", is_dir ? "true" : "false",
                     (unsigned long)(ok && !is_dir ? st.st_size : 0));
            return 0;
        }
#endif
        size_t sz = 0;
        bool is_file = fs_stat(one_path, &sz);
        bool is_dir = !is_file && fs_is_dir(one_path);
        bool exists = is_file || is_dir;
        snprintf(dst, cap, "{\"path\":\"%s\",\"exists\":%s,\"dir\":%s,\"size\":%u}",
                 one_path, exists ? "true" : "false", is_dir ? "true" : "false",
                 (unsigned)(is_file ? sz : 0u));
        return 0;
    }
    int n = pex_json_len(frame, "params.paths");
    if (n < 0) { *err = "need \"paths\""; return -1; }
    if (n > 32) { *err = "at most 32 paths"; return -1; }
    size_t o = (size_t)snprintf(dst, cap, "{\"files\":[");
    for (int i = 0; i < n; i++) {
        char key[32], path[140];
        snprintf(key, sizeof key, "params.paths.%d", i);
        if (!pex_json_str(frame, key, path, sizeof path)) { *err = "need \"paths\""; return -1; }
        fs_norm_path(path);
        size_t sz = 0;
        bool ok = false;
        uint32_t h = 0;
        bool hashed = false;
#if CONFIG_BTGW_SD_SPI
        const char *sd_rel = NULL;
        if (fs_is_sd_path(path, &sd_rel)) {
            char vpath[180];
            struct stat st;
            if (sd_c5_mounted() && sd_rel[0] && sd_c5_vfs_path(sd_rel, vpath, sizeof vpath) &&
                stat(vpath, &st) == 0 && !S_ISDIR(st.st_mode)) {
                ok = true;
                sz = (size_t)st.st_size;
                hashed = (sd_file_hash_vfs(vpath, &h) == 0);
            }
        } else
#endif
        {
            ok = fs_stat(path, &sz);
            hashed = ok && file_hash(path, sz, &h) == 0;
        }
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

/* Events the websocket pushes. Each entry stores an evq_hdr_t followed by the
 * JSON text. A line that does not fit drops the oldest lines first; a line
 * longer than the whole queue is dropped. Fast-path short-circuits when no
 * connected pipe allows the event under Pipe Protocol v2. */
enum {
    EVQ_MODE_CORE = 0,
    EVQ_MODE_PEX  = 1,
    EVQ_MODE_TO   = 2,
};

typedef struct {
    uint16_t len;
    uint16_t core_bit;
    uint8_t  mode;
    uint8_t  slot;
    uint8_t  ev_id;
    uint8_t  rate;
    int32_t  target_fd;
    uint32_t target_epoch;
} evq_hdr_t;

#define EVQ_HDR ((size_t)sizeof(evq_hdr_t))
static uint8_t *evq;
static size_t evq_used;
static int tel_n;
static int flush_posted;
static int64_t next_tel;

/* Explicit UI/gateway scan window (scan.start / scan.stop). Background PEX
 * driver hunts (e.g. Anker periodic scan) do not emit scan.device. */
static bool gw_scan_active;
static int64_t gw_scan_until_us;
static pipe_ref_t gw_scan_origin;
static long gw_scan_rid;

/* BLE-WS (NUS) async event FIFO. */
typedef struct {
    uint16_t len;
    uint16_t core_bit;
    uint16_t target_conn; /* BLE_CONN_ALL or specific conn_handle */
    uint8_t  mode;
    uint8_t  slot;
    uint8_t  ev_id;
    uint8_t  rate;
    uint32_t target_epoch; /* 0 = ignore epoch (peer_fwd), >0 = match epoch */
} ble_evq_hdr_t;

#define BLE_EVQ_BYTES 3584u
#define BLE_EVQ_HDR   ((size_t)sizeof(ble_evq_hdr_t))
#define BLE_CONN_ALL  0xFFFFu
static uint8_t *ble_evq;
static size_t ble_evq_used;
static int ble_evq_n;

static int dispatch_op(const char *frame, char *dst, size_t cap,
                       http_cli_kind_t cli_kind, int cli_id);

/* Caller holds evq_mu. */
static void ble_evq_drop_first(bool count_drop) {
    if (ble_evq_n <= 0 || ble_evq_used < BLE_EVQ_HDR) { ble_evq_used = 0; ble_evq_n = 0; return; }
    ble_evq_hdr_t h;
    memcpy(&h, ble_evq, BLE_EVQ_HDR);
    size_t n = BLE_EVQ_HDR + (size_t)h.len;
    if (n > ble_evq_used) n = ble_evq_used;
    memmove(ble_evq, ble_evq + n, ble_evq_used - n);
    ble_evq_used -= n;
    ble_evq_n--;
    if (count_drop) evq_dropped++;
}

static int ws_file_frame(const char *frame) {
    char op[48];
    if (!pex_json_str(frame, "op", op, sizeof op)) return 0;
    return strcmp(op, "fs.read") == 0 || strcmp(op, "fs.write") == 0 ||
           strcmp(op, "fs.untar.chunk") == 0;
}

/* Caller holds evq_mu. */
static void evq_drop_first(bool count_drop) {
    if (tel_n <= 0 || evq_used < EVQ_HDR) { evq_used = 0; tel_n = 0; return; }
    evq_hdr_t h;
    memcpy(&h, evq, EVQ_HDR);
    size_t n = EVQ_HDR + (size_t)h.len;
    if (n > evq_used) n = evq_used;
    memmove(evq, evq + n, evq_used - n);
    evq_used -= n;
    tel_n--;
    if (count_drop) evq_dropped++;
}

/* Caller holds evq_mu. Push one already-formatted line into evq. */
static void evq_push_locked(const evq_hdr_t *h, const char *line) {
    if (!evq || !line || !h->len || (size_t)h->len + EVQ_HDR > EVQ_BYTES) return;
    while (tel_n > 0 && evq_used + EVQ_HDR + (size_t)h->len > EVQ_BYTES) evq_drop_first(true);
    if (evq_used + EVQ_HDR + (size_t)h->len <= EVQ_BYTES) {
        uint8_t *at = evq + evq_used;
        memcpy(at, h, EVQ_HDR);
        memcpy(at + EVQ_HDR, line, h->len);
        evq_used += EVQ_HDR + (size_t)h->len;
        tel_n++;
    }
}

/* Caller holds evq_mu. Push one already-formatted line into ble_evq. */
static void ble_evq_push_hdr_locked(const ble_evq_hdr_t *h, const char *line) {
    if (!ble_evq || !line || !h->len || (size_t)h->len + BLE_EVQ_HDR > BLE_EVQ_BYTES) return;
    while (ble_evq_n > 0 && ble_evq_used + BLE_EVQ_HDR + (size_t)h->len > BLE_EVQ_BYTES)
        ble_evq_drop_first(true);
    if (ble_evq_used + BLE_EVQ_HDR + (size_t)h->len <= BLE_EVQ_BYTES) {
        uint8_t *bat = ble_evq + ble_evq_used;
        memcpy(bat, h, BLE_EVQ_HDR);
        memcpy(bat + BLE_EVQ_HDR, line, h->len);
        ble_evq_used += BLE_EVQ_HDR + (size_t)h->len;
        ble_evq_n++;
    }
}

/* Caller holds evq_mu. Emit to serial ports allowed by their pipe_sub_t. */
static void serial_emit_core_locked(const char *line, size_t len, uint16_t bit, pipe_rate_t rate, uint32_t now_ms) {
    for (int p = 0; p < 2; p++) {
        if (serial_subs[p].active && pipe_sub_allows_core(&serial_subs[p].sub, bit, rate, now_ms)) {
            serial_cli_emit_event_port(p, line, len);
        }
    }
}

static void serial_emit_pex_locked(const char *line, size_t len, int slot, int ev_id, pipe_rate_t rate, uint32_t now_ms) {
    for (int p = 0; p < 2; p++) {
        if (serial_subs[p].active && pipe_sub_allows_pex(&serial_subs[p].sub, slot, ev_id, rate, now_ms)) {
            serial_cli_emit_event_port(p, line, len);
        }
    }
}

static void flush_one_locked(void) {
    int fds[12];
    size_t nfd = 12;
    int wsfd[12];
    int nw = 0;
    int send_fds[MAX_WS_SUBS];
    int nsend = 0;
    size_t i;
    httpd_ws_frame_t frame;
    uint8_t small[512];
    uint8_t *buf = NULL;
    evq_hdr_t h;
    memset(&h, 0, sizeof h);
    if (tel_n <= 0 || !srv || !evq_mu) return;
    if (httpd_get_client_list(srv, &nfd, fds) != ESP_OK) return;
    for (i = 0; i < nfd && nw < 12; i++) {
        if (httpd_ws_get_fd_info(srv, fds[i]) == HTTPD_WS_CLIENT_WEBSOCKET) wsfd[nw++] = fds[i];
    }
    /* Copy, pop, and evaluate pipe firewall under evq_mu, then release evq_mu
     * BEFORE network I/O so a stalled/dead Wi-Fi TCP socket never blocks
     * http_api_emit or BLE-WS! */
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    if (tel_n <= 0 || evq_used < EVQ_HDR) {
        if (tel_n > 0) evq_drop_first(false);
        xSemaphoreGiveRecursive(evq_mu);
        return;
    }
    if (nw == 0) {
        evq_drop_first(false);
        xSemaphoreGiveRecursive(evq_mu);
        return;
    }
    memcpy(&h, evq, EVQ_HDR);
    uint32_t now_ms = api_now_ms();
    if (h.len > 0 && EVQ_HDR + (size_t)h.len <= evq_used) {
        for (int wi = 0; wi < nw && nsend < MAX_WS_SUBS; wi++) {
            int fd = wsfd[wi];
            for (int si = 0; si < MAX_WS_SUBS; si++) {
                if (!ws_subs[si].used || ws_subs[si].fd != fd) continue;
                bool allow = false;
                if (h.mode == EVQ_MODE_TO) {
                    allow = (fd == h.target_fd && ws_subs[si].epoch == h.target_epoch);
                } else if (h.mode == EVQ_MODE_PEX) {
                    allow = pipe_sub_allows_pex(&ws_subs[si].sub, (int)h.slot, (int)h.ev_id,
                                                (pipe_rate_t)h.rate, now_ms);
                } else {
                    allow = pipe_sub_allows_core(&ws_subs[si].sub, h.core_bit,
                                                 (pipe_rate_t)h.rate, now_ms);
                }
                if (allow) send_fds[nsend++] = fd;
                break;
            }
        }
        if (nsend > 0) {
            buf = (h.len <= sizeof small) ? small : (uint8_t *)malloc(h.len);
            if (buf) memcpy(buf, evq + EVQ_HDR, h.len);
        }
    }
    evq_drop_first(false);
    xSemaphoreGiveRecursive(evq_mu);

    if (!buf || !h.len || nsend == 0) {
        if (buf && buf != small) free(buf);
        return;
    }
    memset(&frame, 0, sizeof frame);
    frame.type = HTTPD_WS_TYPE_TEXT;
    frame.payload = buf;
    frame.len = h.len;
    for (int j = 0; j < nsend; j++) {
        if (httpd_ws_send_frame_async(srv, send_fds[j], &frame) != ESP_OK) {
            ws_sub_unregister(send_fds[j]);
            httpd_sess_trigger_close(srv, send_fds[j]);
        }
    }
    if (buf != small) free(buf);
}

static void tel_work(void *arg) {
    (void)arg;
    for (int k = 0; k < 4 && tel_n > 0; k++) {
        flush_one_locked();
    }
    flush_posted = 0;
}

static void emit_frame_common(uint8_t mode, uint16_t core_bit, int slot, int ev_id,
                              pipe_rate_t rate, const char *topic, const char *json) {
    if (!topic || !evq_mu || !evq) return;
    if (!json || !*json) json = "null";
    size_t len = 18u + strlen(topic) + strlen(json);
    if (len > 0xffffu) return;

    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    bool want_ws  = (mode == EVQ_MODE_PEX) ? ws_any_wants_pex_locked(slot, ev_id) : ws_any_wants_core_locked(core_bit);
    bool want_ble = (mode == EVQ_MODE_PEX) ? ble_any_wants_pex_locked(slot, ev_id) : ble_any_wants_core_locked(core_bit);
    bool want_ser = (mode == EVQ_MODE_PEX) ? serial_any_wants_pex_locked(slot, ev_id) : serial_any_wants_core_locked(core_bit);
    if (!want_ws && !want_ble && !want_ser) {
        xSemaphoreGiveRecursive(evq_mu);
        return;
    }

    char sbuf[512];
    char *line = (len + 1u <= sizeof sbuf) ? sbuf : (char *)malloc(len + 1u);
    if (!line) {
        xSemaphoreGiveRecursive(evq_mu);
        return;
    }
    int n = snprintf(line, len + 1u, "{\"evt\":\"%s\",\"data\":%s}", topic, json);
    if (n > 0 && (size_t)n == len) {
        uint32_t now_ms = api_now_ms();
        if (want_ws) {
            evq_hdr_t h = {
                .len = (uint16_t)len,
                .core_bit = core_bit,
                .mode = mode,
                .slot = (uint8_t)(slot >= 0 ? slot : 0),
                .ev_id = (uint8_t)(ev_id >= 0 ? ev_id : 0),
                .rate = (uint8_t)rate,
                .target_fd = -1,
                .target_epoch = 0u,
            };
            evq_push_locked(&h, line);
        }
        if (want_ble) {
            ble_evq_hdr_t bh = {
                .len = (uint16_t)len,
                .core_bit = core_bit,
                .target_conn = BLE_CONN_ALL,
                .mode = mode,
                .slot = (uint8_t)(slot >= 0 ? slot : 0),
                .ev_id = (uint8_t)(ev_id >= 0 ? ev_id : 0),
                .rate = (uint8_t)rate,
                .target_epoch = 0u,
            };
            ble_evq_push_hdr_locked(&bh, line);
        }
        if (want_ser) {
            if (mode == EVQ_MODE_PEX) serial_emit_pex_locked(line, len, slot, ev_id, rate, now_ms);
            else serial_emit_core_locked(line, len, core_bit, rate, now_ms);
        }
    }
    if (line != sbuf) free(line);
    xSemaphoreGiveRecursive(evq_mu);
}

void http_api_emit_bit(uint16_t core_bit, pipe_rate_t rate, const char *topic, const char *json) {
    if (!core_bit) return;
    emit_frame_common(EVQ_MODE_CORE, core_bit, -1, -1, rate, topic, json);
}

void http_api_emit(const char *topic, const char *json) {
    if (!topic) return;
    uint16_t bit = topic_mask_bit(topic);
    if (!bit) return;
    pipe_rate_t rate = PIPE_RATE_MED;
    if (bit == TOPIC_BIT_SYS || bit == TOPIC_BIT_SECURITY ||
        bit == TOPIC_BIT_FS || bit == TOPIC_BIT_PEX ||
        bit == TOPIC_BIT_MDNS || bit == TOPIC_BIT_NET ||
        bit == TOPIC_BIT_SCRIPT) {
        rate = PIPE_RATE_STATE;
    } else if (bit == TOPIC_BIT_TEL || bit == TOPIC_BIT_SCAN ||
               bit == TOPIC_BIT_GATT || bit == TOPIC_BIT_LOG ||
               bit == TOPIC_BIT_CLASSIC) {
        rate = PIPE_RATE_HIGH;
    } else if (bit == TOPIC_BIT_GATT_RAW) {
        rate = PIPE_RATE_BURST;
    }
    emit_frame_common(EVQ_MODE_CORE, bit, -1, -1, rate, topic, json);
}

void http_api_emit_pex(int slot, int ev_id, pipe_rate_t rate, const char *topic, const char *json) {
    if (slot < 0 || slot >= (int)PIPE_PEX_SLOTS) return;
    emit_frame_common(EVQ_MODE_PEX, 0u, slot, ev_id, rate, topic, json);
}

bool http_api_emit_to(pipe_ref_t dst, long rid, const char *topic, const char *json) {
    if (!pipe_ref_valid(dst) || !topic || !*topic || !evq_mu) return false;
    if (!json || !*json) json = "null";
    char rid_part[32];
    rid_part[0] = '\0';
    if (rid > 0) snprintf(rid_part, sizeof rid_part, ",\"rid\":%ld", rid);
    size_t len = 18u + strlen(topic) + strlen(rid_part) + strlen(json);
    if (len > 0xffffu) return false;

    bool ok = false;
    char sbuf[512];
    char *line = (len + 1u <= sizeof sbuf) ? sbuf : (char *)malloc(len + 1u);
    if (!line) return false;
    int n = snprintf(line, len + 1u, "{\"evt\":\"%s\"%s,\"data\":%s}", topic, rid_part, json);
    if (n <= 0 || (size_t)n != len) {
        if (line != sbuf) free(line);
        return false;
    }

    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    if (dst.kind == PIPE_KIND_WS) {
        if (dst.slot < MAX_WS_SUBS && ws_subs[dst.slot].used &&
            ws_subs[dst.slot].epoch == dst.epoch) {
            evq_hdr_t h = {
                .len = (uint16_t)len,
                .core_bit = 0u,
                .mode = EVQ_MODE_TO,
                .slot = 0u,
                .ev_id = 0u,
                .rate = (uint8_t)PIPE_RATE_RPC,
                .target_fd = ws_subs[dst.slot].fd,
                .target_epoch = dst.epoch,
            };
            evq_push_locked(&h, line);
            ok = true;
        }
    } else if (dst.kind == PIPE_KIND_BLE) {
        if (dst.slot < MAX_BLE_SUBS && ble_subs[dst.slot].used &&
            ble_subs[dst.slot].conn == dst.handle &&
            ble_subs[dst.slot].epoch == dst.epoch) {
            ble_evq_hdr_t bh = {
                .len = (uint16_t)len,
                .core_bit = 0u,
                .target_conn = dst.handle,
                .mode = EVQ_MODE_TO,
                .slot = 0u,
                .ev_id = 0u,
                .rate = (uint8_t)PIPE_RATE_RPC,
                .target_epoch = dst.epoch,
            };
            ble_evq_push_hdr_locked(&bh, line);
            ok = true;
        }
    } else if (dst.kind == PIPE_KIND_SERIAL) {
        if (dst.slot < 2u && serial_subs[dst.slot].active &&
            serial_subs[dst.slot].epoch == dst.epoch) {
            serial_cli_emit_event_port((int)dst.slot, line, len);
            ok = true;
        }
    }
    xSemaphoreGiveRecursive(evq_mu);
    if (line != sbuf) free(line);
    return ok;
}

void http_api_emit_ble_conn(uint16_t conn, const char *line, size_t len) {
    if (!line || !len || len > 0xffffu || !evq_mu || !ble_evq) return;
    xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
    ble_evq_hdr_t bh = {
        .len = (uint16_t)len,
        .core_bit = TOPIC_MASK_ALL,
        .target_conn = conn,
        .mode = EVQ_MODE_TO,
        .slot = 0u,
        .ev_id = 0u,
        .rate = (uint8_t)PIPE_RATE_RPC,
        .target_epoch = 0u,
    };
    ble_evq_push_hdr_locked(&bh, line);
    xSemaphoreGiveRecursive(evq_mu);
}

static void ble_ws_peer_reply(const char *line, void *user) {
    if (!line || !mu) return;
    xSemaphoreTakeRecursive(mu, portMAX_DELAY);
    ble_pex_ws_send_line((uint16_t)(uintptr_t)user, line, strlen(line));
    xSemaphoreGiveRecursive(mu);
}

static void ble_ws_poll(void) {
    if (!mu || !req_buf || !out_buf) return;
    ble_sub_sync();
    /* 1. Drain queued inbound NUS JSON-RPC command lines (reusing req_buf under mu). */
    for (int i = 0; i < 8; i++) {
        uint16_t bconn = 0;
        xSemaphoreTakeRecursive(mu, portMAX_DELAY);
        size_t rn = ble_pex_ws_take(req_buf, REQ_SZ, &bconn);
        if (rn == 0) {
            xSemaphoreGiveRecursive(mu);
            break;
        }
        ble_sub_ensure(bconn);
        const char *p = req_buf;
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
        bool maybe_peer = false;
        if (*p == '{') {
            p++;
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            maybe_peer = (strncmp(p, "\"node\"", 6) == 0);
        }
        if (maybe_peer) {
            char *copy = (char *)malloc(rn + 1);
            const char *src = copy ? (char *)memcpy(copy, req_buf, rn + 1) : req_buf;
            xSemaphoreGiveRecursive(mu);
            bool handled = peer_fwd_handle_client(src, PEER_CLI_BLE, (int32_t)bconn,
                                                  ble_ws_peer_reply, (void *)(uintptr_t)bconn);
            if (!handled) {
                xSemaphoreTakeRecursive(mu, portMAX_DELAY);
                int on = dispatch_op(src, out_buf, OUT_SZ, HTTP_CLI_BLE, (int)bconn);
                if (on > 0) ble_pex_ws_send_line(bconn, out_buf, (size_t)on);
                xSemaphoreGiveRecursive(mu);
            }
            free(copy);
            continue;
        }
        int on = dispatch_op(req_buf, out_buf, OUT_SZ, HTTP_CLI_BLE, (int)bconn);
        if (on > 0) ble_pex_ws_send_line(bconn, out_buf, (size_t)on);
        xSemaphoreGiveRecursive(mu);
    }
    /* 2. Drain up to 2 queued async events to subscribed BLE-WS centrals. */
    if (!evq_mu || !ble_evq || ble_evq_n <= 0) return;
    for (int k = 0; k < 2; k++) {
        ble_evq_hdr_t bh;
        memset(&bh, 0, sizeof bh);
        size_t elen = 0;
        uint16_t send_conns[MAX_BLE_SUBS];
        int nsend = 0;
        xSemaphoreTakeRecursive(mu, portMAX_DELAY);
        xSemaphoreTakeRecursive(evq_mu, portMAX_DELAY);
        if (ble_evq_n > 0 && ble_evq_used >= BLE_EVQ_HDR) {
            memcpy(&bh, ble_evq, BLE_EVQ_HDR);
            uint32_t now_ms = api_now_ms();
            if (bh.len > 0 && BLE_EVQ_HDR + (size_t)bh.len <= ble_evq_used && bh.len < OUT_SZ) {
                if (bh.mode == EVQ_MODE_TO && bh.target_conn != BLE_CONN_ALL) {
                    if (bh.target_epoch == 0u) {
                        send_conns[nsend++] = bh.target_conn;
                    } else {
                        for (int i = 0; i < MAX_BLE_SUBS; i++) {
                            if (ble_subs[i].used && ble_subs[i].conn == bh.target_conn &&
                                ble_subs[i].epoch == bh.target_epoch) {
                                send_conns[nsend++] = bh.target_conn;
                                break;
                            }
                        }
                    }
                } else {
                    for (int i = 0; i < MAX_BLE_SUBS && nsend < MAX_BLE_SUBS; i++) {
                        if (!ble_subs[i].used) continue;
                        bool allow = (bh.mode == EVQ_MODE_PEX)
                            ? pipe_sub_allows_pex(&ble_subs[i].sub, (int)bh.slot, (int)bh.ev_id,
                                                  (pipe_rate_t)bh.rate, now_ms)
                            : pipe_sub_allows_core(&ble_subs[i].sub, bh.core_bit,
                                                   (pipe_rate_t)bh.rate, now_ms);
                        if (allow) send_conns[nsend++] = ble_subs[i].conn;
                    }
                }
                if (nsend > 0) {
                    memcpy(out_buf, ble_evq + BLE_EVQ_HDR, bh.len);
                    out_buf[bh.len] = 0;
                    elen = bh.len;
                }
            }
            ble_evq_drop_first(false);
        }
        xSemaphoreGiveRecursive(evq_mu);
        if (elen && nsend > 0) {
            for (int i = 0; i < nsend; i++) {
                ble_pex_ws_send_line(send_conns[i], out_buf, elen);
            }
        }
        xSemaphoreGiveRecursive(mu);
        if (!elen && ble_evq_n <= 0) break;
    }
}

void http_api_poll(void) {
    int64_t now = esp_timer_get_time();
    char data[80];
    peer_fwd_poll();
    ble_ws_poll();
    if (now >= next_tel) {
        next_tel = now + 1000000;
        if (any_client_wants(TOPIC_BIT_TEL)) {
            snprintf(data, sizeof data, "{\"heap\":%lu,\"uptime_ms\":%llu}",
                     (unsigned long)esp_get_free_heap_size(),
                     (unsigned long long)(now / 1000));
            http_api_emit("tel.sample", data);
        }
    }
    static bool was_gw_scanning;
    static char dev[768];
    if (gw_scan_active && gw_scan_until_us > 0 && now >= gw_scan_until_us) {
        gw_scan_active = false;
        gw_scan_until_us = 0;
        ble_scan_set_ui_active(false);
    }
    if (gw_scan_active && pex_bt_scanning() > 0) {
        for (int k = 0; k < 3; k++) {
            if (ble_scan_next_dirty(dev, sizeof dev) <= 0) break;
            if (pipe_ref_valid(gw_scan_origin)) {
                (void)http_api_emit_to(gw_scan_origin, gw_scan_rid, "scan.device", dev);
            } else {
                http_api_emit("scan.device", dev);
            }
        }
    }
    if (was_gw_scanning && !gw_scan_active) {
        if (pipe_ref_valid(gw_scan_origin)) {
            (void)http_api_emit_to(gw_scan_origin, gw_scan_rid, "scan.done", "{}");
        } else {
            http_api_emit("scan.done", "{}");
        }
    }
    was_gw_scanning = gw_scan_active;
    if (!srv || !mu || flush_posted || tel_n <= 0) return;
    flush_posted = 1;
    if (httpd_queue_work(srv, tel_work, NULL) != ESP_OK) flush_posted = 0;
}

static int op_fs_read(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    char path[140];
    int64_t offset = 0, len = WS_FILE_RAW;
    uint32_t size = 0, off, n;
    fs_rd_t *f;
#ifdef CONFIG_LWIP_TCP_SND_BUF_DEFAULT
    const unsigned ws_snd_buf = (unsigned)CONFIG_LWIP_TCP_SND_BUF_DEFAULT;
#else
    const unsigned ws_snd_buf = WS_LINK_SND_BUF;
#endif
    unsigned avail = tel_n > 0 ? 0u : ws_snd_buf;
    if (!ws_link_allow_bulk(ws_snd_buf, avail, 900u)) {
        *code = "busy";
        *err = "telemetry has the link";
        return -1;
    }
    if (!pex_json_str(frame, "params.path", path, sizeof path) || !path[0] ||
        strstr(path, "..") || strchr(path, '"')) {
        *code = "bad_request";
        *err = "need \"path\"";
        return -1;
    }
    pex_json_int(frame, "params.offset", &offset);
    pex_json_int(frame, "params.len", &len);
    if (offset < 0) { *code = "bad_request"; *err = "bad offset"; return -1; }

    /* Dynamically size max raw bytes to fit BOTH `cap` (RESULT_SZ) and the
     * telemetry-safe TCP send buffer headroom (PSRAM C5: 4800 B; non-PSRAM C6: ~1200 B). */
    size_t prefix_est = strlen(path) + 128u;
    size_t max_raw = cap > prefix_est + 16u ? (((cap - prefix_est - 16u) / 4u) * 3u) : WS_FILE_RAW;
    unsigned hr = ws_link_bulk_headroom(ws_snd_buf);
    size_t hr_fit = hr > prefix_est + 96u ? (((hr - prefix_est - 96u) / 4u) * 3u) : WS_FILE_RAW;
    if (hr_fit < max_raw) max_raw = hr_fit;
    max_raw = (max_raw / 3u) * 3u;
    if (max_raw < WS_FILE_RAW) max_raw = WS_FILE_RAW;
    if (max_raw > WS_FILE_READ_MAX) max_raw = WS_FILE_READ_MAX;
    if (len <= 0 || (size_t)len > max_raw) len = (int64_t)max_raw;

#if CONFIG_BTGW_SD_SPI
    {
        fs_norm_path(path);
        const char *sd_rel = NULL;
        if (fs_is_sd_path(path, &sd_rel)) {
            char vpath[180];
            struct stat st;
            if (!sd_c5_mounted() || !sd_rel[0] || !sd_c5_vfs_path(sd_rel, vpath, sizeof vpath) ||
                stat(vpath, &st) != 0 || S_ISDIR(st.st_mode)) {
                *code = "not_found"; *err = "not found"; return -1;
            }
            size = (uint32_t)st.st_size;
            off = (uint32_t)offset;
            if (off >= size) {
                snprintf(dst, cap, "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":0,\"eof\":true,\"data\":\"\"}",
                         path, (unsigned long)off, (unsigned long)size);
                return 0;
            }
            n = (uint32_t)len;
            if (off + n > size) n = size - off;
            /* Zero-extra-RAM in-place tail-of-dst read + forward base64 encode. */
            uint8_t *raw_tail = (uint8_t *)(dst + cap - n);
            FILE *fp = fopen(vpath, "rb");
            if (!fp) { *code = "not_found"; *err = "not found"; return -1; }
            if (fseek(fp, (long)off, SEEK_SET) != 0 || fread(raw_tail, 1, n, fp) != n) {
                fclose(fp);
                *code = "io"; *err = "read failed"; return -1;
            }
            fclose(fp);
            bool is_gz = (off == 0 && path_is_gz(path) && n >= 2 && raw_tail[0] == 0x1fu && raw_tail[1] == 0x8bu);
            int pre = snprintf(dst, cap - n,
                               "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":%lu,\"eof\":%s%s,\"data\":\"",
                               path, (unsigned long)off, (unsigned long)size, (unsigned long)n,
                               (off + n >= size) ? "true" : "false",
                               is_gz ? ",\"encoding\":\"gzip\"" : "");
            size_t b64_need = (((size_t)n + 2u) / 3u) * 4u;
            if (pre <= 0 || (size_t)pre + b64_need + 4u > cap) { *code = "too_large"; *err = "read"; return -1; }
            size_t b64_len = (n > 0) ? ws_b64_encode(raw_tail, n, dst + pre, cap - (size_t)pre) : 0u;
            if (n > 0 && b64_len == 0u) { *code = "io"; *err = "encode"; return -1; }
            size_t end = (size_t)pre + b64_len;
            dst[end++] = '"';
            dst[end++] = '}';
            dst[end] = '\0';
            if (!ws_link_allow_bulk(ws_snd_buf, avail, (unsigned)end + 48u)) {
                *code = "busy"; *err = "telemetry has the link"; return -1;
            }
            return 0;
        }
    }
#endif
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
    uint8_t *raw_tail = (uint8_t *)(dst + cap - n);
    if (fs_pread(f, off, raw_tail, n) != (int)n) {
        fs_close_read(f);
        *code = "io";
        *err = "read failed";
        return -1;
    }
    fs_close_read(f);
    bool is_gz = (off == 0 && path_is_gz(path) && n >= 2 && raw_tail[0] == 0x1fu && raw_tail[1] == 0x8bu);
    int pre = snprintf(dst, cap - n,
                       "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":%lu,\"eof\":%s%s,\"data\":\"",
                       path, (unsigned long)off, (unsigned long)size, (unsigned long)n,
                       (off + n >= size) ? "true" : "false",
                       is_gz ? ",\"encoding\":\"gzip\"" : "");
    size_t b64_need = (((size_t)n + 2u) / 3u) * 4u;
    if (pre <= 0 || (size_t)pre + b64_need + 4u > cap) { *code = "too_large"; *err = "read"; return -1; }
    size_t b64_len = (n > 0) ? ws_b64_encode(raw_tail, n, dst + pre, cap - (size_t)pre) : 0u;
    if (n > 0 && b64_len == 0u) { *code = "io"; *err = "encode"; return -1; }
    size_t end = (size_t)pre + b64_len;
    dst[end++] = '"';
    dst[end++] = '}';
    dst[end] = '\0';
    if (!ws_link_allow_bulk(ws_snd_buf, avail, (unsigned)end + 48u)) {
        *code = "busy"; *err = "telemetry has the link"; return -1;
    }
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
    if (!pex_json_str(frame, "params.path", path, sizeof path) || !path[0] ||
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
#if CONFIG_BTGW_SD_SPI
    {
        fs_norm_path(path);
        const char *sd_rel = NULL;
        if (fs_is_sd_path(path, &sd_rel)) {
            char vpath[180];
            if (!sd_c5_mounted() || !sd_rel[0] || !sd_c5_vfs_path(sd_rel, vpath, sizeof vpath)) {
                *code = "not_found"; *err = "SD card not mounted"; return -1;
            }
            if (sd_ensure_parent_vfs(sd_rel) != 0) {
                *code = "io"; *err = "parent mkdir failed"; return -1;
            }
            FILE *fp = NULL;
            if (trunc) {
                fp = fopen(vpath, "wb");
            } else {
                fp = fopen(vpath, "r+b");
                if (!fp) fp = fopen(vpath, "wb");
            }
            if (!fp) { *code = "io"; *err = "write failed"; return -1; }
            if (fseek(fp, (long)offset, SEEK_SET) != 0 ||
                (n > 0 && fwrite(raw, 1, (size_t)n, fp) != (size_t)n)) {
                fclose(fp);
                *code = "io"; *err = "write failed"; return -1;
            }
            fseek(fp, 0, SEEK_END);
            long fsz = ftell(fp);
            fclose(fp);
            sz = fsz > 0 ? (uint32_t)fsz : 0u;
            snprintf(dst, cap, "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":%u}",
                     path, (unsigned long)offset, (unsigned long)sz, (unsigned)n);
            return 0;
        }
    }
#endif
    wr = fs_write_at(path, (uint32_t)offset, raw, (uint32_t)n, trunc, &sz);
    if (wr < 0) {
        *code = wr == -2 ? "not_found" : "io";
        *err = wr == -2 ? "not found" : "write failed";
        return -1;
    }
    pex_esp_ui_notify_path(path, "write");
    snprintf(dst, cap, "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":%u}",
             path, (unsigned long)offset, (unsigned long)sz, (unsigned)wr);
    return 0;
}

/* Streaming JSON-RPC tar extraction (fs.untar.*) over WS / Serial / BLE NUS. */
static esp_untar_ctx_t *s_esp_op_untar;

static void esp_op_untar_drop(void) {
    if (!s_esp_op_untar) return;
    fs_untar_abort(&s_esp_op_untar->untar);
    free(s_esp_op_untar);
    s_esp_op_untar = NULL;
}

static int op_fs_untar_begin(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    int force = 0, allow_cfg = 0;
    pex_json_bool(frame, "params.force", &force);
    pex_json_bool(frame, "params.allow_cfg", &allow_cfg);
    if (s_esp_op_untar) {
        if (!force) {
            *code = "busy";
            *err = "untar session already active";
            return -1;
        }
        esp_op_untar_drop();
    }
    esp_untar_ctx_t *c = calloc(1, sizeof *c);
    if (!c) {
        *code = "io";
        *err = "out of memory";
        return -1;
    }
    c->allow_cfg = allow_cfg != 0;
    fs_untar_init(&c->untar, esp_untar_begin_cb, esp_untar_write_cb, esp_untar_end_cb, c);
    s_esp_op_untar = c;
    snprintf(dst, cap, "{\"max_chunk\":%u,\"allow_cfg\":%s}",
             (unsigned)WS_FILE_RAW, c->allow_cfg ? "true" : "false");
    return 0;
}

static int op_fs_untar_chunk(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    static char data[((WS_FILE_RAW + 2) / 3) * 4 + 1];
    static uint8_t raw[WS_FILE_RAW];
    if (!s_esp_op_untar) {
        *code = "bad_request";
        *err = "no active untar session";
        return -1;
    }
    unsigned avail = tel_n > 0 ? 0u : WS_LINK_SND_BUF;
    if (!ws_link_allow_bulk(WS_LINK_SND_BUF, avail, 256u)) {
        *code = "busy";
        *err = "telemetry has the link";
        return -1;
    }
    if (!pex_json_str(frame, "params.data", data, sizeof data)) {
        *code = "bad_request";
        *err = "need \"data\"";
        return -1;
    }
    int dec = ws_b64_decode(data, strlen(data), raw, sizeof raw);
    if (dec < 0) {
        *code = "bad_request";
        *err = "bad base64 data";
        return -1;
    }
    if (dec > 0 && fs_untar_feed(&s_esp_op_untar->untar, raw, (size_t)dec) < 0) {
        static char emsg[64];
        bool io_err = s_esp_op_untar->io_err;
        snprintf(emsg, sizeof emsg, "%s",
                 s_esp_op_untar->untar.err[0] ? s_esp_op_untar->untar.err : "tar error");
        esp_op_untar_drop();
        *code = io_err ? "io" : "bad_request";
        *err = emsg;
        return -1;
    }
    snprintf(dst, cap, "{\"fed\":%d,\"files\":%u,\"bytes\":%u}",
             dec, (unsigned)s_esp_op_untar->untar.files_written,
             (unsigned)s_esp_op_untar->untar.bytes_written);
    return 0;
}

static int op_fs_untar_end(char *dst, size_t cap, const char **err, const char **code) {
    if (!s_esp_op_untar) {
        *code = "bad_request";
        *err = "no active untar session";
        return -1;
    }
    int rc = fs_untar_finish(&s_esp_op_untar->untar);
    unsigned files = (unsigned)s_esp_op_untar->untar.files_written;
    unsigned bytes = (unsigned)s_esp_op_untar->untar.bytes_written;
    bool io_err = s_esp_op_untar->io_err;
    static char emsg[64];
    snprintf(emsg, sizeof emsg, "%s",
             s_esp_op_untar->untar.err[0] ? s_esp_op_untar->untar.err : "truncated tar");
    free(s_esp_op_untar);
    s_esp_op_untar = NULL;
    if (rc < 0) {
        *code = io_err ? "io" : "bad_request";
        *err = emsg;
        return -1;
    }
    snprintf(dst, cap, "{\"done\":true,\"files\":%u,\"bytes\":%u}", files, bytes);
    return 0;
}

static int op_fs_untar_abort(char *dst, size_t cap) {
    esp_op_untar_drop();
    snprintf(dst, cap, "{\"aborted\":true}");
    return 0;
}

static void fs_norm_path(char *p) {
    if (!p) return;
    char *s = p;
    while (*s == '/') s++;
    if (s != p) memmove(p, s, strlen(s) + 1);
    size_t n = strlen(p);
    while (n > 0 && p[n - 1] == '/') p[--n] = '\0';
}

#define ESP_FS_LIST_REPLY_MAX 1400u
#define ESP_FS_LIST_LOW_WATER 180u

typedef struct {
    const char *dir;
    int64_t offset;
    int64_t max;
    int64_t total;
    int64_t added;
    bool more;
    bool stopped;
    size_t len;
    size_t budget;
    char *buf;
} esp_fs_list_acc_t;

static void esp_fs_list_cb(const char *name, bool is_dir, size_t size, void *ctx) {
    esp_fs_list_acc_t *a = (esp_fs_list_acc_t *)ctx;
    int64_t idx = a->total++;
    if (idx < a->offset) return;
    if (a->stopped || a->added >= a->max) {
        a->more = true;
        return;
    }
    if (a->len + ESP_FS_LIST_LOW_WATER > a->budget) {
        a->stopped = true;
        a->more = true;
        return;
    }
    char esc_name[200];
    char full[160];
    char esc_full[280];
    char ent[540];
    api_json_escape(esc_name, sizeof esc_name, name);
    if (a->dir && a->dir[0]) snprintf(full, sizeof full, "%s/%s", a->dir, name);
    else snprintf(full, sizeof full, "%s", name);
    api_json_escape(esc_full, sizeof esc_full, full);
    int w = snprintf(ent, sizeof ent,
                     "{\"name\":\"%s\",\"path\":\"%s\",\"size\":%lu,\"dir\":%s}",
                     esc_name, esc_full, (unsigned long)(is_dir ? 0u : size),
                     is_dir ? "true" : "false");
    if (w <= 0 || (size_t)w >= sizeof ent) {
        a->stopped = true;
        a->more = true;
        return;
    }
    size_t need = (size_t)w + (a->added > 0 ? 1u : 0u);
    if (a->len + need > a->budget) {
        a->stopped = true;
        a->more = true;
        return;
    }
    if (a->added > 0) a->buf[a->len++] = ',';
    memcpy(a->buf + a->len, ent, (size_t)w);
    a->len += (size_t)w;
    a->buf[a->len] = '\0';
    a->added++;
}

static int op_fs_list(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    char path[140] = "";
    int64_t offset = 0, max_entries = 64;
    pex_json_str(frame, "params.path", path, sizeof path);
    pex_json_int(frame, "params.offset", &offset);
    pex_json_int(frame, "params.max", &max_entries);
    fs_norm_path(path);
    if (offset < 0) offset = 0;
    if (max_entries <= 0) max_entries = 64;
    if (max_entries > 256) max_entries = 256;
    if (strstr(path, "..") || strchr(path, '\\')) {
        *code = "bad_request";
        *err = "bad path";
        return -1;
    }
#if CONFIG_BTGW_SD_SPI
    const char *sd_rel = NULL;
    if (fs_is_sd_path(path, &sd_rel)) {
        char vpath[180];
        if (!sd_c5_mounted() || !sd_c5_vfs_path(sd_rel, vpath, sizeof vpath)) {
            *code = "not_found"; *err = "SD card not mounted"; return -1;
        }
        DIR *dp = opendir(vpath);
        if (!dp) { *code = "not_found"; *err = "not found"; return -1; }
        char *sd_entries_buf = (char *)malloc(ESP_FS_LIST_REPLY_MAX);
        if (!sd_entries_buf) { closedir(dp); *code = "oom"; *err = "out of memory"; return -1; }
        char esc_path[280];
        api_json_escape(esc_path, sizeof esc_path, path);
        size_t max_reply = cap > 1u ? cap - 1u : 0u;
        if (max_reply > ESP_FS_LIST_REPLY_MAX) max_reply = ESP_FS_LIST_REPLY_MAX;
        size_t hdr_reserve = 100u + strlen(esc_path);
        size_t budget = (max_reply > hdr_reserve) ? (max_reply - hdr_reserve) : 0u;
        if (budget >= ESP_FS_LIST_REPLY_MAX) budget = ESP_FS_LIST_REPLY_MAX - 1u;
        sd_entries_buf[0] = '\0';
        esp_fs_list_acc_t acc;
        memset(&acc, 0, sizeof acc);
        acc.dir = path;
        acc.offset = offset;
        acc.max = max_entries;
        acc.budget = budget;
        acc.buf = sd_entries_buf;
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char ep[sizeof vpath + sizeof de->d_name + 2u];
            snprintf(ep, sizeof ep, "%s/%s", vpath, de->d_name);
            struct stat st;
            bool is_dir = false;
            size_t sz = 0;
            if (stat(ep, &st) == 0) {
                is_dir = S_ISDIR(st.st_mode);
                sz = is_dir ? 0u : (size_t)st.st_size;
            }
            esp_fs_list_cb(de->d_name, is_dir, sz, &acc);
        }
        closedir(dp);
        snprintf(dst, cap,
                 "{\"path\":\"%s\",\"offset\":%lld,\"total\":%lld,\"more\":%s,\"next_offset\":%lld,\"entries\":[%s]}",
                 esc_path, (long long)offset, (long long)acc.total,
                 acc.more ? "true" : "false", (long long)(offset + acc.added), sd_entries_buf);
        free(sd_entries_buf);
        return 0;
    }
#endif
    if (path[0] && !fs_is_dir(path)) {
        *code = "not_found";
        *err = "not found";
        return -1;
    }
    char esc_path[280];
    static char entries_buf[ESP_FS_LIST_REPLY_MAX];
    api_json_escape(esc_path, sizeof esc_path, path);
    size_t max_reply = cap > 1u ? cap - 1u : 0u;
    if (max_reply > ESP_FS_LIST_REPLY_MAX) max_reply = ESP_FS_LIST_REPLY_MAX;
    size_t hdr_reserve = 100u + strlen(esc_path);
    size_t budget = (max_reply > hdr_reserve) ? (max_reply - hdr_reserve) : 0u;
    if (budget >= sizeof entries_buf) budget = sizeof entries_buf - 1u;
    entries_buf[0] = '\0';

    esp_fs_list_acc_t acc;
    memset(&acc, 0, sizeof acc);
    acc.dir = path;
    acc.offset = offset;
    acc.max = max_entries;
    acc.budget = budget;
    acc.buf = entries_buf;

    if (fs_list_dir(path, esp_fs_list_cb, &acc) < 0) {
        *code = "not_found";
        *err = "not found";
        return -1;
    }
    snprintf(dst, cap,
             "{\"path\":\"%s\",\"offset\":%lld,\"total\":%lld,\"more\":%s,\"next_offset\":%lld,\"entries\":[%s]}",
             esc_path, (long long)offset, (long long)acc.total,
             acc.more ? "true" : "false", (long long)(offset + acc.added), entries_buf);
    return 0;
}

static int op_fs_rm(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    char path[140];
    if (!pex_json_str(frame, "params.path", path, sizeof path)) {
        *code = "bad_request";
        *err = "need \"path\"";
        return -1;
    }
    fs_norm_path(path);
    if (!path[0] || strstr(path, "..") || strchr(path, '\\')) {
        *code = "bad_request";
        *err = "bad path";
        return -1;
    }
#if CONFIG_BTGW_SD_SPI
    {
        const char *sd_rel = NULL;
        if (fs_is_sd_path(path, &sd_rel)) {
            char vpath[180];
            if (!sd_c5_mounted() || !sd_rel[0] || !sd_c5_vfs_path(sd_rel, vpath, sizeof vpath)) {
                *code = "not_found"; *err = "not found"; return -1;
            }
            struct stat st;
            if (stat(vpath, &st) != 0) { *code = "not_found"; *err = "not found"; return -1; }
            int rc = S_ISDIR(st.st_mode) ? rmdir(vpath) : unlink(vpath);
            if (rc != 0) {
                if (errno == ENOTEMPTY) { *code = "not_empty"; *err = "directory not empty"; return -1; }
                *code = "io"; *err = "remove failed"; return -1;
            }
            char esc[280];
            api_json_escape(esc, sizeof esc, path);
            snprintf(dst, cap, "{\"path\":\"%s\",\"removed\":true}", esc);
            return 0;
        }
    }
#endif
    if (!fs_stat(path, NULL) && !fs_is_dir(path)) {
        *code = "not_found";
        *err = "not found";
        return -1;
    }
    int rc = fs_delete(path);
    if (rc == -39) {
        *code = "not_empty";
        *err = "directory not empty";
        return -1;
    }
    if (rc != 0) {
        *code = "io";
        *err = "remove failed";
        return -1;
    }
    char esc[280];
    api_json_escape(esc, sizeof esc, path);
    snprintf(dst, cap, "{\"path\":\"%s\",\"removed\":true}", esc);
    return 0;
}

static int op_fs_mkdir(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    char path[140];
    if (!pex_json_str(frame, "params.path", path, sizeof path)) {
        *code = "bad_request";
        *err = "need \"path\"";
        return -1;
    }
    fs_norm_path(path);
    if (!path[0] || strstr(path, "..") || strchr(path, '\\')) {
        *code = "bad_request";
        *err = "bad path";
        return -1;
    }
#if CONFIG_BTGW_SD_SPI
    {
        const char *sd_rel = NULL;
        if (fs_is_sd_path(path, &sd_rel)) {
            char vpath[180];
            if (!sd_c5_mounted() || !sd_rel[0] || !sd_c5_vfs_path(sd_rel, vpath, sizeof vpath)) {
                *code = "not_found"; *err = "SD card not mounted"; return -1;
            }
            struct stat st;
            if (stat(vpath, &st) == 0 && !S_ISDIR(st.st_mode)) {
                *code = "exists"; *err = "file exists at path"; return -1;
            }
            if (sd_mkdir_p_vfs(sd_rel) != 0) {
                *code = "io"; *err = "mkdir failed"; return -1;
            }
            char esc[280];
            api_json_escape(esc, sizeof esc, path);
            snprintf(dst, cap, "{\"path\":\"%s\",\"created\":true}", esc);
            return 0;
        }
    }
#endif
    if (fs_stat(path, NULL)) {
        *code = "exists";
        *err = "file exists at path";
        return -1;
    }
    if (fs_mkdir_p(path) != 0) {
        *code = "io";
        *err = "mkdir failed";
        return -1;
    }
    char esc[280];
    api_json_escape(esc, sizeof esc, path);
    snprintf(dst, cap, "{\"path\":\"%s\",\"created\":true}", esc);
    return 0;
}

static int op_fs_rename(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    char from[140], to[140];
    if (!pex_json_str(frame, "params.from", from, sizeof from) ||
        !pex_json_str(frame, "params.to", to, sizeof to)) {
        *code = "bad_request";
        *err = "need \"from\" and \"to\"";
        return -1;
    }
    fs_norm_path(from);
    fs_norm_path(to);
    if (!from[0] || !to[0] || strstr(from, "..") || strstr(to, "..") ||
        strchr(from, '\\') || strchr(to, '\\')) {
        *code = "bad_request";
        *err = "bad path";
        return -1;
    }
#if CONFIG_BTGW_SD_SPI
    {
        const char *sd_from = NULL, *sd_to = NULL;
        bool f_sd = fs_is_sd_path(from, &sd_from);
        bool t_sd = fs_is_sd_path(to, &sd_to);
        if (f_sd || t_sd) {
            if (!f_sd || !t_sd) {
                *code = "bad_request"; *err = "cannot rename across flash and sd"; return -1;
            }
            char vfrom[180], vto[180];
            if (!sd_c5_mounted() || !sd_from[0] || !sd_to[0] ||
                !sd_c5_vfs_path(sd_from, vfrom, sizeof vfrom) ||
                !sd_c5_vfs_path(sd_to, vto, sizeof vto)) {
                *code = "bad_request"; *err = "bad path"; return -1;
            }
            struct stat st;
            if (stat(vfrom, &st) != 0) { *code = "not_found"; *err = "not found"; return -1; }
            if (stat(vto, &st) == 0) { *code = "exists"; *err = "destination exists"; return -1; }
            if (sd_ensure_parent_vfs(sd_to) != 0 || rename(vfrom, vto) != 0) {
                *code = "io"; *err = "rename failed"; return -1;
            }
            char esc_from[280], esc_to[280];
            api_json_escape(esc_from, sizeof esc_from, from);
            api_json_escape(esc_to, sizeof esc_to, to);
            snprintf(dst, cap, "{\"from\":\"%s\",\"to\":\"%s\",\"renamed\":true}", esc_from, esc_to);
            return 0;
        }
    }
#endif
    if (!fs_stat(from, NULL) && !fs_is_dir(from)) {
        *code = "not_found";
        *err = "not found";
        return -1;
    }
    int rc = fs_rename(from, to);
    if (rc == 1) {
        *code = "exists";
        *err = "destination exists";
        return -1;
    }
    if (rc < 0) {
        *code = "io";
        *err = "rename failed";
        return -1;
    }
    pex_esp_ui_notify_path(to, "rename");
    char esc_from[280], esc_to[280];
    api_json_escape(esc_from, sizeof esc_from, from);
    api_json_escape(esc_to, sizeof esc_to, to);
    snprintf(dst, cap, "{\"from\":\"%s\",\"to\":\"%s\",\"renamed\":true}", esc_from, esc_to);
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
        gw_scan_active = true;
        gw_scan_until_us = dur > 0 ? (esp_timer_get_time() + dur * 1000LL) : 0;
        gw_scan_origin = http_api_current_pipe();
        gw_scan_rid = http_api_current_rpc_id();
        ble_scan_set_ui_active(true);
        snprintf(dst, cap, "{\"scanning\":true,\"active\":%s,\"duration_ms\":%lld}",
                 active ? "true" : "false", (long long)dur);
        return 0;
    }
    if (!strcmp(op, "scan.stop")) {
        gw_scan_active = false;
        gw_scan_until_us = 0;
        ble_scan_set_ui_active(false);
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
                 gw_scan_active ? "true" : "false", total, next);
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

static int op_fs_info(char *dst, size_t cap) {
    uint32_t used = 0, total = 0, blk = 4096, blks = 0, ublks = 0;
    bool ok = fs_usage(&used, &total, &blk, &blks, &ublks) == 0;
    uint32_t free_b = (ok && total >= used) ? (total - used) : 0u;
    snprintf(dst, cap,
             "{\"mounted\":%s,\"size\":%lu,\"used\":%lu,\"free\":%lu,"
             "\"block_size\":%lu,\"blocks\":%lu,\"used_blocks\":%lu}",
             ok ? "true" : "false",
             (unsigned long)total, (unsigned long)used, (unsigned long)free_b,
             (unsigned long)blk, (unsigned long)blks, (unsigned long)ublks);
    return 0;
}

static int bus_builtin_hook(const char *op, const char *params_json, char *reply, size_t cap) {
    if (!op) return PEX_ENOENT;
    if (!strcmp(op, "ui.list")) {
        if (pex_esp_ui_list_json(reply, cap) != 0) return PEX_ENOMEM;
        return (int)strlen(reply);
    }
    int is_ui_reload = !strcmp(op, "ui.reload");
    int is_ui_query = !strcmp(op, "ui.query");
#if CONFIG_BTGW_USBH_MAX3421
    int is_usb_op = !strncmp(op, "usb.", 4);
#else
    int is_usb_op = 0;
#endif
    if (!is_ui_reload && !is_ui_query && !is_usb_op && strncmp(op, "psram.", 6) != 0) return PEX_ENOENT;
    /* Wrap params_json as {"params":...} so handlers can parse params.* */
    static char wrapped[512];
    int wn = snprintf(wrapped, sizeof wrapped, "{\"params\":%s}",
                      (params_json && params_json[0]) ? params_json : "{}");
    if (wn < 0 || (size_t)wn >= sizeof wrapped) return PEX_EINVAL;
    const char *err = NULL, *code = NULL;
    int rc = is_ui_reload
        ? pex_esp_ui_reload_op(wrapped, reply, cap, &err)
        : is_ui_query
            ? pex_esp_ui_query_op(wrapped, reply, cap, &err)
#if CONFIG_BTGW_USBH_MAX3421
        : is_usb_op
            ? usbh_esp_rpc_op(op, wrapped, reply, cap, &err, &code)
#endif
        : psram_esp_op_dispatch(op, wrapped, reply, cap, &err, &code);
    if (rc != 0) {
        if (err) snprintf(reply, cap, "%s", err);
        return is_ui_reload ? PEX_EINVAL : PEX_EIO;
    }
    return (int)strlen(reply);
}

static int op_smp_call(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    if (cap < 2160u || RESULT_SZ < 2160u + SMP_BUF) { *code = "too_large"; *err = "buf"; return -1; }
    if (!pex_json_str(frame, "params.frame", dst, cap)) {
        *code = "bad_request";
        *err = "need \"frame\"";
        return -1;
    }
    int rlen = ws_b64_decode(dst, strlen(dst), (uint8_t *)dst, SMP_BUF);
    if (rlen < 8) { *code = "bad_request"; *err = "bad frame"; return -1; }
    uint8_t *rsp = (uint8_t *)result_buf + RESULT_SZ - SMP_BUF;
    size_t rsp_len = 0;
    int rc = smp_exec_sync((const uint8_t *)dst, (size_t)rlen, rsp, SMP_BUF, &rsp_len, 15000);
    if (rc != 0) {
        *code = (rc == -2) ? "timeout" : "error";
        *err = (rc == -2) ? "smp timeout" : "smp failed";
        return -1;
    }
    memcpy(dst, "{\"frame\":\"", 10);
    size_t b64 = ws_b64_encode(rsp, rsp_len, dst + 10, cap - 13u);
    if (!b64) { *code = "too_large"; *err = "encode"; return -1; }
    dst[10 + b64] = '"';
    dst[11 + b64] = '}';
    dst[12 + b64] = '\0';
    return 0;
}

static int op_mdns(const char *op, const char *frame, char *dst, size_t cap,
                   const char **err, const char **code) {
    if (!strcmp(op, "mdns.peers")) {
        mdns_adv_peers_json(dst, cap);
        return 0;
    }
    if (!strcmp(op, "mdns.browse")) {
        mdns_adv_browse_kick();
        mdns_adv_peers_json(dst, cap);
        return 0;
    }
    if (!strcmp(op, "mdns.peers_config")) {
        int en = mdns_adv_peers_enabled() ? 1 : 0;
        if (pex_json_bool(frame, "params.enabled", &en)) {
            mdns_adv_peers_set_enabled(en != 0);
        }
        snprintf(dst, cap, "{\"enabled\":%s}", mdns_adv_peers_enabled() ? "true" : "false");
        return 0;
    }
    if (!strcmp(op, "mdns.hostname")) {
        char name[40];
        if (!pex_json_str(frame, "params.name", name, sizeof name)) {
            const char *h = mdns_adv_hostname();
            snprintf(dst, cap, "{\"name\":\"%s\",\"fqdn\":\"%s.local\",\"source\":\"%s\"}",
                     h, h, mdns_adv_hostname_from_file() ? "file" : "default");
            return 0;
        }
        if (!mdns_adv_set_hostname(name)) {
            *code = "bad_request";
            *err = "a hostname may contain only letters, digits and hyphens";
            return -1;
        }
        const char *h = mdns_adv_hostname();
        snprintf(dst, cap, "{\"name\":\"%s\",\"fqdn\":\"%s.local\",\"source\":\"file\",\"staged\":true}", h, h);
        return 0;
    }
    *err = "not supported on this image";
    return -1;
}

static int dispatch_op(const char *frame, char *dst, size_t cap,
                       http_cli_kind_t cli_kind, int cli_id) {
    long id = json_id(frame);
    char op[48];
    if (!pex_json_str(frame, "op", op, sizeof op)) {
        reply_err(dst, cap, id, "bad_request", "missing \"op\"");
        return (int)strlen(dst);
    }
    pipe_ref_t prev_pipe = s_cur_pipe;
    long prev_id = s_cur_rpc_id;
    s_cur_pipe = cli_make_pipe_ref(cli_kind, cli_id);
    s_cur_rpc_id = id;
    char *result = result_buf;
    size_t rcap = (cap > 64u && cap - 64u < RESULT_SZ) ? (cap - 64u) : RESULT_SZ;
    const char *err = NULL;
    const char *code = "error";
    int rc;
    if (!strncmp(op, "pex.", 4)) rc = pex_host_op(op, frame, result, rcap, &err);
    else if (!strcmp(op, "launch.status")) { launch_status_json(result, rcap); rc = 0; }
    else if (!strcmp(op, "launch.set")) rc = launch_set_json(frame, result, rcap, &err);
    else if (!strcmp(op, "launch.now")) {
        launch_now();
        pex_host_poll();
        snprintf(result, rcap, "{\"started\":true}");
        rc = 0;
    } else if (!strncmp(op, "sys.", 4)) rc = op_sys(op, frame, result, rcap, &err, cli_kind, cli_id);
    else if (!strncmp(op, "wifi.", 5)) rc = op_wifi(op, frame, result, rcap, &err);
    else if (!strncmp(op, "mdns.", 5)) rc = op_mdns(op, frame, result, rcap, &err, &code);
    else if (!strncmp(op, "scan.", 5)) rc = op_scan(op, frame, result, rcap, &err);
    else if (!strncmp(op, "psram.", 6)) rc = psram_esp_op_dispatch(op, frame, result, rcap, &err, &code);
#if CONFIG_BTGW_USBH_MAX3421
    else if (!strncmp(op, "usb.", 4)) rc = usbh_esp_rpc_op(op, frame, result, rcap, &err, &code);
#endif
#if CONFIG_BTGW_SD_SPI
    else if (!strncmp(op, "sd.", 3)) rc = op_sd(op, frame, result, rcap, &err, &code);
#endif
#if CONFIG_BTGW_WIREGUARD
    else if (!strcmp(op, "wg.status")) {
        size_t n = wg_status_json(result, rcap);
        if (!n) { code = "unavailable"; err = "no wireguard status"; rc = -1; }
        else rc = 0;
    } else if (!strcmp(op, "wg.up")) {
        if (!wg_up()) { code = "not_configured"; err = "cfg/wireguard.json is missing or incomplete"; rc = -1; }
        else { snprintf(result, rcap, "{\"up\":true}"); rc = 0; }
    } else if (!strcmp(op, "wg.down")) {
        wg_down();
        snprintf(result, rcap, "{\"up\":false}");
        rc = 0;
    }
#endif
    else if (!strcmp(op, "eth.status")) {
        size_t n = eth_status_json(result, rcap);
        if (!n) { code = "unavailable"; err = "no ethernet status"; rc = -1; }
        else rc = 0;
    } else if (!strcmp(op, "eth.config")) {
        const char *p = strstr(frame, "\"params\"");
        const char *obj = p ? strchr(p + 8, '{') : NULL;
        const char *why = NULL;
        if (!obj || !eth_configure(obj, &why)) {
            code = "bad_request";
            err = why ? why : "invalid ethernet config";
            rc = -1;
        } else {
            snprintf(result, rcap, "{\"ok\":true}");
            rc = 0;
        }
    }
    else if (!strcmp(op, "ui.list")) {
        rc = pex_esp_ui_list_json(result, rcap);
        if (rc) err = "ui list too large";
    } else if (!strcmp(op, "ui.query")) {
        rc = pex_esp_ui_query_op(frame, result, rcap, &err);
    } else if (!strcmp(op, "ui.reload")) {
        rc = pex_esp_ui_reload_op(frame, result, rcap, &err);
    } else if (ble_web_owns(op)) rc = ble_web_op(op, frame, result, rcap, &err, &code);
    else if (!strcmp(op, "fs.info")) rc = op_fs_info(result, rcap);
    else if (!strcmp(op, "fs.stat")) rc = op_fs_stat(frame, result, rcap, &err);
    else if (!strcmp(op, "fs.list")) rc = op_fs_list(frame, result, rcap, &err, &code);
    else if (!strcmp(op, "fs.read")) rc = op_fs_read(frame, result, rcap, &err, &code);
    else if (!strcmp(op, "fs.write")) rc = op_fs_write(frame, result, rcap, &err, &code);
    else if (!strcmp(op, "fs.rm")) rc = op_fs_rm(frame, result, rcap, &err, &code);
    else if (!strcmp(op, "fs.mkdir")) rc = op_fs_mkdir(frame, result, rcap, &err, &code);
    else if (!strcmp(op, "fs.rename")) rc = op_fs_rename(frame, result, rcap, &err, &code);
    else if (!strcmp(op, "fs.untar.begin")) rc = op_fs_untar_begin(frame, result, rcap, &err, &code);
    else if (!strcmp(op, "fs.untar.chunk")) rc = op_fs_untar_chunk(frame, result, rcap, &err, &code);
    else if (!strcmp(op, "fs.untar.end")) rc = op_fs_untar_end(result, rcap, &err, &code);
    else if (!strcmp(op, "fs.untar.abort")) rc = op_fs_untar_abort(result, rcap);
    else if (!strcmp(op, "smp.call")) rc = op_smp_call(frame, result, rcap, &err, &code);
    else if (!strcmp(op, "ota.status")) { img_mgmt_status_json(result, rcap); rc = 0; }
    else if (!strcmp(op, "ota.confirm")) {
        if (ota_pkg_esp_tbyb_active()) {
            int prc = ota_pkg_esp_confirm("pipe");
            if (prc != 0) {
                code = "confirm_failed";
                err = (prc == OTA_TBYB_ERR_GATES_PENDING)
                    ? "required TBYB gates have not passed yet"
                    : "package TBYB confirmation rejected";
                rc = -1;
            } else {
                snprintf(result, rcap, "{\"confirmed\":true,\"pkg_post_confirm\":true}");
                rc = 0;
            }
        } else if (img_mgmt_confirm() != 0) {
            code = "confirm_failed";
            err = "image confirmation failed";
            rc = -1;
        } else {
            snprintf(result, rcap, "{\"confirmed\":true}");
            rc = 0;
        }
    }
    else if (!strcmp(op, "ota.abort")) {
        (void)ota_pkg_esp_abort("aborted");
        img_mgmt_stream_abort();
        snprintf(result, rcap, "{\"aborted\":true}");
        rc = 0;
    }
    else if ((rc = pex_bus_dispatch(op, frame, result, rcap, &err)) == PEX_BUS_NO_OP) {
        err = "not supported on this image";
        rc = -1;
    }
    if (rc && err && !strcmp(code, "error")) code = err_code(err);
    if (rc) reply_err(dst, cap, id, code, err ? err : "failed");
    else reply_ok(dst, cap, id, result);
    s_cur_pipe = prev_pipe;
    s_cur_rpc_id = prev_id;
    return (int)strlen(dst);
}

int http_api_dispatch_serial(int port_id, const char *line, char *out, size_t out_cap) {
    if (!line || !out || out_cap < 2u || !mu || !result_buf) return -1;
    xSemaphoreTakeRecursive(mu, portMAX_DELAY);
    int n = dispatch_op(line, out, out_cap, HTTP_CLI_SERIAL, port_id);
    xSemaphoreGiveRecursive(mu);
    return n;
}

int http_api_dispatch_line(const char *line, char *out, size_t out_cap) {
    return http_api_dispatch_serial(0, line, out, out_cap);
}

static void ws_close_fn(httpd_handle_t hd, int sockfd) {
    (void)hd;
    ws_sub_unregister(sockfd);
    peer_fwd_client_closed(PEER_CLI_WS, sockfd);
    close(sockfd);
}

static void fs_watch_cb(const char *path, const char *op) {
    if (!path || !path[0] || !op) return;
    if (!any_client_wants(TOPIC_BIT_FS)) return;
    char esc[200];
    char payload[320];
    api_json_escape(esc, sizeof esc, path);
    if (strcmp(op, "delete") == 0) {
        snprintf(payload, sizeof payload, "{\"path\":\"%s\",\"op\":\"delete\",\"missing\":true}", esc);
    } else {
        size_t sz = 0;
        uint32_t h = 0;
        if (fs_stat(path, &sz)) {
            if (sz <= 65536u && file_hash(path, sz, &h) == 0) {
                snprintf(payload, sizeof payload,
                         "{\"path\":\"%s\",\"op\":\"%s\",\"size\":%lu,\"hash\":\"%08lx\"}",
                         esc, op, (unsigned long)sz, (unsigned long)h);
            } else {
                snprintf(payload, sizeof payload,
                         "{\"path\":\"%s\",\"op\":\"%s\",\"size\":%lu}",
                         esc, op, (unsigned long)sz);
            }
        } else {
            snprintf(payload, sizeof payload, "{\"path\":\"%s\",\"op\":\"%s\"}", esc, op);
        }
    }
    http_api_emit("fs.changed", payload);
}

static esp_err_t op_http_post(httpd_req_t *req) {
    int n = req->content_len;
    if (n <= 0 || n >= (int)REQ_SZ) {
        return send_json(req, "400 Bad Request",
                         "{\"ok\":false,\"error\":{\"code\":\"bad_request\",\"message\":\"invalid body length\"}}");
    }
    char *body = (char *)malloc((size_t)n + 1u);
    if (!body) {
        return send_json(req, "500 Internal Server Error",
                         "{\"ok\":false,\"error\":{\"code\":\"oom\",\"message\":\"out of memory\"}}");
    }
    int got = 0;
    while (got < n) {
        int r = httpd_req_recv(req, body + got, n - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (r <= 0) {
            free(body);
            return send_json(req, "400 Bad Request",
                             "{\"ok\":false,\"error\":{\"code\":\"bad_request\",\"message\":\"truncated body\"}}");
        }
        got += r;
    }
    body[got] = 0;
    xSemaphoreTakeRecursive(mu, portMAX_DELAY);
    int out_n = dispatch_op(body, out_buf, OUT_SZ, HTTP_CLI_WS, -1);
    esp_err_t e = out_n > 0
        ? send_json(req, "200 OK", out_buf)
        : send_json(req, "500 Internal Server Error",
                    "{\"ok\":false,\"error\":{\"code\":\"no_reply\",\"message\":\"the op did not answer\"}}");
    xSemaphoreGiveRecursive(mu);
    free(body);
    return e;
}

static esp_err_t ws_handler(httpd_req_t *req) {
    int fd = httpd_req_to_sockfd(req);
    if (req->method == HTTP_GET) {
        bool legacy = (req->uri[0] && strstr(req->uri, "sub=legacy") != NULL);
        ws_sub_register(fd, legacy);
        return ESP_OK;
    }
    ws_sub_ensure(fd);
    httpd_ws_frame_t frame = { .type = HTTPD_WS_TYPE_TEXT };
    if (httpd_ws_recv_frame(req, &frame, 0) != ESP_OK) return ESP_FAIL;
    if (frame.len == 0 || frame.len >= REQ_SZ) return ESP_OK;
    frame.payload = (uint8_t *)req_buf;
    if (httpd_ws_recv_frame(req, &frame, frame.len) != ESP_OK) return ESP_FAIL;
    req_buf[frame.len] = 0;
    if (frame.type == HTTPD_WS_TYPE_TEXT &&
        peer_fwd_handle(req_buf, fd)) {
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
    int n = dispatch_op(req_buf, out_buf, OUT_SZ, HTTP_CLI_WS, fd);
    httpd_ws_frame_t out = {
        .type = HTTPD_WS_TYPE_TEXT,
        .payload = (uint8_t *)out_buf,
        .len = (size_t)n,
    };
    esp_err_t e = httpd_ws_send_frame(req, &out);
    xSemaphoreGiveRecursive(mu);
    return e;
}

#if CONFIG_BTGW_ROLE_HW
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
    ble_evq = buf_alloc(BLE_EVQ_BYTES);
    if (!req_buf || !out_buf || !result_buf || !evq) {
        ESP_LOGE(TAG, "no RAM for the websocket buffers (%u bytes); HTTP is off",
                 (unsigned)(REQ_SZ + OUT_SZ + RESULT_SZ + EVQ_BYTES));
        free(req_buf); free(out_buf); free(result_buf); free(evq); free(ble_evq);
        req_buf = out_buf = result_buf = NULL;
        evq = NULL;
        ble_evq = NULL;
        return;
    }
    evq_mu = xSemaphoreCreateRecursiveMutex();
    fs_on_watch(fs_watch_cb);
    pex_bus_set_builtin_hook(bus_builtin_hook);
    ble_web_start();
    mu = xSemaphoreCreateRecursiveMutex();
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    cfg.max_uri_handlers = 40;
    cfg.max_resp_headers = 12;
    cfg.lru_purge_enable = true;
    cfg.keep_alive_enable = true;
    cfg.keep_alive_idle = 20;
    cfg.keep_alive_interval = 5;
    cfg.keep_alive_count = 3;
    cfg.close_fn = ws_close_fn;
    cfg.send_wait_timeout = 20;
    cfg.recv_wait_timeout = 15;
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
        { .uri = "/api/op", .method = HTTP_POST, .handler = op_http_post },
        { .uri = "/api/ota", .method = HTTP_POST, .handler = ota_http_post },
        { .uri = "/api/ota", .method = HTTP_PUT, .handler = ota_http_post },
        { .uri = "/api/fs/tar", .method = HTTP_POST, .handler = fs_tar_upload },
        { .uri = "/api/fs/tar", .method = HTTP_PUT, .handler = fs_tar_upload },
        { .uri = "/api/fs", .method = HTTP_GET, .handler = fs_get },
        { .uri = "/api/fs/*", .method = HTTP_GET, .handler = fs_get },
        { .uri = "/api/fs/*", .method = HTTP_PUT, .handler = fs_put },
        { .uri = "/api/fs/*", .method = HTTP_DELETE, .handler = fs_del },
        { .uri = "/api/fs/rename", .method = HTTP_POST, .handler = fs_rename_op },
        { .uri = "/api/psram/cache", .method = HTTP_POST, .handler = psram_cache_post },
        { .uri = "/api/pex/install", .method = HTTP_POST, .handler = pex_install_post },
        { .uri = "/api/pex/stream/*", .method = HTTP_POST, .handler = pex_stream_post },
        { .uri = "/api/peer/*", .method = HTTP_GET, .handler = peer_http_proxy_handler },
        { .uri = "/api/peer/*", .method = HTTP_POST, .handler = peer_http_proxy_handler },
        { .uri = "/api/peer/*", .method = HTTP_PUT, .handler = peer_http_proxy_handler },
        { .uri = "/api/peer/*", .method = HTTP_DELETE, .handler = peer_http_proxy_handler },
#if CONFIG_BTGW_SD_SPI
        { .uri = "/api/sd", .method = HTTP_GET, .handler = sd_status_get },
        { .uri = "/api/sd/format", .method = HTTP_POST, .handler = sd_format_post },
        { .uri = "/api/sd/bench", .method = HTTP_POST, .handler = sd_bench_post },
        { .uri = "/api/sd/rename", .method = HTTP_POST, .handler = sd_rename_post },
        { .uri = "/api/sd/files", .method = HTTP_GET, .handler = sd_files_get },
        { .uri = "/api/sd/files/*", .method = HTTP_GET, .handler = sd_files_get },
        { .uri = "/api/sd/files/*", .method = HTTP_PUT, .handler = sd_files_put },
        { .uri = "/api/sd/files/*", .method = HTTP_DELETE, .handler = sd_files_del },
#endif
#if CONFIG_BTGW_ROLE_HW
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

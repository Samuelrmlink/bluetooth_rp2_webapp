/* HTTP reverse proxy for /api/peer/<name>/<rest> on ESP32-C5 / ESP32-C6.
 *
 * Mirrors RP2350's src/net/peer_proxy.c for HTTP requests (GET, POST, PUT,
 * DELETE): resolves <name> via mdns_adv_peer(), opens a transient lwIP TCP
 * socket with bounded connect/IO timeouts, forwards the request headers and
 * optional body, and streams the upstream response headers and body (both
 * Content-Length / close-delimited and Transfer-Encoding: chunked, including
 * Content-Encoding: gzip) back through esp_http_server.
 *
 * All buffers >= 512 B are allocated on the heap in a single proxy_ctx_t so
 * the httpd task stack stays tiny.
 */
#include "peer_http_proxy.h"

#include "mdns_adv.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <unistd.h>

#include "esp_log.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static const char *TAG = "peer_http";

#define PROXY_HDR_MAX        1536
#define PROXY_IO_SZ          1024
#define PROXY_CONNECT_SEC    3
#define PROXY_IO_SEC         10
#define PROXY_RECV_RETRIES   2

typedef struct {
    char peer[64];
    char ip[16];
    char status[64];
    char ctype[96];
    char cenc[32];
    char cdisp[128];
    char crange[64];
    char aranges[32];
    char req_ctype[96];
    char req_aenc[64];
    char req_range[64];
    char hdr[PROXY_HDR_MAX + 1];
    char io[PROXY_IO_SZ];
    bool is_chunked;
    bool has_clen;
    uint64_t clen;
} proxy_ctx_t;

enum {
    CK_SIZE = 0,
    CK_DATA,
    CK_DATA_CR,
    CK_DATA_LF,
};

typedef struct {
    int state;
    size_t rem;
    bool in_ext;
    bool got_digit;
} chunk_dec_t;

static void set_cors_and_cache(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "GET, PUT, POST, DELETE, OPTIONS");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type, Range");
    httpd_resp_set_hdr(req, "Access-Control-Expose-Headers", "Content-Range, Accept-Ranges, Content-Length");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
}

static esp_err_t send_err_json(httpd_req_t *req, const char *status, const char *msg) {
    char body[128];
    snprintf(body, sizeof body, "{\"ok\":false,\"error\":\"%s\"}", msg ? msg : "error");
    set_cors_and_cache(req);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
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

static void strip_crlf(char *s) {
    for (char *p = s; *p; p++) {
        if (*p == '\r' || *p == '\n') {
            *p = 0;
            return;
        }
    }
}

static bool peer_name_ok(const char *s) {
    if (!s || !s[0] || strlen(s) > 63) return false;
    if (strstr(s, "..")) return false;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7f || c == '/' || c == '\\') return false;
    }
    return true;
}

/* Parse /api/peer/<peer_name>[/<rest>] -> peer_name (URL-decoded) and rest
 * (starting with '/', including query string). Rejects empty peer names, "..",
 * or control characters. */
static bool parse_peer_uri(const char *uri, char *peer, size_t pcap, const char **rest_out, bool *prefix_slash) {
    if (!uri || strncmp(uri, "/api/peer/", 10) != 0) return false;
    const char *p = uri + 10;
    const char *slash = strchr(p, '/');
    size_t n = slash ? (size_t)(slash - p) : strlen(p);
    const char *q = memchr(p, '?', n);
    if (q) n = (size_t)(q - p);
    if (!n || n >= pcap) return false;

    memcpy(peer, p, n);
    peer[n] = 0;
    url_decode(peer);
    if (!peer_name_ok(peer)) return false;

    const char *rest = slash ? slash : (q ? q : "/");
    *prefix_slash = (!slash && q != NULL);
    if (strstr(rest, "..") || strchr(rest, '\r') || strchr(rest, '\n') || strchr(rest, '\\')) {
        return false;
    }
    *rest_out = rest;
    return true;
}

static const char *method_name(int method) {
    switch (method) {
        case HTTP_GET:    return "GET";
        case HTTP_POST:   return "POST";
        case HTTP_PUT:    return "PUT";
        case HTTP_DELETE: return "DELETE";
        default:          return NULL;
    }
}

static int connect_upstream(const char *ip, uint16_t port) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port ? port : 80);
    if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) return -1;

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        close(fd);
        return -1;
    }

    int rc = connect(fd, (struct sockaddr *)&sa, sizeof sa);
    if (rc < 0 && errno != EINPROGRESS) {
        close(fd);
        return -1;
    }
    if (rc < 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        struct timeval tv = { .tv_sec = PROXY_CONNECT_SEC, .tv_usec = 0 };
        rc = select(fd + 1, NULL, &wfds, NULL, &tv);
        if (rc <= 0) {
            close(fd);
            return -1;
        }
        int so_err = 0;
        socklen_t slen = sizeof so_err;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) < 0 || so_err != 0) {
            close(fd);
            return -1;
        }
    }

    if (fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) < 0) {
        close(fd);
        return -1;
    }

    struct timeval io_tv = { .tv_sec = PROXY_IO_SEC, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &io_tv, sizeof io_tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &io_tv, sizeof io_tv);
    return fd;
}

static bool send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t w = send(fd, p + off, len - off, 0);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}

static bool strcasestr_tok(const char *hay, const char *needle) {
    size_t nl = strlen(needle);
    if (!nl) return true;
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nl) == 0) return true;
    }
    return false;
}

static void copy_hdr_val(char *dst, size_t cap, const char *val, size_t vlen) {
    while (vlen > 0 && (val[vlen - 1] == ' ' || val[vlen - 1] == '\t' || val[vlen - 1] == '\r')) {
        vlen--;
    }
    if (vlen >= cap) vlen = cap - 1;
    memcpy(dst, val, vlen);
    dst[vlen] = 0;
}

/* Parse upstream HTTP response status line and headers up to end_hdr (pointing at "\r\n\r\n"). */
static int parse_response_headers(proxy_ctx_t *ctx, const char *end_hdr) {
    const char *eol = strstr(ctx->hdr, "\r\n");
    if (!eol || eol > end_hdr) return -1;
    if (strncmp(ctx->hdr, "HTTP/1.", 7) != 0) return -1;
    const char *sp = memchr(ctx->hdr, ' ', (size_t)(eol - ctx->hdr));
    if (!sp) return -1;
    while (sp < eol && *sp == ' ') sp++;
    if (sp >= eol) return -1;

    copy_hdr_val(ctx->status, sizeof ctx->status, sp, (size_t)(eol - sp));
    int code = atoi(ctx->status);
    if (code < 100 || code > 599) return -1;

    const char *line = eol + 2;
    while (line < end_hdr) {
        const char *next = strstr(line, "\r\n");
        if (!next || next > end_hdr) break;
        const char *colon = memchr(line, ':', (size_t)(next - line));
        if (colon) {
            size_t klen = (size_t)(colon - line);
            const char *val = colon + 1;
            while (val < next && (*val == ' ' || *val == '\t')) val++;
            size_t vlen = (size_t)(next - val);

            if (klen == 12 && strncasecmp(line, "Content-Type", 12) == 0) {
                copy_hdr_val(ctx->ctype, sizeof ctx->ctype, val, vlen);
            } else if (klen == 16 && strncasecmp(line, "Content-Encoding", 16) == 0) {
                copy_hdr_val(ctx->cenc, sizeof ctx->cenc, val, vlen);
            } else if (klen == 19 && strncasecmp(line, "Content-Disposition", 19) == 0) {
                copy_hdr_val(ctx->cdisp, sizeof ctx->cdisp, val, vlen);
            } else if (klen == 13 && strncasecmp(line, "Content-Range", 13) == 0) {
                copy_hdr_val(ctx->crange, sizeof ctx->crange, val, vlen);
            } else if (klen == 13 && strncasecmp(line, "Accept-Ranges", 13) == 0) {
                copy_hdr_val(ctx->aranges, sizeof ctx->aranges, val, vlen);
            } else if (klen == 14 && strncasecmp(line, "Content-Length", 14) == 0) {
                char tmp[24];
                copy_hdr_val(tmp, sizeof tmp, val, vlen);
                char *endp = NULL;
                unsigned long long v = strtoull(tmp, &endp, 10);
                if (endp && endp != tmp && *endp == 0) {
                    ctx->has_clen = true;
                    ctx->clen = (uint64_t)v;
                }
            } else if (klen == 17 && strncasecmp(line, "Transfer-Encoding", 17) == 0) {
                char tmp[48];
                copy_hdr_val(tmp, sizeof tmp, val, vlen);
                if (strcasestr_tok(tmp, "chunked")) {
                    ctx->is_chunked = true;
                }
            }
        }
        line = next + 2;
    }
    return code;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Feed upstream chunked-encoded bytes to decoder and forward raw payload slices
 * via httpd_resp_send_chunk(). Returns:
 *   0 = need more bytes
 *   1 = final 0-length chunk reached cleanly
 *  -1 = protocol or downstream send error */
static int chunk_dec_feed(chunk_dec_t *d, httpd_req_t *req, const char *buf, size_t len) {
    size_t i = 0;
    while (i < len) {
        if (d->state == CK_DATA) {
            size_t avail = len - i;
            size_t take = avail < d->rem ? avail : d->rem;
            if (take > 0) {
                if (httpd_resp_send_chunk(req, buf + i, (ssize_t)take) != ESP_OK) return -1;
                i += take;
                d->rem -= take;
            }
            if (d->rem == 0) d->state = CK_DATA_CR;
            continue;
        }
        char c = buf[i++];
        if (d->state == CK_SIZE) {
            if (c == '\r') continue;
            if (c == '\n') {
                if (!d->got_digit) return -1;
                if (d->rem == 0) return 1;
                d->state = CK_DATA;
                continue;
            }
            if (d->in_ext) continue;
            if (c == ';' || c == ' ' || c == '\t') {
                if (!d->got_digit) return -1;
                d->in_ext = true;
                continue;
            }
            int hv = hex_val(c);
            if (hv < 0) return -1;
            if (d->rem > 0x0FFFFFFFu) return -1;
            d->rem = (d->rem << 4) | (size_t)hv;
            d->got_digit = true;
        } else if (d->state == CK_DATA_CR) {
            if (c == '\r') {
                d->state = CK_DATA_LF;
            } else if (c == '\n') {
                d->state = CK_SIZE;
                d->rem = 0;
                d->in_ext = false;
                d->got_digit = false;
            } else {
                return -1;
            }
        } else if (d->state == CK_DATA_LF) {
            if (c != '\n') return -1;
            d->state = CK_SIZE;
            d->rem = 0;
            d->in_ext = false;
            d->got_digit = false;
        }
    }
    return 0;
}

esp_err_t peer_http_proxy_handler(httpd_req_t *req) {
    const char *meth = method_name(req->method);
    if (!meth) {
        return send_err_json(req, "405 Method Not Allowed", "unsupported method");
    }

    proxy_ctx_t *ctx = calloc(1, sizeof *ctx);
    if (!ctx) {
        return send_err_json(req, "503 Service Unavailable", "out of memory");
    }

    int fd = -1;
    esp_err_t ret = ESP_OK;

    const char *rest = "/";
    bool prefix_slash = false;
    if (!parse_peer_uri(req->uri, ctx->peer, sizeof ctx->peer, &rest, &prefix_slash)) {
        ret = send_err_json(req, "400 Bad Request", "bad peer path");
        goto cleanup;
    }

    if (!mdns_adv_peers_enabled()) {
        ret = send_err_json(req, "403 Forbidden", "peer discovery is disabled");
        goto cleanup;
    }

    uint16_t port = 80;
    if (!mdns_adv_peer(ctx->peer, ctx->ip, sizeof ctx->ip, &port)) {
        ret = send_err_json(req, "502 Bad Gateway", "unknown peer");
        goto cleanup;
    }

    /* Read client request headers before any httpd_resp_* calls. */
    if (httpd_req_get_hdr_value_str(req, "Content-Type", ctx->req_ctype, sizeof ctx->req_ctype) == ESP_OK) {
        strip_crlf(ctx->req_ctype);
    } else {
        ctx->req_ctype[0] = 0;
    }
    if (httpd_req_get_hdr_value_str(req, "Range", ctx->req_range, sizeof ctx->req_range) == ESP_OK) {
        strip_crlf(ctx->req_range);
    } else {
        ctx->req_range[0] = 0;
    }
    if (ctx->req_range[0]) {
        /* Avoid requesting gzip transfer coding for byte-range slices. */
        ctx->req_aenc[0] = 0;
    } else if (httpd_req_get_hdr_value_str(req, "Accept-Encoding", ctx->req_aenc, sizeof ctx->req_aenc) == ESP_OK) {
        strip_crlf(ctx->req_aenc);
    } else if (req->method == HTTP_GET) {
        snprintf(ctx->req_aenc, sizeof ctx->req_aenc, "gzip");
    } else {
        ctx->req_aenc[0] = 0;
    }

    /* Build upstream HTTP/1.1 request headers. */
    int n = 0;
    if (port && port != 80) {
        n = snprintf(ctx->hdr, sizeof ctx->hdr,
                     "%s %s%s HTTP/1.1\r\n"
                     "Host: %s:%u\r\n"
                     "Connection: close\r\n",
                     meth, prefix_slash ? "/" : "", rest, ctx->ip, (unsigned)port);
    } else {
        n = snprintf(ctx->hdr, sizeof ctx->hdr,
                     "%s %s%s HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "Connection: close\r\n",
                     meth, prefix_slash ? "/" : "", rest, ctx->ip);
    }
    if (n > 0 && n < PROXY_HDR_MAX && ctx->req_aenc[0]) {
        n += snprintf(ctx->hdr + n, sizeof ctx->hdr - (size_t)n,
                      "Accept-Encoding: %s\r\n", ctx->req_aenc);
    }
    if (n > 0 && n < PROXY_HDR_MAX && ctx->req_range[0]) {
        n += snprintf(ctx->hdr + n, sizeof ctx->hdr - (size_t)n,
                      "Range: %s\r\n", ctx->req_range);
    }
    if (n > 0 && n < PROXY_HDR_MAX && ctx->req_ctype[0]) {
        n += snprintf(ctx->hdr + n, sizeof ctx->hdr - (size_t)n,
                      "Content-Type: %s\r\n", ctx->req_ctype);
    }
    if (n > 0 && n < PROXY_HDR_MAX &&
        (req->content_len > 0 || req->method == HTTP_POST || req->method == HTTP_PUT)) {
        n += snprintf(ctx->hdr + n, sizeof ctx->hdr - (size_t)n,
                      "Content-Length: %u\r\n", (unsigned)req->content_len);
    }
    if (n <= 0 || n + 2 >= PROXY_HDR_MAX) {
        ret = send_err_json(req, "400 Bad Request", "request headers too large");
        goto cleanup;
    }
    ctx->hdr[n++] = '\r';
    ctx->hdr[n++] = '\n';
    ctx->hdr[n] = 0;

    fd = connect_upstream(ctx->ip, port);
    if (fd < 0) {
        ESP_LOGW(TAG, "connect %s (%s:%u) failed", ctx->peer, ctx->ip, (unsigned)port);
        ret = send_err_json(req, "502 Bad Gateway", "peer connect failed");
        goto cleanup;
    }

    if (!send_all(fd, ctx->hdr, (size_t)n)) {
        ret = send_err_json(req, "502 Bad Gateway", "peer send failed");
        goto cleanup;
    }

    /* Stream request body (if any) to upstream. */
    size_t req_left = req->content_len;
    int timeouts = 0;
    while (req_left > 0) {
        size_t want = req_left > sizeof ctx->io ? sizeof ctx->io : req_left;
        int r = httpd_req_recv(req, ctx->io, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts <= PROXY_RECV_RETRIES) continue;
            ret = send_err_json(req, "408 Request Timeout", "client body timeout");
            goto cleanup;
        }
        if (r <= 0) {
            ret = ESP_FAIL;
            goto cleanup;
        }
        timeouts = 0;
        if (!send_all(fd, ctx->io, (size_t)r)) {
            ret = send_err_json(req, "502 Bad Gateway", "peer send failed");
            goto cleanup;
        }
        req_left -= (size_t)r;
    }

    /* Read upstream response status line and headers into ctx->hdr. */
    size_t hdr_len = 0;
    char *end_hdr = NULL;
    while (hdr_len < PROXY_HDR_MAX) {
        ssize_t r = recv(fd, ctx->hdr + hdr_len, PROXY_HDR_MAX - hdr_len, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        hdr_len += (size_t)r;
        ctx->hdr[hdr_len] = 0;
        end_hdr = strstr(ctx->hdr, "\r\n\r\n");
        if (end_hdr) break;
    }
    if (!end_hdr) {
        ESP_LOGW(TAG, "bad/incomplete response header from %s (%u B)", ctx->peer, (unsigned)hdr_len);
        ret = send_err_json(req, "502 Bad Gateway", "bad peer response");
        goto cleanup;
    }

    int status_code = parse_response_headers(ctx, end_hdr);
    if (status_code < 0) {
        ret = send_err_json(req, "502 Bad Gateway", "bad peer response");
        goto cleanup;
    }

    /* Set downstream response status and headers (pointers live in ctx until cleanup). */
    set_cors_and_cache(req);
    httpd_resp_set_status(req, ctx->status);
    httpd_resp_set_type(req, ctx->ctype[0] ? ctx->ctype : "application/octet-stream");
    if (ctx->cenc[0]) {
        httpd_resp_set_hdr(req, "Content-Encoding", ctx->cenc);
    }
    if (ctx->cdisp[0]) {
        httpd_resp_set_hdr(req, "Content-Disposition", ctx->cdisp);
    }
    if (ctx->crange[0]) {
        httpd_resp_set_hdr(req, "Content-Range", ctx->crange);
    }
    if (ctx->aranges[0]) {
        httpd_resp_set_hdr(req, "Accept-Ranges", ctx->aranges);
    }

    if (status_code == 204 || status_code == 304 ||
        (!ctx->is_chunked && ctx->has_clen && ctx->clen == 0)) {
        ret = httpd_resp_send(req, NULL, 0);
        goto cleanup;
    }

    const char *body0 = end_hdr + 4;
    size_t body0_len = hdr_len - (size_t)(body0 - ctx->hdr);

    if (ctx->is_chunked) {
        chunk_dec_t dec;
        memset(&dec, 0, sizeof dec);
        int st = body0_len ? chunk_dec_feed(&dec, req, body0, body0_len) : 0;
        while (st == 0) {
            ssize_t r = recv(fd, ctx->io, sizeof ctx->io, 0);
            if (r < 0) {
                if (errno == EINTR) continue;
                st = -1;
                break;
            }
            if (r == 0) {
                st = -1; /* premature EOF before 0-length terminator */
                break;
            }
            st = chunk_dec_feed(&dec, req, ctx->io, (size_t)r);
        }
        if (st == 1) {
            ret = httpd_resp_send_chunk(req, NULL, 0);
        } else {
            ret = ESP_FAIL;
        }
    } else {
        uint64_t rem = ctx->has_clen ? ctx->clen : UINT64_MAX;
        if (body0_len > 0 && rem > 0) {
            size_t send_n = (uint64_t)body0_len > rem ? (size_t)rem : body0_len;
            if (httpd_resp_send_chunk(req, body0, (ssize_t)send_n) != ESP_OK) {
                ret = ESP_FAIL;
                goto cleanup;
            }
            if (ctx->has_clen) rem -= send_n;
        }
        bool ok = true;
        while (rem > 0) {
            size_t want = sizeof ctx->io;
            if (ctx->has_clen && rem < want) want = (size_t)rem;
            ssize_t r = recv(fd, ctx->io, want, 0);
            if (r < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            if (r == 0) {
                if (ctx->has_clen && rem > 0) ok = false;
                break;
            }
            if (httpd_resp_send_chunk(req, ctx->io, (ssize_t)r) != ESP_OK) {
                ok = false;
                break;
            }
            if (ctx->has_clen) rem -= (uint64_t)r;
        }
        if (ok) {
            ret = httpd_resp_send_chunk(req, NULL, 0);
        } else {
            ret = ESP_FAIL;
        }
    }

cleanup:
    if (fd >= 0) close(fd);
    free(ctx);
    return ret;
}

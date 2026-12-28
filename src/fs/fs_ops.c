/* fs.stat: up to 32 editor paths, for a browser that reconnected.
 * LittleFS is answered in this call. An SD path is read by the storage
 * worker and comes back as fs.stated. fs.changed is the live notice.
 *
 * fs.read / fs.write move one chunk (WS_FILE_RAW bytes, base64) over the
 * same websocket. HTTP /api/fs and /api/sd stay. A chunk is sent only when
 * ws_link_allow_bulk says the send buffer still has room for telemetry;
 * otherwise the answer is `busy` and the client retries the same offset.
 * An sd/ path is one sd_jobs step per call. The worker is the only thing
 * that touches the card, so this returns busy until that step finishes. */
#include "fs/fs_watch.h"

#include <stdio.h>
#include <string.h>

#include <stdbool.h>

#include "api/api.h"
#include "api/ops.h"
#include "autoconf.h"
#include "fs/fs.h"
#include "fs/fs_untar.h"
#include "net/http.h"
#include "net/ws_link.h"
#if CONFIG_NET_HTTP_SERVER && !defined(BTGW_HOST_TEST)
#include "lwip/opt.h"
#endif

#if CONFIG_SD
#include "sd/sd_jobs.h"
#include "sd/sd_store.h"
#endif

static int is_sd_path(const char *path) {
    return path && (strcmp(path, "sd") == 0 || strncmp(path, "sd/", 3) == 0);
}

static const char *sd_rel(const char *path) {
    if (strcmp(path, "sd") == 0) {
        return "";
    }
    return path + 3;
}

static void norm_path(char *p) {
    if (!p) { return; }
    char *s = p;
    while (*s == '/') { s++; }
    if (s != p) { memmove(p, s, strlen(s) + 1); }
    size_t n = strlen(p);
    while (n > 0 && p[n - 1] == '/') { p[--n] = '\0'; }
}

#define FS_LIST_REPLY_MAX 1400u
#define FS_LIST_LOW_WATER 180u

/* Shared static scratch buffers (core0's stack is 2 KB; all fs_ops run
 * serially on core0 so sharing avoids ~7 KB of duplicate BSS). */
static char     s_esc1[FS_PATH_MAX * 2 + 4];
static char     s_esc2[FS_PATH_MAX * 2 + 4];
static char     s_tmp_path[256];
static uint8_t  s_raw[WS_FILE_RAW];
static char     s_b64[((WS_FILE_RAW + 2) / 3) * 4 + 1];

typedef struct {
    const char *dir;
    long offset;
    long max;
    long total;
    long added;
    bool more;
    bool stopped;
    size_t len;
    size_t budget;
    char *buf;
    char *ent;
    size_t ent_cap;
} fs_list_acc_t;

static void list_acc_add(fs_list_acc_t *a, const char *name, bool is_dir, uint32_t size) {
    long idx = a->total++;
    if (idx < a->offset) { return; }
    if (a->stopped || a->added >= a->max) {
        a->more = true;
        return;
    }
    if (a->len + FS_LIST_LOW_WATER > a->budget) {
        a->stopped = true;
        a->more = true;
        return;
    }
    api_json_escape(s_esc1, sizeof s_esc1, name);
    if (a->dir && a->dir[0]) {
        snprintf(s_tmp_path, sizeof s_tmp_path, "%s/%s", a->dir, name);
    } else {
        snprintf(s_tmp_path, sizeof s_tmp_path, "%s", name);
    }
    api_json_escape(s_esc2, sizeof s_esc2, s_tmp_path);
    int w = snprintf(a->ent, a->ent_cap,
                     "{\"name\":\"%s\",\"path\":\"%s\",\"size\":%lu,\"dir\":%s}",
                     s_esc1, s_esc2, (unsigned long)(is_dir ? 0u : size),
                     is_dir ? "true" : "false");
    if (w <= 0 || (size_t)w >= a->ent_cap) {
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
    if (a->added > 0) {
        a->buf[a->len++] = ',';
    }
    memcpy(a->buf + a->len, a->ent, (size_t)w);
    a->len += (size_t)w;
    a->buf[a->len] = '\0';
    a->added++;
}

static void lfs_list_cb(const char *name, bool is_dir, size_t size, void *ctx) {
    list_acc_add((fs_list_acc_t *)ctx, name, is_dir, (uint32_t)size);
}

/* 1: a final answer was sent (ok or a hard error). 0: `busy`, and an SD
 * result that is already READY must stay READY for the same retry. */
static int reply_chunk(api_reply_fn reply, void *ctx, long id, const char *path,
                       uint32_t offset, uint32_t size, unsigned n, int eof,
                       const uint8_t *raw) {
    char *b = api_scratch();
    unsigned frame;
    if (!ws_b64_encode(raw, n, s_b64, sizeof s_b64)) {
        api_reply_err(reply, ctx, id, "io", "encode");
        return 1;
    }
    api_json_escape(s_esc1, sizeof s_esc1, path);
    size_t plen = strlen(path);
    int is_gz = (offset == 0 && plen > 3 && path[plen - 3] == '.' &&
                 (path[plen - 2] == 'g' || path[plen - 2] == 'G') &&
                 (path[plen - 1] == 'z' || path[plen - 1] == 'Z') &&
                 n >= 2 && raw && raw[0] == 0x1fu && raw[1] == 0x8bu);
    snprintf(b, api_scratch_size(),
             "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":%u,\"eof\":%s%s,\"data\":\"%s\"}",
             s_esc1, (unsigned long)offset, (unsigned long)size, n, eof ? "true" : "false",
             is_gz ? ",\"encoding\":\"gzip\"" : "", s_b64);
    frame = (unsigned)strlen(b) + 48u;
    if (frame > 65535u) {
        frame = 65535u;
    }
    if (!http_ws_bulk_ok(ctx, (uint16_t)frame)) {
        api_reply_err(reply, ctx, id, "busy", "telemetry has the link");
        return 0;
    }
    api_reply_ok(reply, ctx, id, b);
    return 1;
}

static int reply_wrote(api_reply_fn reply, void *ctx, long id, const char *path,
                       uint32_t offset, uint32_t size, unsigned n) {
    char *b = api_scratch();
    unsigned frame;
    api_json_escape(s_esc1, sizeof s_esc1, path);
    snprintf(b, api_scratch_size(),
             "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":%u}",
             s_esc1, (unsigned long)offset, (unsigned long)size, n);
    frame = (unsigned)strlen(b) + 48u;
    if (!http_ws_bulk_ok(ctx, (uint16_t)frame)) {
        api_reply_err(reply, ctx, id, "busy", "telemetry has the link");
        return 0;
    }
    api_reply_ok(reply, ctx, id, b);
    return 1;
}

static size_t fs_read_lfs_max_raw(size_t bcap, size_t prefix_est) {
    size_t cap_fit = bcap > prefix_est + 16u ? (((bcap - prefix_est - 16u) / 4u) * 3u) : WS_FILE_RAW;
#ifdef TCP_SND_BUF
    unsigned hr = ws_link_bulk_headroom((unsigned)TCP_SND_BUF);
    size_t hr_fit = hr > prefix_est + 96u ? (((hr - prefix_est - 96u) / 4u) * 3u) : WS_FILE_RAW;
    if (hr_fit < cap_fit) {
        cap_fit = hr_fit;
    }
#endif
    /* Align down to a multiple of 3 (clean base64 blocks), bounded by [WS_FILE_RAW, WS_FILE_READ_MAX]. */
    cap_fit = (cap_fit / 3u) * 3u;
    if (cap_fit < WS_FILE_RAW) {
        cap_fit = WS_FILE_RAW;
    }
    if (cap_fit > WS_FILE_READ_MAX) {
        cap_fit = WS_FILE_READ_MAX;
    }
    return cap_fit;
}

static int clamp_read(long *offset, long *len, long max_len) {
    if (*offset < 0) {
        return -1;
    }
    if (*len <= 0 || *len > max_len) {
        *len = max_len;
    }
    return 0;
}

static void op_fs_read_lfs(const char *path, long offset, long len,
                           api_reply_fn reply, void *ctx, long id) {
    size_t sz = 0;
    size_t n;
    int h;
    int got;
    if (!fs_valid_path(path)) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    if (!fs_stat(path, &sz)) {
        api_reply_err(reply, ctx, id, fs_is_dir(path) ? "bad_request" : "not_found",
                      fs_is_dir(path) ? "not a file" : "not found");
        return;
    }
    char *b = api_scratch();
    size_t bcap = api_scratch_size();
    api_json_escape(s_esc1, sizeof s_esc1, path);
    size_t prefix_est = strlen(s_esc1) + 128u;
    size_t max_raw = fs_read_lfs_max_raw(bcap, prefix_est);
    if ((uint32_t)offset >= sz) {
        reply_chunk(reply, ctx, id, path, (uint32_t)offset, (uint32_t)sz, 0, 1, s_raw);
        return;
    }
    if (len <= 0 || (size_t)len > max_raw) {
        len = (long)max_raw;
    }
    n = (size_t)len;
    if ((size_t)offset + n > sz) {
        n = sz - (size_t)offset;
    }
    h = fs_begin_read(path, &sz);
    if (h == FS_ERR_BUSY) {
        api_reply_err(reply, ctx, id, "busy", "file is open");
        return;
    }
    if (h < 0) {
        api_reply_err(reply, ctx, id, h == -2 ? "not_found" : "io", h == -2 ? "not found" : "read failed");
        return;
    }
    if (offset && fs_read_seek(h, (size_t)offset) < 0) {
        fs_end_read(h);
        api_reply_err(reply, ctx, id, "io", "seek failed");
        return;
    }
    /* Read raw bytes into the tail of api_scratch() and base64-encode forward
     * into the JSON envelope at the head of api_scratch() — zero extra static BSS. */
    uint8_t *raw_tail = (uint8_t *)(b + bcap - n);
    got = fs_read(h, raw_tail, n);
    fs_end_read(h);
    if (got < 0) {
        api_reply_err(reply, ctx, id, "io", "read failed");
        return;
    }
    int eof = ((size_t)offset + (size_t)got >= sz);
    size_t plen = strlen(path);
    int is_gz = (offset == 0 && plen > 3 && path[plen - 3] == '.' &&
                 (path[plen - 2] == 'g' || path[plen - 2] == 'G') &&
                 (path[plen - 1] == 'z' || path[plen - 1] == 'Z') &&
                 got >= 2 && raw_tail[0] == 0x1fu && raw_tail[1] == 0x8bu);
    int pre = snprintf(b, bcap - n,
                       "{\"path\":\"%s\",\"offset\":%lu,\"size\":%lu,\"n\":%u,\"eof\":%s%s,\"data\":\"",
                       s_esc1, (unsigned long)offset, (unsigned long)sz, (unsigned)got,
                       eof ? "true" : "false", is_gz ? ",\"encoding\":\"gzip\"" : "");
    size_t b64_need = (((size_t)got + 2u) / 3u) * 4u;
    if (pre <= 0 || (size_t)pre + b64_need + 4u > bcap) {
        api_reply_err(reply, ctx, id, "io", "encode");
        return;
    }
    size_t b64_len = (got > 0) ? ws_b64_encode(raw_tail, (size_t)got, b + pre, bcap - (size_t)pre) : 0u;
    if (got > 0 && b64_len == 0u) {
        api_reply_err(reply, ctx, id, "io", "encode");
        return;
    }
    size_t end = (size_t)pre + b64_len;
    b[end++] = '"';
    b[end++] = '}';
    b[end] = '\0';
    unsigned frame = (unsigned)end + 48u;
    if (frame > 65535u) {
        frame = 65535u;
    }
    if (!http_ws_bulk_ok(ctx, (uint16_t)frame)) {
        api_reply_err(reply, ctx, id, "busy", "telemetry has the link");
        return;
    }
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_write_lfs(const char *path, long offset, const uint8_t *raw, unsigned n, int trunc,
                            api_reply_fn reply, void *ctx, long id) {
    static uint8_t mem[1024];
    int mode;
    int h;
    int wr;
    int32_t sz;
    if (fs_file_mem() > sizeof mem) {
        api_reply_err(reply, ctx, id, "io", "file handle");
        return;
    }
    if (!fs_valid_path(path) || fs_is_dir(path)) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    if ((uint32_t)offset > FS_FILE_MAX || n > FS_FILE_MAX || (uint32_t)offset + n > FS_FILE_MAX) {
        api_reply_err(reply, ctx, id, "too_large", "file limit is 1 MiB");
        return;
    }
    mode = (trunc || offset == 0) ? FS_O_WRITE : FS_O_UPDATE;
    h = fs_fopen(path, mode, mem);
    if (h == FS_ERR_BUSY) {
        api_reply_err(reply, ctx, id, "busy", "file is open");
        return;
    }
    if (h < 0) {
        api_reply_err(reply, ctx, id, h == -2 ? "not_found" : "io", h == -2 ? "not found" : "open failed");
        return;
    }
    if (offset && mode != FS_O_WRITE && fs_fseek(h, (uint32_t)offset) < 0) {
        fs_fclose(h);
        api_reply_err(reply, ctx, id, "io", "seek failed");
        return;
    }
    wr = n ? fs_fwrite(h, raw, n) : 0;
    sz = fs_fsize(h);
    fs_fclose(h);
    if (wr < 0) {
        api_reply_err(reply, ctx, id, wr == FS_ERR_TOOLARGE ? "too_large" : "io",
                      wr == FS_ERR_TOOLARGE ? "file limit is 1 MiB" : "write failed");
        return;
    }
    reply_wrote(reply, ctx, id, path, (uint32_t)offset, sz < 0 ? 0 : (uint32_t)sz, (unsigned)wr);
}

#if CONFIG_SD

enum { SW_IDLE = 0, SW_POST = 1, SW_READY = 2 };

static struct {
    int phase;
    int step;
    int file;
    int writing;
    int err;
    int n;
    int inited;
    uint32_t offset;
    uint32_t want;
    uint32_t token;
    uint64_t fsize;
    char path[SDJ_PATH_MAX + 1];
    char held[SDJ_PATH_MAX + 1];
    char full[FS_PATH_MAX + 1];
    uint8_t raw[WS_FILE_RAW];
} sw;

static int sd_match(const char *rel, uint32_t offset, uint32_t want, int writing) {
    return strcmp(sw.path, rel) == 0 && sw.offset == offset && sw.want == want && sw.writing == writing;
}

static int sd_post(void) {
    sdj_t req;
    memset(&req, 0, sizeof req);
    req.op = sw.step;
    if (sw.step == SDJ_MKDIR) {
        snprintf(req.path, sizeof req.path, "%s", sw.path);
        char *slash = strrchr(req.path, '/');
        if (!slash) {
            sw.step = SDJ_OPEN;
            req.op = SDJ_OPEN;
        } else {
            *slash = 0;
        }
    }
    if (sw.step == SDJ_OPEN) {
        req.op = SDJ_OPEN;
        snprintf(req.path, sizeof req.path, "%s", sw.path);
        req.mode = !sw.writing ? LS_RD : (sw.offset == 0 ? LS_WR : LS_RW);
    } else if (sw.step == SDJ_SEEK || sw.step == SDJ_READ || sw.step == SDJ_WRITE || sw.step == SDJ_CLOSE) {
        req.file = sw.file;
        req.pos = sw.offset;
        req.len = sw.want;
    }
    if (!sdj_post(&req, &sw.token)) {
        return 0;
    }
    if (sw.step == SDJ_WRITE && sw.want) {
        memcpy(sdj_buf(), sw.raw, sw.want);
    }
    return 1;
}

static void sd_on_done(const sdj_t *out) {
    int rc = out->rc;
    int step = sw.step;
    if (step == SDJ_READ && rc > 0) {
        sw.n = rc > (int)WS_FILE_RAW ? (int)WS_FILE_RAW : rc;
        memcpy(sw.raw, sdj_buf(), (size_t)sw.n);
        sw.fsize = out->size;
    } else if (step == SDJ_READ && rc == 0) {
        sw.n = 0;
        sw.fsize = out->size;
    } else if (step == SDJ_WRITE && rc >= 0) {
        sw.n = rc;
        sw.fsize = out->size;
    }
    sdj_finish(sw.token);
    if (rc < 0 && step != SDJ_CLOSE) {
        sw.err = rc;
        sw.phase = SW_READY;
        sw.step = 0;
        return;
    }
    if (step == SDJ_CLOSE) {
        sw.file = -1;
        sw.held[0] = 0;
        sw.step = 0;
        sw.phase = SW_IDLE;
        return;
    }
    if (step == SDJ_MKDIR) {
        sw.step = SDJ_OPEN;
        sw.phase = SW_IDLE;
        return;
    }
    if (step == SDJ_OPEN) {
        sw.file = rc;
        sw.fsize = out->size;
        snprintf(sw.held, sizeof sw.held, "%s", sw.path);
        if (sw.writing && sw.want == 0 && sw.offset == 0) {
            sw.n = 0;
            sw.phase = SW_READY;
            sw.step = 0;
            return;
        }
        sw.step = SDJ_SEEK;
        sw.phase = SW_IDLE;
        return;
    }
    if (step == SDJ_SEEK) {
        sw.step = sw.writing ? SDJ_WRITE : SDJ_READ;
        sw.phase = SW_IDLE;
        return;
    }
    sw.step = 0;
    sw.phase = SW_READY;
}

static void sd_begin(const char *rel, const char *full, uint32_t offset, uint32_t want,
                     int writing, const uint8_t *raw_in) {
    snprintf(sw.path, sizeof sw.path, "%s", rel);
    snprintf(sw.full, sizeof sw.full, "%s", full);
    sw.offset = offset;
    sw.want = want;
    sw.writing = writing;
    sw.err = 0;
    sw.n = 0;
    if (writing && raw_in && want) {
        memcpy(sw.raw, raw_in, want);
    }
    if (sw.file >= 0 && (strcmp(sw.held, rel) != 0 || (writing && offset == 0))) {
        sw.step = SDJ_CLOSE;
    } else if (sw.file < 0) {
        sw.step = (writing && strchr(rel, '/')) ? SDJ_MKDIR : SDJ_OPEN;
    } else {
        sw.step = SDJ_SEEK;
    }
    sw.phase = SW_IDLE;
}

/* Advance sw (fs.read/fs.write on SD) from the main loop so a completed
 * sd_jobs slot is harvested immediately with sdj_finish() and multi-step
 * OPEN -> SEEK -> READ/WRITE sequences do not stall waiting for client
 * retries. Without this, a client that disconnects or aborts mid-transfer
 * would leave s_state == SDJ_DONE forever, deadlocking every SD job user. */
static void sw_poll(void) {
    if (!sw.inited) {
        return;
    }
    if (sw.phase == SW_POST) {
        sdj_t out;
        enum sdj_state st = sdj_poll(sw.token, &out);
        if (st == SDJ_POSTED || st == SDJ_FILLING) {
            return;
        }
        if (st != SDJ_DONE) {
            sw.err = LS_EIO;
            sw.phase = SW_READY;
            sw.step = 0;
        } else {
            sd_on_done(&out);
        }
    }
    if (sw.phase == SW_IDLE && sw.step != 0) {
        if (sd_post()) {
            sw.phase = SW_POST;
        }
    }
}

/* 1: caller answers busy. 0: sw is READY for this request. */
static int sd_service(const char *rel, const char *full, uint32_t offset, uint32_t want,
                      int writing, const uint8_t *raw_in) {
    if (!sw.inited) {
        sw.file = -1;
        sw.inited = 1;
    }
    if (sw.phase == SW_POST) {
        sw_poll();
        if (sw.phase == SW_POST) {
            return 1;
        }
    }
    if (sw.phase == SW_READY) {
        if (sd_match(rel, offset, want, writing)) {
            return 0;
        }
        sw.phase = SW_IDLE;
        sw.step = 0;
        sw.err = 0;
    }
    if (sw.phase == SW_IDLE && sw.step != 0 && !sd_match(rel, offset, want, writing)) {
        /* The client moved on. Drop the queued next step and start this one.
         * A held file for another path is closed by sd_begin. */
        sw.step = 0;
        sw.err = 0;
    }
    if (sw.phase == SW_IDLE && sw.step == 0) {
        sd_begin(rel, full, offset, want, writing, raw_in);
    }
    if (sw.phase == SW_IDLE && sw.step != 0) {
        if (!sd_post()) {
            return 1;
        }
        sw.phase = SW_POST;
        return 1;
    }
    if (sw.phase == SW_READY && sd_match(rel, offset, want, writing)) {
        return 0;
    }
    return 1;
}

static void sd_fail_err(int err, api_reply_fn reply, void *ctx, long id) {
    if (err == LS_ENOENT) {
        api_reply_err(reply, ctx, id, "not_found", "not found");
    } else if (err == LS_ENOMEDIA) {
        api_reply_err(reply, ctx, id, "nomedia", "no sd card");
    } else if (err == LS_EEXIST) {
        api_reply_err(reply, ctx, id, "exists", "already exists");
    } else if (err == SDJ_ENOTEMPTY) {
        api_reply_err(reply, ctx, id, "not_empty", "directory not empty");
    } else if (err == LS_EINVAL) {
        api_reply_err(reply, ctx, id, "bad_request", "not a file");
    } else if (err == LS_ENOSPC) {
        api_reply_err(reply, ctx, id, "no_space", "sd card is full");
    } else {
        api_reply_err(reply, ctx, id, "io", "sd io");
    }
}

static void sd_fail(api_reply_fn reply, void *ctx, long id) {
    int err = sw.err;
    sw.phase = SW_IDLE;
    sw.step = 0;
    sw.err = 0;
    sw.n = 0;
    sd_fail_err(err, reply, ctx, id);
}

#define SDM_LIST_BUF 1024u

static struct {
    int phase;
    int op;
    uint32_t token;
    uint32_t offset;
    char path[SDJ_PATH_MAX + 1];
    char path2[SDJ_PATH_MAX + 1];
    sdj_t out;
    uint32_t list_len;
    uint8_t list_buf[SDM_LIST_BUF];
} sdm;

/* Copy SDJ_LIST records out of sdj_buf() and immediately release the shared
 * sd_jobs slot via sdj_finish() so an abandoned client never wedges SD I/O. */
static void sdm_harvest(const sdj_t *out) {
    sdm.out = *out;
    sdm.list_len = 0;
    if (sdm.op == SDJ_LIST && out->rc > 0) {
        const uint8_t *raw = sdj_buf();
        uint32_t src_pos = 0;
        uint32_t dst_pos = 0;
        int copied = 0;
        for (int i = 0; i < out->rc && raw && src_pos + SDJ_LIST_HDR <= SDJ_BUF; i++) {
            uint8_t nl = raw[src_pos + 1];
            uint32_t rec_len = (uint32_t)SDJ_LIST_HDR + (uint32_t)nl;
            if (src_pos + rec_len > SDJ_BUF) {
                break;
            }
            if (dst_pos + rec_len > SDM_LIST_BUF) {
                sdm.out.more = true;
                break;
            }
            memcpy(sdm.list_buf + dst_pos, raw + src_pos, rec_len);
            dst_pos += rec_len;
            src_pos += rec_len;
            copied++;
        }
        sdm.out.rc = copied;
        sdm.list_len = dst_pos;
    }
    sdj_finish(sdm.token);
    sdm.phase = SW_READY;
}

static void sdm_poll(void) {
    if (sdm.phase != SW_POST) {
        return;
    }
    sdj_t out;
    enum sdj_state st = sdj_poll(sdm.token, &out);
    if (st == SDJ_POSTED || st == SDJ_FILLING) {
        return;
    }
    if (st == SDJ_DONE) {
        sdm_harvest(&out);
    } else {
        sdm.phase = SW_IDLE;
    }
}

/* Poll or post a single-step SD metadata job (SDJ_LIST/REMOVE/MKDIR/RENAME/STAT).
 * Returns 1 when busy (caller answers busy), 0 when SW_READY (out filled;
 * sdj_finish() was ALREADY called by sdm_harvest(); caller clears sdm.phase = SW_IDLE). */
static int sdm_service(int op, const char *rel, const char *rel2, uint32_t offset, sdj_t *out) {
    bool match = (sdm.op == op &&
                  strcmp(sdm.path, rel ? rel : "") == 0 &&
                  strcmp(sdm.path2, rel2 ? rel2 : "") == 0 &&
                  sdm.offset == offset);
    if (sdm.phase == SW_POST) {
        sdm_poll();
        if (sdm.phase == SW_POST) {
            if (!match) {
                sdj_abandon(sdm.token);
                sdm.phase = SW_IDLE;
            }
            return 1;
        }
    }
    if (sdm.phase == SW_READY) {
        if (match) {
            *out = sdm.out;
            return 0;
        }
        sdm.phase = SW_IDLE;
    }
    if ((op == SDJ_REMOVE || op == SDJ_RENAME || op == SDJ_STAT || op == SDJ_LIST) &&
        sw.inited && sw.file >= 0 && sw.phase != SW_POST && sw.step == 0) {
        sdj_close_async(sw.file);
        sw.file = -1;
        sw.held[0] = '\0';
    }
    sdj_t req;
    memset(&req, 0, sizeof req);
    req.op = op;
    snprintf(req.path, sizeof req.path, "%s", rel ? rel : "");
    if (rel2) {
        snprintf(req.path2, sizeof req.path2, "%s", rel2);
    }
    req.pos = offset;
    if (!sdj_post(&req, &sdm.token)) {
        return 1;
    }
    sdm.phase = SW_POST;
    sdm.op = op;
    sdm.offset = offset;
    snprintf(sdm.path, sizeof sdm.path, "%s", rel ? rel : "");
    snprintf(sdm.path2, sizeof sdm.path2, "%s", rel2 ? rel2 : "");
    return 1;
}

static void op_fs_list_sd(const char *path, const char *rel, long offset, long max_entries,
                          api_reply_fn reply, void *ctx, long id) {
    if (strlen(rel) > SDJ_PATH_MAX || strstr(rel, "..")) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    sdj_t out;
    if (sdm_service(SDJ_LIST, rel, "", (uint32_t)offset, &out)) {
        api_reply_err(reply, ctx, id, "busy", "sd card is busy");
        return;
    }
    if (out.rc < 0) {
        int err = out.rc;
        sdm.phase = SW_IDLE;
        sd_fail_err(err, reply, ctx, id);
        return;
    }
    char *b = api_scratch();
    size_t bcap = api_scratch_size();
    char *entries_buf = b + 1440u;
    char *ent_buf = b + 2880u;
    size_t ent_cap = (bcap > 2880u) ? (bcap - 2880u) : 0u;
    api_json_escape(s_esc1, sizeof s_esc1, path);
    size_t max_reply = FS_LIST_REPLY_MAX;
    size_t hdr_reserve = 100u + strlen(s_esc1);
    size_t budget = (max_reply > hdr_reserve) ? (max_reply - hdr_reserve) : 0u;
    if (budget >= 1430u) { budget = 1430u; }
    entries_buf[0] = '\0';

    fs_list_acc_t acc;
    memset(&acc, 0, sizeof acc);
    acc.dir = path;
    acc.offset = offset;
    acc.max = max_entries;
    acc.total = offset;
    acc.budget = budget;
    acc.buf = entries_buf;
    acc.ent = ent_buf;
    acc.ent_cap = ent_cap;

    const uint8_t *raw = sdm.list_buf;
    uint32_t pos = 0;
    for (int i = 0; i < out.rc && pos + SDJ_LIST_HDR <= sdm.list_len; i++) {
        bool is_dir = raw[pos] != 0;
        uint8_t nl = raw[pos + 1];
        uint32_t sz = (uint32_t)raw[pos + 2] |
                      ((uint32_t)raw[pos + 3] << 8) |
                      ((uint32_t)raw[pos + 4] << 16) |
                      ((uint32_t)raw[pos + 5] << 24);
        pos += SDJ_LIST_HDR;
        if (pos + nl > sdm.list_len) { break; }
        char nm[FS_NAME_MAX + 1];
        uint8_t cpy = nl > FS_NAME_MAX ? FS_NAME_MAX : nl;
        memcpy(nm, raw + pos, cpy);
        nm[cpy] = '\0';
        pos += nl;
        list_acc_add(&acc, nm, is_dir, sz);
    }
    if (out.more) { acc.more = true; }
    sdm.phase = SW_IDLE;

    api_json_escape(s_esc1, sizeof s_esc1, path);
    snprintf(b, 1440u,
             "{\"path\":\"%s\",\"offset\":%ld,\"total\":%ld,\"more\":%s,\"next_offset\":%ld,\"entries\":[%s]}",
             s_esc1, offset, acc.total, acc.more ? "true" : "false", offset + acc.added, entries_buf);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_rm_sd(const char *path, const char *rel, api_reply_fn reply, void *ctx, long id) {
    if (!rel[0] || strlen(rel) > SDJ_PATH_MAX || strstr(rel, "..")) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    sdj_t out;
    if (sdm_service(SDJ_REMOVE, rel, "", 0, &out)) {
        api_reply_err(reply, ctx, id, "busy", "sd card is busy");
        return;
    }
    int err = out.rc;
    sdm.phase = SW_IDLE;
    if (err < 0) {
        sd_fail_err(err, reply, ctx, id);
        return;
    }
    api_json_escape(s_esc1, sizeof s_esc1, path);
    char *b = api_scratch();
    snprintf(b, api_scratch_size(), "{\"path\":\"%s\",\"removed\":true}", s_esc1);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_mkdir_sd(const char *path, const char *rel, api_reply_fn reply, void *ctx, long id) {
    if (!rel[0] || strlen(rel) > SDJ_PATH_MAX || strstr(rel, "..")) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    sdj_t out;
    if (sdm_service(SDJ_MKDIR, rel, "", 0, &out)) {
        api_reply_err(reply, ctx, id, "busy", "sd card is busy");
        return;
    }
    int err = out.rc;
    sdm.phase = SW_IDLE;
    if (err < 0) {
        sd_fail_err(err, reply, ctx, id);
        return;
    }
    api_json_escape(s_esc1, sizeof s_esc1, path);
    char *b = api_scratch();
    snprintf(b, api_scratch_size(), "{\"path\":\"%s\",\"created\":true}", s_esc1);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_rename_sd(const char *from, const char *to, const char *rel_from, const char *rel_to,
                            api_reply_fn reply, void *ctx, long id) {
    if (!rel_from[0] || !rel_to[0] || strlen(rel_from) > SDJ_PATH_MAX || strlen(rel_to) > SDJ_PATH_MAX ||
        strstr(rel_from, "..") || strstr(rel_to, "..")) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    sdj_t out;
    if (sdm_service(SDJ_RENAME, rel_from, rel_to, 0, &out)) {
        api_reply_err(reply, ctx, id, "busy", "sd card is busy");
        return;
    }
    int err = out.rc;
    sdm.phase = SW_IDLE;
    if (err < 0) {
        sd_fail_err(err, reply, ctx, id);
        return;
    }
    api_json_escape(s_esc1, sizeof s_esc1, from);
    api_json_escape(s_esc2, sizeof s_esc2, to);
    char *b = api_scratch();
    snprintf(b, api_scratch_size(), "{\"from\":\"%s\",\"to\":\"%s\",\"renamed\":true}", s_esc1, s_esc2);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_sd(const char *path, const char *rel, uint32_t offset, uint32_t want,
                     int writing, const uint8_t *raw_in, api_reply_fn reply, void *ctx, long id) {
    int eof;
    if (!rel[0] || strlen(rel) > SDJ_PATH_MAX || strstr(rel, "..")) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    if (sd_service(rel, path, offset, want, writing, raw_in)) {
        api_reply_err(reply, ctx, id, "busy", "sd card is busy");
        return;
    }
    if (sw.err) {
        sd_fail(reply, ctx, id);
        return;
    }
    if (writing) {
        if (!reply_wrote(reply, ctx, id, path, sw.offset, (uint32_t)sw.fsize, (unsigned)sw.n)) {
            return;
        }
    } else {
        eof = sw.n < (int)sw.want || (uint64_t)sw.offset + (uint64_t)sw.n >= sw.fsize;
        if (!reply_chunk(reply, ctx, id, path, sw.offset, (uint32_t)sw.fsize,
                         (unsigned)sw.n, eof, sw.raw)) {
            return;
        }
    }
    sw.phase = SW_IDLE;
    sw.step = 0;
}

static void op_fs_stat_one_sd(const char *path, const char *rel, api_reply_fn reply, void *ctx, long id) {
    if (strlen(rel) > SDJ_PATH_MAX || strstr(rel, "..")) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    if (!rel[0]) {
        api_json_escape(s_esc1, sizeof s_esc1, path);
        char *b = api_scratch();
        snprintf(b, api_scratch_size(),
                 "{\"path\":\"%s\",\"exists\":true,\"dir\":true,\"size\":0}", s_esc1);
        api_reply_ok(reply, ctx, id, b);
        return;
    }
    sdj_t out;
    if (sdm_service(SDJ_STAT, rel, "", 0, &out)) {
        api_reply_err(reply, ctx, id, "busy", "sd card is busy");
        return;
    }
    int err = out.rc;
    bool is_dir = out.is_dir;
    uint64_t sz = out.size;
    sdm.phase = SW_IDLE;
    api_json_escape(s_esc1, sizeof s_esc1, path);
    char *b = api_scratch();
    if (err == LS_ENOENT) {
        snprintf(b, api_scratch_size(),
                 "{\"path\":\"%s\",\"exists\":false,\"dir\":false,\"size\":0}", s_esc1);
        api_reply_ok(reply, ctx, id, b);
        return;
    }
    if (err < 0) {
        sd_fail_err(err, reply, ctx, id);
        return;
    }
    snprintf(b, api_scratch_size(),
             "{\"path\":\"%s\",\"exists\":true,\"dir\":%s,\"size\":%llu}",
             s_esc1, is_dir ? "true" : "false", (unsigned long long)(is_dir ? 0ULL : sz));
    api_reply_ok(reply, ctx, id, b);
}

#endif /* CONFIG_SD */

static void op_fs_stat(const char *params, api_reply_fn reply, void *ctx, long id) {
    /* Singular "path" form: used by createWsFsBackend().stat(path) and PC tools. */
    char one_path[FS_PATH_MAX + 1];
    if (api_json_str(params, "path", one_path, sizeof one_path)) {
        norm_path(one_path);
        if (!one_path[0]) {
            api_reply_ok(reply, ctx, id, "{\"path\":\"\",\"exists\":true,\"dir\":true,\"size\":0}");
            return;
        }
        if (is_sd_path(one_path)) {
#if CONFIG_SD
            op_fs_stat_one_sd(one_path, sd_rel(one_path), reply, ctx, id);
#else
            api_reply_err(reply, ctx, id, "nomedia", "no sd card");
#endif
            return;
        }
        if (!fs_valid_path(one_path)) {
            api_reply_err(reply, ctx, id, "bad_request", "bad path");
            return;
        }
        size_t sz = 0;
        bool is_file = fs_stat(one_path, &sz);
        bool is_dir = !is_file && fs_is_dir(one_path);
        bool exists = is_file || is_dir;
        api_json_escape(s_esc1, sizeof s_esc1, one_path);
        char *b = api_scratch();
        snprintf(b, api_scratch_size(),
                 "{\"path\":\"%s\",\"exists\":%s,\"dir\":%s,\"size\":%lu}",
                 s_esc1, exists ? "true" : "false", is_dir ? "true" : "false",
                 (unsigned long)(is_file ? sz : 0u));
        api_reply_ok(reply, ctx, id, b);
        return;
    }
    /* The path table lives in fs_watch. Copying 32 paths onto this stack
     * does not fit: core0's stack is 2 KB. */
    int rc = fs_watch_stat_begin(params);
    if (rc == -1) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"paths\"");
        return;
    }
    if (rc == -3) {
        api_reply_err(reply, ctx, id, "bad_request", "at most 32 paths");
        return;
    }
    if (rc != 0) {
        api_reply_err(reply, ctx, id, "busy", "a stat is already running");
        return;
    }
    if (fs_watch_stat_state() == 1) {
        api_reply_ok(reply, ctx, id, "{\"pending\":true,\"event\":\"fs.stated\"}");
        return;
    }
    char *b = api_scratch();
    if (!fs_watch_stat_json(b, api_scratch_size())) {
        fs_watch_stat_drop();
        api_reply_err(reply, ctx, id, "too_large", "stat");
        return;
    }
    /* The poll emits fs.stated only for a card read. This reply already
     * carries the LittleFS JSON, so drop the ready flag and do not emit. */
    api_reply_ok(reply, ctx, id, b);
    fs_watch_stat_drop();
}

static int take_write(const char *params, uint8_t *raw, unsigned *n, long *offset, int *trunc) {
    long off = 0;
    int dec;
    bool trunc_b = false;
    if (!api_json_int(params, "offset", &off) || off < 0) {
        off = 0;
    }
    *offset = off;
    if (api_json_bool(params, "truncate", &trunc_b)) {
        *trunc = trunc_b ? 1 : 0;
    } else {
        *trunc = off == 0;
    }
    if (!api_json_str(params, "data", s_b64, sizeof s_b64)) {
        if (params && strstr(params, "\"data\"")) {
            return -1;
        }
        s_b64[0] = 0;
    }
    dec = ws_b64_decode(s_b64, strlen(s_b64), raw, WS_FILE_RAW);
    if (dec < 0) {
        return -1;
    }
    *n = (unsigned)dec;
    return 0;
}

static void op_fs_read(const char *params, api_reply_fn reply, void *ctx, long id) {
    char path[FS_PATH_MAX + 1];
    long offset = 0;
    long len = WS_FILE_RAW;
    if (!api_json_str(params, "path", path, sizeof path) || !path[0]) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"path\"");
        return;
    }
    api_json_int(params, "offset", &offset);
    api_json_int(params, "len", &len);
    if (is_sd_path(path)) {
        if (clamp_read(&offset, &len, (long)WS_FILE_RAW) < 0) {
            api_reply_err(reply, ctx, id, "bad_request", "bad offset");
            return;
        }
#if CONFIG_SD
        op_fs_sd(path, sd_rel(path), (uint32_t)offset, (uint32_t)len, 0, NULL, reply, ctx, id);
#else
        api_reply_err(reply, ctx, id, "nomedia", "no sd card");
#endif
        return;
    }
    if (clamp_read(&offset, &len, (long)WS_FILE_READ_MAX) < 0) {
        api_reply_err(reply, ctx, id, "bad_request", "bad offset");
        return;
    }
    op_fs_read_lfs(path, offset, len, reply, ctx, id);
}

static void op_fs_write(const char *params, api_reply_fn reply, void *ctx, long id) {
    char path[FS_PATH_MAX + 1];
    unsigned n = 0;
    long offset = 0;
    int trunc = 0;
    if (!api_json_str(params, "path", path, sizeof path) || !path[0]) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"path\"");
        return;
    }
    if (take_write(params, s_raw, &n, &offset, &trunc) < 0) {
        api_reply_err(reply, ctx, id, "bad_request", "bad data");
        return;
    }
    if (is_sd_path(path)) {
#if CONFIG_SD
        op_fs_sd(path, sd_rel(path), (uint32_t)offset, n, 1, s_raw, reply, ctx, id);
#else
        api_reply_err(reply, ctx, id, "nomedia", "no sd card");
#endif
        return;
    }
    op_fs_write_lfs(path, offset, s_raw, n, trunc, reply, ctx, id);
}

static void op_fs_list(const char *params, api_reply_fn reply, void *ctx, long id) {
    char path[FS_PATH_MAX + 1] = "";
    long offset = 0;
    long max_entries = 64;
    if (params) {
        api_json_str(params, "path", path, sizeof path);
        api_json_int(params, "offset", &offset);
        api_json_int(params, "max", &max_entries);
    }
    norm_path(path);
    if (offset < 0) { offset = 0; }
    if (max_entries <= 0) { max_entries = 64; }
    if (max_entries > 256) { max_entries = 256; }

    if (is_sd_path(path)) {
#if CONFIG_SD
        op_fs_list_sd(path, sd_rel(path), offset, max_entries, reply, ctx, id);
#else
        api_reply_err(reply, ctx, id, "nomedia", "no sd card");
#endif
        return;
    }

    if (path[0]) {
        if (!fs_valid_path(path)) {
            api_reply_err(reply, ctx, id, "bad_request", "bad path");
            return;
        }
        if (!fs_is_dir(path)) {
            api_reply_err(reply, ctx, id, "not_found", "not found");
            return;
        }
    }

    char *b = api_scratch();
    size_t bcap = api_scratch_size();
    char *entries_buf = b + 1440u;
    char *ent_buf = b + 2880u;
    size_t ent_cap = (bcap > 2880u) ? (bcap - 2880u) : 0u;
    api_json_escape(s_esc1, sizeof s_esc1, path);
    size_t max_reply = FS_LIST_REPLY_MAX;
    size_t hdr_reserve = 100u + strlen(s_esc1);
    size_t budget = (max_reply > hdr_reserve) ? (max_reply - hdr_reserve) : 0u;
    if (budget >= 1430u) { budget = 1430u; }
    entries_buf[0] = '\0';

    fs_list_acc_t acc;
    memset(&acc, 0, sizeof acc);
    acc.dir = path;
    acc.offset = offset;
    acc.max = max_entries;
    acc.budget = budget;
    acc.buf = entries_buf;
    acc.ent = ent_buf;
    acc.ent_cap = ent_cap;

    if (fs_walk(path, lfs_list_cb, &acc) < 0) {
        api_reply_err(reply, ctx, id, "not_found", "not found");
        return;
    }

    api_json_escape(s_esc1, sizeof s_esc1, path);
    snprintf(b, 1440u,
             "{\"path\":\"%s\",\"offset\":%ld,\"total\":%ld,\"more\":%s,\"next_offset\":%ld,\"entries\":[%s]}",
             s_esc1, offset, acc.total, acc.more ? "true" : "false", offset + acc.added, entries_buf);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_rm(const char *params, api_reply_fn reply, void *ctx, long id) {
    char path[FS_PATH_MAX + 1];
    if (!api_json_str(params, "path", path, sizeof path)) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"path\"");
        return;
    }
    norm_path(path);
    if (!path[0]) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"path\"");
        return;
    }
    if (is_sd_path(path)) {
#if CONFIG_SD
        op_fs_rm_sd(path, sd_rel(path), reply, ctx, id);
#else
        api_reply_err(reply, ctx, id, "nomedia", "no sd card");
#endif
        return;
    }
    if (!fs_valid_path(path)) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    if (!fs_stat(path, NULL) && !fs_is_dir(path)) {
        api_reply_err(reply, ctx, id, "not_found", "not found");
        return;
    }
    int rc = fs_delete(path);
    if (rc == FS_ERR_BUSY) {
        api_reply_err(reply, ctx, id, "busy", "file is open");
        return;
    }
    if (rc == FS_ERR_NOTEMPTY) {
        api_reply_err(reply, ctx, id, "not_empty", "directory not empty");
        return;
    }
    if (rc < 0) {
        api_reply_err(reply, ctx, id, "io", "remove failed");
        return;
    }
    api_json_escape(s_esc1, sizeof s_esc1, path);
    char *b = api_scratch();
    snprintf(b, api_scratch_size(), "{\"path\":\"%s\",\"removed\":true}", s_esc1);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_mkdir(const char *params, api_reply_fn reply, void *ctx, long id) {
    char path[FS_PATH_MAX + 1];
    if (!api_json_str(params, "path", path, sizeof path)) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"path\"");
        return;
    }
    norm_path(path);
    if (!path[0]) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"path\"");
        return;
    }
    if (is_sd_path(path)) {
#if CONFIG_SD
        op_fs_mkdir_sd(path, sd_rel(path), reply, ctx, id);
#else
        api_reply_err(reply, ctx, id, "nomedia", "no sd card");
#endif
        return;
    }
    if (!fs_valid_path(path)) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    if (fs_stat(path, NULL)) {
        api_reply_err(reply, ctx, id, "exists", "file exists at path");
        return;
    }
    if (fs_mkdir(path) < 0) {
        api_reply_err(reply, ctx, id, "io", "mkdir failed");
        return;
    }
    api_json_escape(s_esc1, sizeof s_esc1, path);
    char *b = api_scratch();
    snprintf(b, api_scratch_size(), "{\"path\":\"%s\",\"created\":true}", s_esc1);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_rename(const char *params, api_reply_fn reply, void *ctx, long id) {
    char from[FS_PATH_MAX + 1];
    char to[FS_PATH_MAX + 1];
    if (!api_json_str(params, "from", from, sizeof from) ||
        !api_json_str(params, "to", to, sizeof to)) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"from\" and \"to\"");
        return;
    }
    norm_path(from);
    norm_path(to);
    if (!from[0] || !to[0]) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"from\" and \"to\"");
        return;
    }
    bool from_sd = is_sd_path(from) != 0;
    bool to_sd = is_sd_path(to) != 0;
    if (from_sd != to_sd) {
        api_reply_err(reply, ctx, id, "bad_request", "cannot rename across filesystems");
        return;
    }
    if (from_sd) {
#if CONFIG_SD
        op_fs_rename_sd(from, to, sd_rel(from), sd_rel(to), reply, ctx, id);
#else
        api_reply_err(reply, ctx, id, "nomedia", "no sd card");
#endif
        return;
    }
    if (!fs_valid_path(from) || !fs_valid_path(to)) {
        api_reply_err(reply, ctx, id, "bad_request", "bad path");
        return;
    }
    if (!fs_stat(from, NULL) && !fs_is_dir(from)) {
        api_reply_err(reply, ctx, id, "not_found", "not found");
        return;
    }
    int rc = fs_rename(from, to);
    if (rc == 1) {
        api_reply_err(reply, ctx, id, "exists", "destination exists");
        return;
    }
    if (rc == FS_ERR_BUSY) {
        api_reply_err(reply, ctx, id, "busy", "file is open");
        return;
    }
    if (rc < 0) {
        api_reply_err(reply, ctx, id, "io", "rename failed");
        return;
    }
    api_json_escape(s_esc1, sizeof s_esc1, from);
    api_json_escape(s_esc2, sizeof s_esc2, to);
    char *b = api_scratch();
    snprintf(b, api_scratch_size(), "{\"from\":\"%s\",\"to\":\"%s\",\"renamed\":true}", s_esc1, s_esc2);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_info(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    uint32_t used = 0, total = 0;
    char *b = api_scratch();
    if (!fs_usage(&used, &total)) {
        snprintf(b, api_scratch_size(), "{\"mounted\":false,\"size\":0,\"used\":0,\"free\":0,\"block_size\":4096}");
        api_reply_ok(reply, ctx, id, b);
        return;
    }
    uint32_t free_b = total >= used ? total - used : 0;
    snprintf(b, api_scratch_size(),
             "{\"mounted\":true,\"size\":%lu,\"used\":%lu,\"free\":%lu,\"block_size\":4096,"
             "\"blocks\":%lu,\"used_blocks\":%lu}",
             (unsigned long)total, (unsigned long)used, (unsigned long)free_b,
             (unsigned long)(total / 4096u), (unsigned long)(used / 4096u));
    api_reply_ok(reply, ctx, id, b);
}

void fs_ops_poll(void) {
#if CONFIG_SD
    sw_poll();
    sdm_poll();
#endif
}

/* --- streaming JSON-RPC tar extraction (fs.untar.*) ----------------------- */

static fs_untar_t s_op_untar;
static bool       s_op_untar_active;
static bool       s_op_untar_allow_cfg;
static bool       s_op_untar_file_open;
static int        s_op_untar_fs_err;
static char       s_op_untar_cur_path[FS_PATH_MAX + 1];

static bool op_untar_is_prefix(const char *path, const char *dir) {
    size_t n = strlen(dir);
    return strcmp(path, dir) == 0 || (strncmp(path, dir, n) == 0 && path[n] == '/');
}

static int op_untar_begin_cb(void *ctx, const char *path, uint32_t size) {
    (void)ctx;
    bool is_cfg = op_untar_is_prefix(path, "cfg");
    bool is_staged = op_untar_is_prefix(path, "staged");
    if (!fs_valid_path(path) || is_staged || (is_cfg && !s_op_untar_allow_cfg)) {
        fs_untar_set_err(&s_op_untar, "forbidden path");
        return -1;
    }
    if (size > FS_FILE_MAX) {
        fs_untar_set_err(&s_op_untar, "file too large");
        return -1;
    }
    if (fs_stat(path, NULL)) {
        uint32_t used = 0, total = 0;
        if (fs_usage(&used, &total)) {
            uint32_t free_b = total > used ? (total - used) : 0u;
            if (free_b < size + 16384u) {
                (void)fs_delete(path);
            }
        }
    }
    int werr = fs_begin_write(path);
    if (werr < 0 && fs_stat(path, NULL)) {
        (void)fs_delete(path);
        werr = fs_begin_write(path);
    }
    if (werr < 0) {
        s_op_untar_fs_err = werr;
        fs_untar_set_err(&s_op_untar, werr == FS_ERR_NOSPC ? "no space" : "fs open failed");
        return werr;
    }
    s_op_untar_file_open = true;
    snprintf(s_op_untar_cur_path, sizeof s_op_untar_cur_path, "%s", path);
    return 0;
}

static int op_untar_write_cb(void *ctx, const uint8_t *data, size_t len) {
    (void)ctx;
    int w = fs_write(data, len);
    if (w < 0) {
        s_op_untar_fs_err = w;
        fs_untar_set_err(&s_op_untar, w == FS_ERR_NOSPC ? "no space" : "write failed");
        return w;
    }
    return 0;
}

static int op_untar_end_cb(void *ctx, const char *path, bool ok) {
    (void)ctx;
    (void)path;
    if (!ok) {
        if (s_op_untar_file_open) {
            fs_abort_write();
            s_op_untar_file_open = false;
        }
        if (s_op_untar_cur_path[0]) {
            (void)fs_delete(s_op_untar_cur_path);
            s_op_untar_cur_path[0] = 0;
        }
        return 0;
    }
    int err = fs_end_write();
    s_op_untar_file_open = false;
    if (err < 0) {
        s_op_untar_fs_err = err;
        if (s_op_untar_cur_path[0]) {
            (void)fs_delete(s_op_untar_cur_path);
            s_op_untar_cur_path[0] = 0;
        }
        fs_untar_set_err(&s_op_untar, err == FS_ERR_NOSPC ? "no space" : "close failed");
        return err;
    }
    s_op_untar_cur_path[0] = 0;
    fs_watch_poll();
    return 0;
}

static void op_untar_reset(void) {
    if (s_op_untar_active) {
        fs_untar_abort(&s_op_untar);
        s_op_untar_active = false;
    }
    s_op_untar_allow_cfg = false;
    s_op_untar_file_open = false;
    s_op_untar_fs_err = 0;
    s_op_untar_cur_path[0] = 0;
}

static const char *op_untar_err_code(int fserr) {
    if (fserr == FS_ERR_NOSPC) { return "no_space"; }
    if (fserr == FS_ERR_BUSY) { return "busy"; }
    if (fserr < 0) { return "io"; }
    return "bad_request";
}

static void op_fs_untar_begin(const char *params, api_reply_fn reply, void *ctx, long id) {
    bool force = false;
    bool allow_cfg = false;
    if (params) {
        api_json_bool(params, "force", &force);
        api_json_bool(params, "allow_cfg", &allow_cfg);
    }
    if (s_op_untar_active) {
        if (!force) {
            api_reply_err(reply, ctx, id, "busy", "untar session already active");
            return;
        }
        op_untar_reset();
    }
    s_op_untar_allow_cfg = allow_cfg;
    s_op_untar_file_open = false;
    s_op_untar_fs_err = 0;
    s_op_untar_cur_path[0] = 0;
    fs_untar_init(&s_op_untar, op_untar_begin_cb, op_untar_write_cb, op_untar_end_cb, NULL);
    s_op_untar_active = true;
    char *b = api_scratch();
    snprintf(b, api_scratch_size(), "{\"max_chunk\":%u,\"allow_cfg\":%s}",
             (unsigned)WS_FILE_RAW, allow_cfg ? "true" : "false");
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_untar_chunk(const char *params, api_reply_fn reply, void *ctx, long id) {
    if (!s_op_untar_active) {
        api_reply_err(reply, ctx, id, "bad_request", "no active untar session");
        return;
    }
    if (!http_ws_bulk_ok(ctx, 160u)) {
        api_reply_err(reply, ctx, id, "busy", "telemetry has the link");
        return;
    }
    if (!params || !api_json_str(params, "data", s_b64, sizeof s_b64)) {
        api_reply_err(reply, ctx, id, "bad_request", "need \"data\"");
        return;
    }
    int dec = ws_b64_decode(s_b64, strlen(s_b64), s_raw, sizeof s_raw);
    if (dec < 0) {
        api_reply_err(reply, ctx, id, "bad_request", "bad base64 data");
        return;
    }
    if (dec > 0 && fs_untar_feed(&s_op_untar, s_raw, (size_t)dec) < 0) {
        int fserr = s_op_untar_fs_err;
        char emsg[64];
        snprintf(emsg, sizeof emsg, "%s", s_op_untar.err[0] ? s_op_untar.err : "tar error");
        op_untar_reset();
        api_reply_err(reply, ctx, id, op_untar_err_code(fserr), emsg);
        return;
    }
    char *b = api_scratch();
    snprintf(b, api_scratch_size(), "{\"fed\":%d,\"files\":%lu,\"bytes\":%lu}",
             dec, (unsigned long)s_op_untar.files_written, (unsigned long)s_op_untar.bytes_written);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_untar_end(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    if (!s_op_untar_active) {
        api_reply_err(reply, ctx, id, "bad_request", "no active untar session");
        return;
    }
    int rc = fs_untar_finish(&s_op_untar);
    uint32_t files = s_op_untar.files_written;
    uint32_t bytes = s_op_untar.bytes_written;
    int fserr = s_op_untar_fs_err;
    char emsg[64];
    snprintf(emsg, sizeof emsg, "%s", s_op_untar.err[0] ? s_op_untar.err : "truncated tar");
    s_op_untar_active = false;
    s_op_untar_allow_cfg = false;
    s_op_untar_file_open = false;
    s_op_untar_fs_err = 0;
    s_op_untar_cur_path[0] = 0;
    if (rc < 0) {
        api_reply_err(reply, ctx, id, op_untar_err_code(fserr), emsg);
        return;
    }
    char *b = api_scratch();
    snprintf(b, api_scratch_size(), "{\"done\":true,\"files\":%lu,\"bytes\":%lu}",
             (unsigned long)files, (unsigned long)bytes);
    api_reply_ok(reply, ctx, id, b);
}

static void op_fs_untar_abort(const char *params, api_reply_fn reply, void *ctx, long id) {
    (void)params;
    op_untar_reset();
    api_reply_ok(reply, ctx, id, "{\"aborted\":true}");
}

static bool fs_ops_init(void) {
    fs_on_watch(fs_watch_on_lfs);
    return true;
}

static const op_def_t fs_ops[] = {
    { "fs.info", op_fs_info },
    { "fs.stat", op_fs_stat },
    { "fs.list", op_fs_list },
    { "fs.read", op_fs_read },
    { "fs.write", op_fs_write },
    { "fs.rm", op_fs_rm },
    { "fs.mkdir", op_fs_mkdir },
    { "fs.rename", op_fs_rename },
    { "fs.untar.begin", op_fs_untar_begin },
    { "fs.untar.chunk", op_fs_untar_chunk },
    { "fs.untar.end", op_fs_untar_end },
    { "fs.untar.abort", op_fs_untar_abort },
    { NULL, NULL }
};

static const char *const fs_topics[] = { "fs.changed", "fs.stated", NULL };

const op_module_t op_module_fs = {
    .ns = "fs", .ops = fs_ops, .topics = fs_topics, .init = fs_ops_init
};

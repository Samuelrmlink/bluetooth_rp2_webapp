/* Host unit test for fs.untar.begin / fs.untar.chunk / fs.untar.end / fs.untar.abort
 * in src/fs/fs_ops.c backed by src/fs/fs_untar.c and an in-memory fake LittleFS. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "api/ops.h"
#include "fs/fs.h"
#include "fs/fs_untar.h"
#include "fs/fs_watch.h"
#include "net/http.h"
#include "net/ws_link.h"

extern const op_module_t op_module_fs;

static int checks, failed;
#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { \
        failed++; \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
    } \
} while (0)

/* ---- In-memory fake LittleFS --------------------------------------------- */

#define MAX_FILES 16
#define MAX_FILE_SZ 4096

typedef struct {
    bool used;
    char path[FS_PATH_MAX + 1];
    uint8_t data[MAX_FILE_SZ];
    size_t size;
} mem_file_t;

static mem_file_t mfs[MAX_FILES];
static bool wr_open;
static char wr_path[FS_PATH_MAX + 1];
static uint8_t wr_buf[MAX_FILE_SZ];
static size_t wr_len;
static bool fake_bulk_ok = true;
static bool fake_force_nospc = false;
static uint32_t fake_fs_total = 65536;
static uint32_t fake_fs_used = 4096;

static void mfs_reset(void) {
    memset(mfs, 0, sizeof mfs);
    wr_open = false;
    wr_path[0] = 0;
    wr_len = 0;
    fake_bulk_ok = true;
    fake_force_nospc = false;
    fake_fs_total = 65536;
    fake_fs_used = 4096;
}

static mem_file_t *mfs_find(const char *path) {
    for (int i = 0; i < MAX_FILES; i++) {
        if (mfs[i].used && strcmp(mfs[i].path, path) == 0) {
            return &mfs[i];
        }
    }
    return NULL;
}

bool fs_valid_path(const char *path) {
    if (!path || !path[0] || strlen(path) >= FS_PATH_MAX) { return false; }
    if (path[0] == '/' || strstr(path, "..") || strchr(path, '\\')) { return false; }
    return true;
}

bool fs_is_dir(const char *path) { (void)path; return false; }
bool fs_stat(const char *name, size_t *size) {
    mem_file_t *f = mfs_find(name);
    if (!f) { return false; }
    if (size) { *size = f->size; }
    return true;
}
bool fs_usage(uint32_t *used, uint32_t *total) {
    if (used) { *used = fake_fs_used; }
    if (total) { *total = fake_fs_total; }
    return true;
}
int fs_delete(const char *name) {
    mem_file_t *f = mfs_find(name);
    if (!f) { return -2; }
    memset(f, 0, sizeof *f);
    return 0;
}
int fs_begin_write(const char *name) {
    if (wr_open) { return FS_ERR_BUSY; }
    if (fake_force_nospc) { return FS_ERR_NOSPC; }
    wr_open = true;
    snprintf(wr_path, sizeof wr_path, "%s", name);
    wr_len = 0;
    return 0;
}
int fs_write(const uint8_t *data, size_t len) {
    if (!wr_open) { return -1; }
    if (fake_force_nospc || wr_len + len > MAX_FILE_SZ) { return FS_ERR_NOSPC; }
    memcpy(wr_buf + wr_len, data, len);
    wr_len += len;
    return (int)len;
}
int fs_end_write(void) {
    if (!wr_open) { return -1; }
    wr_open = false;
    mem_file_t *f = mfs_find(wr_path);
    if (!f) {
        for (int i = 0; i < MAX_FILES; i++) {
            if (!mfs[i].used) { f = &mfs[i]; break; }
        }
    }
    if (!f) { return FS_ERR_NOSPC; }
    f->used = true;
    snprintf(f->path, sizeof f->path, "%s", wr_path);
    memcpy(f->data, wr_buf, wr_len);
    f->size = wr_len;
    wr_path[0] = 0;
    wr_len = 0;
    return 0;
}
void fs_abort_write(void) {
    wr_open = false;
    wr_path[0] = 0;
    wr_len = 0;
}

/* Unused fs_ops.c link stubs */
int fs_walk(const char *dir, fs_walk_fn cb, void *ctx) { (void)dir; (void)cb; (void)ctx; return 0; }
int fs_mkdir(const char *path) { (void)path; return 0; }
int fs_rename(const char *from, const char *to) { (void)from; (void)to; return 0; }
void fs_on_watch(fs_watch_fn fn) { (void)fn; }
void fs_watch_on_lfs(const char *name, const char *op) { (void)name; (void)op; }
void fs_watch_poll(void) {}
int fs_watch_stat_begin(const char *params) { (void)params; return -1; }
int fs_watch_stat_state(void) { return 0; }
bool fs_watch_stat_json(char *buf, size_t cap) { (void)buf; (void)cap; return false; }
void fs_watch_stat_drop(void) {}
size_t fs_file_mem(void) { return 64; }
int fs_fopen(const char *name, int mode, void *mem) { (void)name; (void)mode; (void)mem; return -1; }
int fs_fwrite(int h, const void *buf, size_t n) { (void)h; (void)buf; (void)n; return -1; }
int fs_fseek(int h, uint32_t pos) { (void)h; (void)pos; return -1; }
int32_t fs_fsize(int h) { (void)h; return 0; }
int fs_fclose(int h) { (void)h; return 0; }
int fs_begin_read(const char *name, size_t *size) { (void)name; (void)size; return -1; }
int fs_read(int h, uint8_t *buf, size_t cap) { (void)h; (void)buf; (void)cap; return -1; }
int fs_read_seek(int h, size_t pos) { (void)h; (void)pos; return -1; }
void fs_end_read(int h) { (void)h; }
bool http_ws_bulk_ok(void *ctx, uint16_t frame_len) { (void)ctx; (void)frame_len; return fake_bulk_ok; }

/* ---- Minimal API layer stubs --------------------------------------------- */

static char s_scratch[8192];
static char s_last_reply[8192];
static bool s_last_ok;
static char s_last_err_code[64];
static char s_last_err_msg[128];

char *api_scratch(void) { return s_scratch; }
size_t api_scratch_size(void) { return sizeof s_scratch; }

static void capture_reply(const char *line, void *ctx) {
    (void)ctx;
    snprintf(s_last_reply, sizeof s_last_reply, "%s", line ? line : "");
}

void api_reply_ok(api_reply_fn reply, void *ctx, long id, const char *result_json) {
    s_last_ok = true;
    s_last_err_code[0] = 0;
    s_last_err_msg[0] = 0;
    char line[4096];
    snprintf(line, sizeof line, "{\"id\":%ld,\"ok\":true,\"result\":%s}", id, result_json);
    reply(line, ctx);
}

void api_reply_err(api_reply_fn reply, void *ctx, long id, const char *code, const char *msg) {
    s_last_ok = false;
    snprintf(s_last_err_code, sizeof s_last_err_code, "%s", code ? code : "");
    snprintf(s_last_err_msg, sizeof s_last_err_msg, "%s", msg ? msg : "");
    char line[512];
    snprintf(line, sizeof line, "{\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"%s\",\"message\":\"%s\"}}",
             id, s_last_err_code, s_last_err_msg);
    reply(line, ctx);
}

static const char *find_key(const char *json, const char *key) {
    if (!json || !key) { return NULL; }
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) { return NULL; }
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') { p++; }
    if (*p != ':') { return NULL; }
    p++;
    while (*p == ' ' || *p == '\t') { p++; }
    return p;
}

bool api_json_str(const char *json, const char *key, char *out, size_t cap) {
    const char *p = find_key(json, key);
    if (!p || *p != '"') { return false; }
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) {
        if (*p == '\\' && p[1]) { p++; }
        out[n++] = *p++;
    }
    if (*p != '"') { return false; }
    out[n] = '\0';
    return true;
}

bool api_json_int(const char *json, const char *key, long *out) {
    const char *p = find_key(json, key);
    if (!p) { return false; }
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) { return false; }
    *out = v;
    return true;
}

bool api_json_bool(const char *json, const char *key, bool *out) {
    const char *p = find_key(json, key);
    if (!p) { return false; }
    if (strncmp(p, "true", 4) == 0) { *out = true; return true; }
    if (strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

static op_fn lookup_op(const char *name) {
    for (int i = 0; op_module_fs.ops[i].name; i++) {
        if (strcmp(op_module_fs.ops[i].name, name) == 0) {
            return op_module_fs.ops[i].fn;
        }
    }
    return NULL;
}

static void call_op(const char *name, const char *params) {
    op_fn fn = lookup_op(name);
    CHECK(fn != NULL, name);
    if (fn) {
        fn(params, capture_reply, NULL, 1);
    }
}

/* ---- Minimal POSIX ustar builder ----------------------------------------- */

typedef struct {
    const char *path;
    const char *content;
} tar_item_t;

static void write_octal(uint8_t *dst, size_t width, uint32_t val) {
    dst[width - 1] = 0;
    for (size_t i = width - 1; i-- > 0;) {
        dst[i] = (uint8_t)('0' + (val & 7u));
        val >>= 3;
    }
}

static size_t build_tar(const tar_item_t *items, size_t nitems, uint8_t *out, size_t cap) {
    size_t pos = 0;
    for (size_t i = 0; i < nitems; i++) {
        size_t len = strlen(items[i].content);
        size_t pad = (512u - (len % 512u)) % 512u;
        if (pos + 512u + len + pad + 1024u > cap) { return 0; }
        uint8_t *h = out + pos;
        memset(h, 0, 512u);
        snprintf((char *)h, 100, "%s", items[i].path);
        write_octal(h + 100, 8, 0644);
        write_octal(h + 108, 8, 0);
        write_octal(h + 116, 8, 0);
        write_octal(h + 124, 12, (uint32_t)len);
        write_octal(h + 136, 12, 0);
        memset(h + 148, ' ', 8);
        h[156] = '0';
        memcpy(h + 257, "ustar\0", 6);
        h[263] = '0'; h[264] = '0';
        uint32_t sum = 0;
        for (size_t k = 0; k < 512u; k++) { sum += h[k]; }
        write_octal(h + 148, 7, sum);
        h[155] = ' ';
        pos += 512u;
        memcpy(out + pos, items[i].content, len);
        pos += len;
        if (pad) {
            memset(out + pos, 0, pad);
            pos += pad;
        }
    }
    memset(out + pos, 0, 1024u);
    pos += 1024u;
    return pos;
}

static void stream_tar_chunks(const uint8_t *tar, size_t tar_len, size_t chunk_sz) {
    char b64[1024];
    char params[1200];
    for (size_t off = 0; off < tar_len; off += chunk_sz) {
        size_t n = tar_len - off < chunk_sz ? tar_len - off : chunk_sz;
        size_t blen = ws_b64_encode(tar + off, n, b64, sizeof b64);
        CHECK(blen > 0, "base64 encode chunk");
        snprintf(params, sizeof params, "{\"data\":\"%s\"}", b64);
        call_op("fs.untar.chunk", params);
        if (!s_last_ok) { return; }
    }
}

/* ---- Tests --------------------------------------------------------------- */

static void test_basic_multifile_stream(void) {
    mfs_reset();
    tar_item_t items[] = {
        { "index.html", "<html>BTGW</html>" },
        { "js/app.js", "console.log('btgw');" },
        { "empty.txt", "" },
    };
    uint8_t tar[8192];
    size_t tlen = build_tar(items, 3, tar, sizeof tar);
    CHECK(tlen > 0, "built 3-file tar");

    call_op("fs.untar.begin", "{}");
    CHECK(s_last_ok, "fs.untar.begin succeeds");
    CHECK(strstr(s_last_reply, "\"max_chunk\":480") != NULL, "reports WS_FILE_RAW max_chunk");

    /* Stream in weird non-aligned 137-byte chunks to stress header/data boundary crossing */
    stream_tar_chunks(tar, tlen, 137);
    CHECK(s_last_ok, "all chunks accepted");

    call_op("fs.untar.end", "{}");
    CHECK(s_last_ok, "fs.untar.end succeeds");
    CHECK(strstr(s_last_reply, "\"files\":3") != NULL, "3 files reported");

    mem_file_t *f1 = mfs_find("index.html");
    mem_file_t *f2 = mfs_find("js/app.js");
    mem_file_t *f3 = mfs_find("empty.txt");
    CHECK(f1 && f1->size == 17 && memcmp(f1->data, "<html>BTGW</html>", 17) == 0, "index.html exact");
    CHECK(f2 && f2->size == 20 && memcmp(f2->data, "console.log('btgw');", 20) == 0, "js/app.js exact");
    CHECK(f3 && f3->size == 0, "empty.txt zero-byte file created");
}

static void test_cfg_policy_and_staged_blocked(void) {
    mfs_reset();
    tar_item_t cfg_items[] = {
        { "cfg/hostname.json", "{\"name\":\"lab-node\"}" },
        { "cfg/wifi.json", "{\"mode\":\"auto\",\"nets\":[]}" },
    };
    uint8_t tar[8192];
    size_t tlen = build_tar(cfg_items, 2, tar, sizeof tar);

    /* Default allow_cfg=false MUST reject cfg/ */
    call_op("fs.untar.begin", "{}");
    CHECK(s_last_ok, "begin with default allow_cfg=false");
    stream_tar_chunks(tar, tlen, 300);
    CHECK(!s_last_ok && strcmp(s_last_err_msg, "forbidden path") == 0, "cfg/ blocked by default");
    CHECK(mfs_find("cfg/hostname.json") == NULL, "blocked cfg file not written");

    /* Explicit allow_cfg=true MUST allow cfg/ */
    call_op("fs.untar.begin", "{\"allow_cfg\":true}");
    CHECK(s_last_ok, "begin with allow_cfg=true");
    stream_tar_chunks(tar, tlen, 300);
    CHECK(s_last_ok, "cfg tar chunks accepted with allow_cfg=true");
    call_op("fs.untar.end", "{}");
    CHECK(s_last_ok, "cfg tar end succeeds");
    mem_file_t *hn = mfs_find("cfg/hostname.json");
    CHECK(hn && memcmp(hn->data, "{\"name\":\"lab-node\"}", hn->size) == 0, "cfg/hostname.json written");

    /* staged/ MUST remain blocked even with allow_cfg=true */
    tar_item_t bad_items[] = { { "staged/fw.bin", "evil" } };
    tlen = build_tar(bad_items, 1, tar, sizeof tar);
    call_op("fs.untar.begin", "{\"allow_cfg\":true}");
    stream_tar_chunks(tar, tlen, 300);
    CHECK(!s_last_ok && strcmp(s_last_err_msg, "forbidden path") == 0, "staged/ always blocked");
}

static void test_busy_retry_and_abort_recovery(void) {
    mfs_reset();
    tar_item_t items[] = { { "a.txt", "hello world 1234567890" } };
    uint8_t tar[4096];
    size_t tlen = build_tar(items, 1, tar, sizeof tar);

    call_op("fs.untar.begin", "{}");
    CHECK(s_last_ok, "begin ok");

    /* Second begin without force fails with busy */
    call_op("fs.untar.begin", "{}");
    CHECK(!s_last_ok && strcmp(s_last_err_code, "busy") == 0, "duplicate begin rejected as busy");

    /* Simulate telemetry busy on first chunk, then retry the same chunk */
    char b64[1024], params[1200];
    size_t first_n = 256;
    ws_b64_encode(tar, first_n, b64, sizeof b64);
    snprintf(params, sizeof params, "{\"data\":\"%s\"}", b64);

    fake_bulk_ok = false;
    call_op("fs.untar.chunk", params);
    CHECK(!s_last_ok && strcmp(s_last_err_code, "busy") == 0, "chunk returns busy without consuming bytes");

    fake_bulk_ok = true;
    call_op("fs.untar.chunk", params);
    CHECK(s_last_ok, "retrying same chunk after busy succeeds");

    stream_tar_chunks(tar + first_n, tlen - first_n, 480);
    CHECK(s_last_ok, "remaining chunks succeed cleanly");
    call_op("fs.untar.end", "{}");
    CHECK(s_last_ok, "end succeeds after busy retry");
    mem_file_t *f = mfs_find("a.txt");
    CHECK(f && f->size == 22 && memcmp(f->data, "hello world 1234567890", 22) == 0, "no duplicate bytes after busy retry");

    /* Mid-file abort & force recovery */
    call_op("fs.untar.begin", "{}");
    stream_tar_chunks(tar, 520, 260); /* header + 8 bytes of file data */
    CHECK(s_last_ok && wr_open, "file is open mid-stream");
    call_op("fs.untar.begin", "{\"force\":true}");
    CHECK(s_last_ok && !wr_open, "force:true aborts previous open write cleanly");
    call_op("fs.untar.end", "{}");
    CHECK(!s_last_ok, "empty truncated session fails on end");

    /* Explicit abort is idempotent */
    call_op("fs.untar.abort", "{}");
    CHECK(s_last_ok, "idempotent abort succeeds");
}

int main(void) {
    test_basic_multifile_stream();
    test_cfg_policy_and_staged_blocked();
    test_busy_retry_and_abort_recovery();
    printf("%d checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}

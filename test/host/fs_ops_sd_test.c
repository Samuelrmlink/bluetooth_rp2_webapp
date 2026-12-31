/* Host regression test for src/fs/fs_ops.c SD-card job lifecycle (fs_ops_poll).
 *
 * Verifies that:
 *  1. An abandoned WS fs.read on sd/... (client disconnects after first busy)
 *     is drained by fs_ops_poll() so the single global sd_jobs slot returns to
 *     SDJ_IDLE and never deadlocks subsequent fs.list / sdj_post callers.
 *  2. An abandoned WS fs.list on sd/... is harvested into sdm.list_buf and
 *     immediately calls sdj_finish(), freeing sd_jobs even if the client never
 *     polls again.
 *  3. Paginated SD fs.list (> SDM_LIST_BUF packed bytes) sets more=true and
 *     advances next_offset cleanly across pages with zero lost/duplicated items.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "api/ops.h"
#include "fs/fs.h"
#include "fs/fs_watch.h"
#include "net/ws_link.h"
#include "sd/sd_jobs.h"
#include "sd/sd_store.h"

static int g_checks = 0;
static int g_failed = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%d]: %s\n", __LINE__, (msg)); \
        g_failed++; \
    } \
} while (0)

/* ---- Minimal mocks for api/fs/ws_link/fs_watch ---- */
static char g_scratch[8192];
char *api_scratch(void) { return g_scratch; }
size_t api_scratch_size(void) { return sizeof g_scratch; }

size_t api_json_escape(char *dst, size_t cap, const char *src) {
    if (!cap) return 0;
    size_t n = 0;
    for (; src && *src && n + 1 < cap; src++) {
        if (*src == '"' || *src == '\\') {
            if (n + 2 >= cap) break;
            dst[n++] = '\\';
        }
        dst[n++] = *src;
    }
    dst[n] = '\0';
    return n;
}

bool api_json_str(const char *json, const char *key, char *out, size_t cap) {
    if (!json || !key || !out || !cap) return false;
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) out[n++] = *p++;
    out[n] = '\0';
    return true;
}

bool api_json_int(const char *json, const char *key, long *out) {
    if (!json || !key || !out) return false;
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    *out = strtol(p, NULL, 10);
    return true;
}

bool api_json_bool(const char *json, const char *key, bool *out) {
    if (!json || !key || !out) return false;
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) return false;
    p += strlen(pat);
    if (strncmp(p, "true", 4) == 0) { *out = true; return true; }
    if (strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

static char g_last_reply[4096];
static bool g_last_ok = false;
static char g_last_err_code[64];

void api_reply_ok(api_reply_fn reply, void *ctx, long id, const char *result_json) {
    (void)reply; (void)ctx; (void)id;
    g_last_ok = true;
    g_last_err_code[0] = '\0';
    snprintf(g_last_reply, sizeof g_last_reply, "%s", result_json ? result_json : "{}");
}

void api_reply_err(api_reply_fn reply, void *ctx, long id, const char *code, const char *msg) {
    (void)reply; (void)ctx; (void)id; (void)msg;
    g_last_ok = false;
    snprintf(g_last_err_code, sizeof g_last_err_code, "%s", code ? code : "");
    snprintf(g_last_reply, sizeof g_last_reply, "{\"error\":\"%s\"}", code ? code : "");
}

size_t ws_b64_encode(const uint8_t *src, size_t n, char *dst, size_t cap) {
    (void)src;
    size_t w = n < cap - 1 ? n : cap - 1;
    memset(dst, 'A', w);
    dst[w] = '\0';
    return w;
}
int ws_b64_decode(const char *src, size_t n, uint8_t *dst, size_t cap) {
    (void)src; (void)dst; (void)cap; (void)n;
    return 0;
}

/* LittleFS / fs_watch stubs (unused by SD paths) */
bool fs_valid_path(const char *p) { (void)p; return true; }
bool fs_is_dir(const char *p) { (void)p; return false; }
bool fs_stat(const char *p, size_t *sz) { (void)p; if (sz) *sz = 0; return false; }
int fs_walk(const char *d, fs_walk_fn cb, void *ctx) { (void)d; (void)cb; (void)ctx; return 0; }
int fs_delete(const char *p) { (void)p; return 0; }
int fs_mkdir(const char *p) { (void)p; return 0; }
int fs_rename(const char *a, const char *b) { (void)a; (void)b; return 0; }
bool fs_usage(uint32_t *u, uint32_t *t) { *u = 0; *t = 4096; return true; }
size_t fs_file_mem(void) { return 64; }
int fs_fopen(const char *n, int m, void *mem) { (void)n; (void)m; (void)mem; return -1; }
int fs_fread(int h, void *b, size_t n) { (void)h; (void)b; (void)n; return -1; }
int fs_fwrite(int h, const void *b, size_t n) { (void)h; (void)b; (void)n; return -1; }
int fs_fseek(int h, uint32_t p) { (void)h; (void)p; return -1; }
int32_t fs_fsize(int h) { (void)h; return -1; }
int fs_fclose(int h) { (void)h; return 0; }
int fs_begin_read(const char *n, size_t *sz) { (void)n; (void)sz; return -1; }
int fs_read_seek(int h, size_t p) { (void)h; (void)p; return -1; }
int fs_read(int h, uint8_t *b, size_t c) { (void)h; (void)b; (void)c; return -1; }
void fs_end_read(int h) { (void)h; }
void fs_on_watch(fs_watch_fn fn) { (void)fn; }
void fs_watch_on_lfs(const char *n, const char *op) { (void)n; (void)op; }
int fs_watch_stat_begin(const char *p) { (void)p; return -1; }
int fs_watch_stat_state(void) { return 0; }
bool fs_watch_stat_json(char *b, size_t c) { (void)b; (void)c; return false; }
void fs_watch_stat_drop(void) {}
uint32_t http_ws_send_budget(void) { return 65536; }

/* ---- Single-slot SD job mock mirroring src/sd/sd_jobs.c ---- */
static enum sdj_state m_state = SDJ_IDLE;
static sdj_t m_job;
static uint32_t m_token = 0;
static uint32_t m_next_token = 1;
static uint8_t m_buf[SDJ_BUF];
static int m_list_total_entries = 60;
static int m_close_async_count = 0;

bool sdj_post(const sdj_t *req, uint32_t *token) {
    if (m_state != SDJ_IDLE) return false;
    m_job = *req;
    m_job.rc = 0;
    m_job.more = false;
    m_token = m_next_token++;
    if (!m_next_token) m_next_token = 1;
    m_state = SDJ_POSTED;
    if (token) *token = m_token;
    return true;
}

uint8_t *sdj_buf(void) { return m_buf; }

enum sdj_state sdj_poll(uint32_t token, sdj_t *out) {
    if (!token || token != m_token) return SDJ_IDLE;
    if (m_state == SDJ_DONE && out) *out = m_job;
    return m_state;
}

void sdj_finish(uint32_t token) {
    if (token && token == m_token && m_state == SDJ_DONE) {
        m_state = SDJ_IDLE;
        m_token = 0;
    }
}

void sdj_abandon(uint32_t token) {
    if (token && token == m_token) {
        m_state = SDJ_IDLE;
        m_token = 0;
    }
}

void sdj_close_async(int file) {
    (void)file;
    m_close_async_count++;
}

static void worker_step(void) {
    if (m_state != SDJ_POSTED) return;
    switch (m_job.op) {
    case SDJ_OPEN:
        m_job.rc = 0;
        m_job.size = 1024;
        break;
    case SDJ_SEEK:
        m_job.rc = 0;
        m_job.tell = m_job.pos;
        m_job.size = 1024;
        break;
    case SDJ_READ: {
        uint32_t n = m_job.len > 256 ? 256 : m_job.len;
        memset(m_buf, 0x5A, n);
        m_job.rc = (int)n;
        m_job.size = 1024;
        break;
    }
    case SDJ_CLOSE:
        m_job.rc = 0;
        break;
    case SDJ_STAT:
        m_job.rc = 0;
        m_job.is_dir = false;
        m_job.size = 3279492;
        break;
    case SDJ_LIST: {
        uint32_t off = 0;
        int count = 0;
        int skip = (int)m_job.pos;
        for (int i = skip; i < m_list_total_entries; i++) {
            char name[48];
            snprintf(name, sizeof name, "capture_session_file_%04d.mlog", i);
            uint8_t nl = (uint8_t)strlen(name);
            if (off + SDJ_LIST_HDR + nl > SDJ_BUF) {
                m_job.more = true;
                break;
            }
            m_buf[off] = 0;
            m_buf[off + 1] = nl;
            uint32_t sz = (uint32_t)(1000 + i);
            m_buf[off + 2] = (uint8_t)sz;
            m_buf[off + 3] = (uint8_t)(sz >> 8);
            m_buf[off + 4] = (uint8_t)(sz >> 16);
            m_buf[off + 5] = (uint8_t)(sz >> 24);
            memcpy(m_buf + off + SDJ_LIST_HDR, name, nl);
            off += SDJ_LIST_HDR + nl;
            count++;
        }
        m_job.rc = count;
        break;
    }
    default:
        m_job.rc = LS_EINVAL;
        break;
    }
    m_state = SDJ_DONE;
}

extern const op_module_t op_module_fs;

static void call_op(const char *name, const char *params) {
    for (const op_def_t *d = op_module_fs.ops; d->name; d++) {
        if (strcmp(d->name, name) == 0) {
            d->fn(params, NULL, NULL, 1);
            return;
        }
    }
    CHECK(false, "op not found");
}

int main(void) {
    /* Test 1: Abandoned fs.read on SD is drained by fs_ops_poll() and never wedges sdj. */
    call_op("fs.read", "{\"path\":\"sd/meter_logs/022862/b5068_1.mlog\",\"offset\":0,\"len\":32}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "busy") == 0, "first fs.read returns busy");
    CHECK(m_state == SDJ_POSTED, "sdj job posted for OPEN");

    /* Client disconnects and NEVER polls fs.read again; main loop pumps worker + fs_ops_poll. */
    for (int i = 0; i < 6; i++) {
        worker_step();
        fs_ops_poll();
    }
    CHECK(m_state == SDJ_IDLE, "sdj returns to SDJ_IDLE after abandoned fs.read");

    /* Another subsystem (e.g. usb_meter / pex_gw_fs) can now claim sdj immediately. */
    sdj_t ext = { .op = SDJ_STAT };
    snprintf(ext.path, sizeof ext.path, "meter_logs");
    uint32_t tok = 0;
    CHECK(sdj_post(&ext, &tok), "external sdj_post succeeds after abandoned fs.read");
    worker_step();
    sdj_finish(tok);
    CHECK(m_state == SDJ_IDLE, "external sdj_post finishes cleanly");

    /* Test 2: Abandoned fs.list on SD is harvested by fs_ops_poll() and frees sdj immediately. */
    call_op("fs.list", "{\"path\":\"sd/meter_logs/022862\",\"offset\":0,\"max\":64}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "busy") == 0, "first fs.list returns busy");
    CHECK(m_state == SDJ_POSTED, "sdj job posted for LIST");
    worker_step();
    fs_ops_poll();
    CHECK(m_state == SDJ_IDLE, "sdj returns to SDJ_IDLE immediately after fs.list harvest");

    /* Even while sdm holds its SW_READY cached listing, another sdj_post succeeds! */
    CHECK(sdj_post(&ext, &tok), "external sdj_post succeeds while sdm holds cached SW_READY");
    worker_step();
    sdj_finish(tok);

    /* And when the original client DOES come back to poll fs.list, it gets its cached page immediately! */
    call_op("fs.list", "{\"path\":\"sd/meter_logs/022862\",\"offset\":0,\"max\":64}");
    CHECK(g_last_ok, "fs.list retry returns harvested SW_READY result");
    CHECK(strstr(g_last_reply, "capture_session_file_0000.mlog") != NULL, "first page has entry 0");
    CHECK(strstr(g_last_reply, "\"more\":true") != NULL, "first page has more:true");

    /* Test 3: Walk ALL 60 entries via paginated fs.list and verify exact continuity & count. */
    long off = 0;
    int seen = 0;
    int pages = 0;
    while (pages < 20) {
        char req[128];
        snprintf(req, sizeof req, "{\"path\":\"sd/meter_logs/022862\",\"offset\":%ld,\"max\":64}", off);
        call_op("fs.list", req);
        if (!g_last_ok) {
            worker_step();
            fs_ops_poll();
            call_op("fs.list", req);
        }
        CHECK(g_last_ok, "paginated fs.list succeeds");
        long next_off = -1;
        CHECK(api_json_int(g_last_reply, "next_offset", &next_off), "reply has next_offset");
        CHECK(next_off > off, "next_offset advances");
        char expected_first[64];
        snprintf(expected_first, sizeof expected_first, "capture_session_file_%04ld.mlog", off);
        CHECK(strstr(g_last_reply, expected_first) != NULL, "page starts at exact offset");
        seen += (int)(next_off - off);
        off = next_off;
        pages++;
        bool more = false;
        CHECK(api_json_bool(g_last_reply, "more", &more), "reply has more bool");
        if (!more) break;
    }
    CHECK(seen == m_list_total_entries, "paginated fs.list visited all 60 entries with zero gaps");
    CHECK(m_state == SDJ_IDLE, "sdj idle after full pagination");

    /* Test 4: fs.stat on SD completes cleanly after fs_ops_poll() and leaves sdj idle. */
    call_op("fs.stat", "{\"path\":\"sd/meter_logs/022862/b5068_1.mlog\"}");
    CHECK(!g_last_ok && strcmp(g_last_err_code, "busy") == 0, "first fs.stat returns busy");
    worker_step();
    fs_ops_poll();
    CHECK(m_state == SDJ_IDLE, "sdj idle right after fs.stat harvest");
    call_op("fs.stat", "{\"path\":\"sd/meter_logs/022862/b5068_1.mlog\"}");
    CHECK(g_last_ok && strstr(g_last_reply, "\"size\":3279492") != NULL, "fs.stat returns exact size");
    CHECK(m_state == SDJ_IDLE, "sdj remains idle after fs.stat reply");

    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

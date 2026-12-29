/*
 * Standalone host C unit tests for usb_meter_app.c:
 * - auto_log auto-starts newly registered non-bootloader meters on tick
 * - bootloader meters are NOT auto-started
 * - auto_log=false does NOT auto-start newly registered meters
 * - manual usb_meter.control "stop" sets user_stopped and is never overridden
 * - manual usb_meter.control "start" clears user_stopped and starts streaming
 *
 * Build & run:
 *   cc -Wall -Wextra -Werror -std=c11 -I pex/modules/drivers/usb_meter \
 *      pex/modules/drivers/usb_meter/host_test_usb_meter.c \
 *      pex/modules/drivers/usb_meter/meter_log.c \
 *      -o /tmp/host_test_usb_meter && /tmp/host_test_usb_meter
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>

/* ---- Minimal host PEX shim ---------------------------------------------- */
#define PEX_H
#define PEX_OK           0
#define PEX_EINVAL      (-1)
#define PEX_ENOMEM      (-2)
#define PEX_EFORMAT     (-3)
#define PEX_ENOENT      (-11)
#define PEX_EIO         (-12)
#define PEX_EPENDING    (-21)
#define PEX_ENOSPC      (-22)
#define PEX_INIT         1u
#define PEX_APP_RUN      3u
#define PEX_DEINIT       4u
#define PEX_APP_STOP     5u
#define PEX_LOG_ERR      0
#define PEX_LOG_WARN     1
#define PEX_LOG_INFO     2
#define PEX_TASK_DONE    0
#define PEX_TASK_AGAIN   1
#define PEX_FS_READ      0
#define PEX_FS_WRITE     1
#define PEX_FS_APPEND    2
#define PEX_GROUP_FS     10u
#define PEX_GROUP_UI     17u
#define PEX_EV_STATE      0u
#define PEX_EV_RPC        1u
#define PEX_EV_MED        2u
#define PEX_EV_HIGH       3u
#define PEX_EV_BURST      4u
typedef struct { const char *topic; uint8_t rate; uint8_t flags; } pex_ev_desc_t;
#define PEX_WEAK_IMPORT(sym)
#define PEX_META_STR(k, v)
#define PEX_EXPORT(fn)
#define PEX_PTR_TABLE
static int m_psram_enabled = 0;
static int m_fs_enabled = 1;
static int m_ui_enabled = 1;
static uint32_t pex_has(uint32_t group) {
    if (group == PEX_GROUP_FS) { return m_fs_enabled ? 0x00010000u : 0u; }
    if (group == PEX_GROUP_UI) { return m_ui_enabled ? 0x00010000u : 0u; }
    return 0x00010000u;
}
static int mock_pex_avail(const char *sym) {
    if (strncmp(sym, "pex_psram_", 10) == 0) { return m_psram_enabled; }
    if (strncmp(sym, "pex_fs_", 7) == 0)     { return m_fs_enabled; }
    if (strncmp(sym, "pex_ui_", 7) == 0)     { return m_ui_enabled; }
    return 1;
}
#define pex_avail(sym)   mock_pex_avail(#sym)

typedef struct pex_mod pex_mod_t;
typedef struct pex_host { uint32_t size; } pex_host_t;
typedef int (*pex_task_fn)(void *arg);
typedef int (*pex_bus_op_fn)(void *arg, const char *params, char *reply, size_t cap);
typedef void (*pex_fs_cb)(void *arg, int rc);
typedef struct { char name[65]; uint8_t is_dir; uint32_t size; } pex_fs_entry_t;
typedef void (*pex_fs_list_cb)(void *arg, const pex_fs_entry_t *e);
typedef struct { char sd_state[16]; uint64_t sd_free; uint64_t sd_total; } pex_fs_media_t;
typedef struct {
    uint8_t  present;
    int8_t   cs_pin;
    uint16_t cache_count;
    uint32_t size;
    uint32_t used;
    uint32_t free;
    uint32_t largest_free;
    uint32_t cache_bytes;
} pex_psram_info_t;

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    int    err;
    uint8_t depth;
    uint8_t need_comma[16];
    char    close_ch[16];
} pex_jw_t;

static void jw_put(pex_jw_t *w, const char *s) {
    size_t n = strlen(s);
    if (w->len + n >= w->cap) { w->err = 1; return; }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = '\0';
}
static void jw_pfx(pex_jw_t *w, const char *k) {
    if (w->depth > 0 && w->need_comma[w->depth - 1]) { jw_put(w, ","); }
    if (w->depth > 0) { w->need_comma[w->depth - 1] = 1; }
    if (k) { jw_put(w, "\""); jw_put(w, k); jw_put(w, "\":"); }
}
static void pex_jw_init(pex_jw_t *w, char *buf, size_t cap) {
    memset(w, 0, sizeof(*w)); w->buf = buf; w->cap = cap; if (cap) buf[0] = '\0';
}
static void pex_jw_obj(pex_jw_t *w, const char *k) {
    jw_pfx(w, k); jw_put(w, "{");
    w->close_ch[w->depth] = '}'; w->need_comma[w->depth] = 0; w->depth++;
}
static void pex_jw_arr(pex_jw_t *w, const char *k) {
    jw_pfx(w, k); jw_put(w, "[");
    w->close_ch[w->depth] = ']'; w->need_comma[w->depth] = 0; w->depth++;
}
static void pex_jw_end(pex_jw_t *w) {
    if (w->depth == 0) { w->err = 1; return; }
    w->depth--;
    char c[2] = { w->close_ch[w->depth], 0 };
    jw_put(w, c);
}
static void pex_jw_str(pex_jw_t *w, const char *k, const char *v) {
    jw_pfx(w, k); jw_put(w, "\""); jw_put(w, v ? v : ""); jw_put(w, "\"");
}
static void pex_jw_int(pex_jw_t *w, const char *k, int64_t v) {
    char tmp[32]; snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
    jw_pfx(w, k); jw_put(w, tmp);
}
static void pex_jw_bool(pex_jw_t *w, const char *k, int v) {
    jw_pfx(w, k); jw_put(w, v ? "true" : "false");
}
static void pex_jw_raw(pex_jw_t *w, const char *k, const char *raw) {
    jw_pfx(w, k); jw_put(w, raw ? raw : "null");
}
static void pex_jw_hex(pex_jw_t *w, const char *k, const uint8_t *d, size_t n) {
    jw_pfx(w, k); jw_put(w, "\"");
    for (size_t i = 0; i < n; i++) {
        char h[3]; snprintf(h, sizeof(h), "%02x", d[i]); jw_put(w, h);
    }
    jw_put(w, "\"");
}
static int pex_jw_finish(pex_jw_t *w) { return w->err ? -1 : (int)w->len; }

static int pex_json_str(const char *js, const char *key, char *out, size_t cap) {
    if (!js || !key || !out || !cap) return 0;
    char pat[48]; snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(js, pat);
    if (!p) return 0;
    p += strlen(pat);
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < cap) { out[i++] = *p++; }
    out[i] = '\0';
    return 1;
}
static int pex_json_int(const char *js, const char *key, int64_t *out) {
    if (!js || !key) return 0;
    char pat[48]; snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(js, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ') p++;
    if (*p != '-' && (*p < '0' || *p > '9')) return 0;
    *out = strtoll(p, NULL, 10);
    return 1;
}
static int pex_json_bool(const char *js, const char *key, int *out) {
    if (!js || !key) return 0;
    char pat[48]; snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(js, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ') p++;
    if (strncmp(p, "true", 4) == 0) { *out = 1; return 1; }
    if (strncmp(p, "false", 5) == 0) { *out = 0; return 1; }
    return 0;
}
static int pex_json_len(const char *js, const char *key) { (void)js; (void)key; return 0; }

#define pex_snprintf snprintf
static void pex_log(int lvl, const char *fmt, ...) { (void)lvl; (void)fmt; }

#include "pex_usb_abi.h"

static uint32_t m_now_ms = 1000u;
static pex_task_fn m_tick_cb = NULL;
static pex_bus_op_fn m_op_status = NULL;
static pex_bus_op_fn m_op_control = NULL;
static pex_bus_op_fn m_op_log_config = NULL;
static pex_bus_op_fn m_op_log_sessions = NULL;
static pex_bus_op_fn m_op_log_control = NULL;
static pex_bus_op_fn m_op_log_query = NULL;
static pex_bus_op_fn m_op_pd_query = NULL;

static int  m_emitted_roster = 0;
static char m_last_pd_chunk[1536];
static char m_last_log_chunk[4096];
static char m_log_chunk_hist[8][4096];
static int  m_pd_chunks = 0;
static int  m_log_chunks = 0;

/* Mock LFS config persistence + async SD virtual files */
static char   m_cfg_file[512];
static size_t m_cfg_len = 0;
static int    m_sd_present = 0;

/* Mock LFS read-only files (e.g. lfs:/js/pexui/...) & PEX UI registry */
#define MOCK_MAX_LFS_FILES 12
static char m_lfs_files[MOCK_MAX_LFS_FILES][96];
static int  m_lfs_n = 0;

static void mock_lfs_reset(void) {
    m_lfs_n = 0;
    memset(m_lfs_files, 0, sizeof(m_lfs_files));
}

static void mock_lfs_add(const char *path) {
    if (m_lfs_n < MOCK_MAX_LFS_FILES) {
        snprintf(m_lfs_files[m_lfs_n++], sizeof(m_lfs_files[0]), "%s", path);
    }
}

#define MOCK_MAX_UI_REGS 8
typedef struct {
    int  used;
    char id[32];
    char title[49];
    char entry[64];
} mock_ui_reg_t;
static mock_ui_reg_t m_ui_regs[MOCK_MAX_UI_REGS];
static int m_ui_reg_calls = 0;
static int m_ui_unreg_calls = 0;

static void mock_ui_reset(void) {
    memset(m_ui_regs, 0, sizeof(m_ui_regs));
    m_ui_reg_calls = 0;
    m_ui_unreg_calls = 0;
}

static const mock_ui_reg_t *mock_ui_find(const char *id) {
    for (int i = 0; i < MOCK_MAX_UI_REGS; i++) {
        if (m_ui_regs[i].used && strcmp(m_ui_regs[i].id, id) == 0) { return &m_ui_regs[i]; }
    }
    return NULL;
}

static int mock_ui_count(void) {
    int c = 0;
    for (int i = 0; i < MOCK_MAX_UI_REGS; i++) { if (m_ui_regs[i].used) c++; }
    return c;
}

#define MOCK_MAX_VFILES 24
typedef struct {
    int       used;
    char      path[128];
    uint8_t  *data;
    size_t    len;
    size_t    cap;
} mock_vfile_t;
static mock_vfile_t m_vfiles[MOCK_MAX_VFILES];

typedef struct {
    int   used;
    int   vf_idx;
    int   is_cfg;
    int   is_sd;
    size_t pos;
} mock_fd_t;
static mock_fd_t m_fds[8];

typedef struct {
    int       active;
    pex_fs_cb cb;
    void     *arg;
    int       rc;
} mock_sd_cb_t;
static mock_sd_cb_t m_sd_q[32];
static int m_sd_qh = 0, m_sd_qt = 0;
static int m_sd_writes_seen = 0;
static int m_sd_reads_seen = 0;
static char m_sd_op_log[64];
static int m_sd_op_log_n = 0;

static void mock_sd_reset(void) {
    for (int i = 0; i < MOCK_MAX_VFILES; i++) {
        free(m_vfiles[i].data);
        memset(&m_vfiles[i], 0, sizeof(m_vfiles[i]));
    }
    for (int i = 0; i < 8; i++) {
        memset(&m_fds[i], 0, sizeof(m_fds[i]));
    }
    m_sd_qh = m_sd_qt = 0;
    m_sd_writes_seen = 0;
    m_sd_reads_seen = 0;
    m_sd_op_log_n = 0;
    m_sd_op_log[0] = '\0';
}

static int mock_open_fd_count(void) {
    int c = 0;
    for (int i = 0; i < 8; i++) { if (m_fds[i].used) c++; }
    return c;
}

static void mock_sd_push_cb(pex_fs_cb cb, void *arg, int rc) {
    m_sd_q[m_sd_qt % 32].active = 1;
    m_sd_q[m_sd_qt % 32].cb = cb;
    m_sd_q[m_sd_qt % 32].arg = arg;
    m_sd_q[m_sd_qt % 32].rc = rc;
    m_sd_qt++;
}

static int mock_sd_pump_one(void) {
    if (m_sd_qh == m_sd_qt) { return 0; }
    mock_sd_cb_t item = m_sd_q[m_sd_qh % 32];
    m_sd_qh++;
    if (item.active && item.cb) { item.cb(item.arg, item.rc); }
    return 1;
}

static mock_vfile_t *mock_vf_find(const char *path, int create) {
    for (int i = 0; i < MOCK_MAX_VFILES; i++) {
        if (m_vfiles[i].used && strcmp(m_vfiles[i].path, path) == 0) { return &m_vfiles[i]; }
    }
    if (!create) { return NULL; }
    for (int i = 0; i < MOCK_MAX_VFILES; i++) {
        if (!m_vfiles[i].used) {
            m_vfiles[i].used = 1;
            snprintf(m_vfiles[i].path, sizeof(m_vfiles[i].path), "%s", path);
            m_vfiles[i].cap = 65536u;
            m_vfiles[i].data = (uint8_t *)calloc(1, m_vfiles[i].cap);
            m_vfiles[i].len = 0;
            return &m_vfiles[i];
        }
    }
    return NULL;
}

static uint32_t pex_ms(void) { return m_now_ms; }
static int64_t  pex_sys_time(void) { return 1750000000LL; }
static void    *pex_alloc_long(size_t n) { return malloc(n); }
static void     pex_free(void *p) { free(p); }
static int      pex_psram_info(pex_psram_info_t *o) {
    memset(o, 0, sizeof(*o));
    if (m_psram_enabled) {
        o->present = 1u;
        o->size = 8u * 1024u * 1024u;
        o->free = 4u * 1024u * 1024u;
    }
    return PEX_OK;
}
static void    *pex_psram_alloc(size_t n) { return m_psram_enabled ? malloc(n) : NULL; }
static void     pex_psram_free(void *p) { free(p); }
static int pex_sched_every(uint32_t ms, pex_task_fn fn, void *arg) { (void)ms; (void)arg; m_tick_cb = fn; return 1; }
static void pex_sched_cancel(int id) { (void)id; m_tick_cb = NULL; }
static int pex_bus_op(const char *name, pex_bus_op_fn fn, void *arg) {
    (void)arg;
    if (strcmp(name, "usb_meter.status") == 0)       { m_op_status = fn; }
    if (strcmp(name, "usb_meter.control") == 0)      { m_op_control = fn; }
    if (strcmp(name, "usb_meter.log_config") == 0)   { m_op_log_config = fn; }
    if (strcmp(name, "usb_meter.log_sessions") == 0) { m_op_log_sessions = fn; }
    if (strcmp(name, "usb_meter.log_control") == 0)  { m_op_log_control = fn; }
    if (strcmp(name, "usb_meter.log_query") == 0)    { m_op_log_query = fn; }
    if (strcmp(name, "usb_meter.pd_query") == 0)     { m_op_pd_query = fn; }
    return PEX_OK;
}
static int pex_bus_emit(const char *t, const char *j) {
    if (strcmp(t, "usb_meter.roster") == 0) { m_emitted_roster++; }
    else if (strcmp(t, "usb_meter.pd_chunk") == 0) {
        m_pd_chunks++;
        snprintf(m_last_pd_chunk, sizeof(m_last_pd_chunk), "%s", j ? j : "");
    } else if (strcmp(t, "usb_meter.log_chunk") == 0) {
        snprintf(m_log_chunk_hist[m_log_chunks % 8], sizeof(m_log_chunk_hist[0]), "%s", j ? j : "");
        m_log_chunks++;
        snprintf(m_last_log_chunk, sizeof(m_last_log_chunk), "%s", j ? j : "");
    }
    return PEX_OK;
}
static int pex_bus_declare_events(const pex_ev_desc_t *evs, uint32_t count) {
    (void)evs; (void)count; return PEX_OK;
}
static uint64_t pex_bus_caller(void) { return 0u; }
static int32_t pex_bus_caller_id(void) { return 0; }
static int pex_bus_emit_to(uint64_t caller, int32_t rid, const char *t, const char *j) {
    (void)caller; (void)rid; return pex_bus_emit(t, j);
}
static int pex_bus_has_subs(const char *t) { (void)t; return 1; }
static int pex_bus_call(const char *op, const char *p, char *r, size_t c) { (void)op; (void)p; (void)r; (void)c; return -1; }
static int pex_bus_mod_launch(const char *n, const char *a) { (void)n; (void)a; return PEX_OK; }
static int pex_bus_mod_stop(const char *n, int f) { (void)n; (void)f; return PEX_OK; }
static int pex_bus_mod_state(const char *n, char *o, size_t c) { (void)n; snprintf(o, c, "running"); return PEX_OK; }
static int pex_ui_register(const char *id, const char *t, const char *e) {
    m_ui_reg_calls++;
    if (!id || !id[0] || !t || !t[0] || !e || !e[0]) { return PEX_EINVAL; }
    for (int i = 0; i < MOCK_MAX_UI_REGS; i++) {
        if (m_ui_regs[i].used && strcmp(m_ui_regs[i].id, id) == 0) {
            snprintf(m_ui_regs[i].title, sizeof(m_ui_regs[i].title), "%s", t);
            snprintf(m_ui_regs[i].entry, sizeof(m_ui_regs[i].entry), "%s", e);
            return PEX_OK;
        }
    }
    for (int i = 0; i < MOCK_MAX_UI_REGS; i++) {
        if (!m_ui_regs[i].used) {
            m_ui_regs[i].used = 1;
            snprintf(m_ui_regs[i].id, sizeof(m_ui_regs[i].id), "%s", id);
            snprintf(m_ui_regs[i].title, sizeof(m_ui_regs[i].title), "%s", t);
            snprintf(m_ui_regs[i].entry, sizeof(m_ui_regs[i].entry), "%s", e);
            return PEX_OK;
        }
    }
    return PEX_ENOMEM;
}
static int pex_ui_unregister(const char *id) {
    m_ui_unreg_calls++;
    if (!id || !id[0]) { return PEX_EINVAL; }
    for (int i = 0; i < MOCK_MAX_UI_REGS; i++) {
        if (m_ui_regs[i].used && strcmp(m_ui_regs[i].id, id) == 0) {
            m_ui_regs[i].used = 0;
            return PEX_OK;
        }
    }
    return PEX_OK;
}

static int pex_fs_media(pex_fs_media_t *m) {
    memset(m, 0, sizeof(*m));
    snprintf(m->sd_state, sizeof(m->sd_state), "%s", m_sd_present ? "ok" : "none");
    m->sd_free = m_sd_present ? (1024ull * 1024ull * 1024ull) : 0ull;
    m->sd_total = m_sd_present ? (4096ull * 1024ull * 1024ull) : 0ull;
    return PEX_OK;
}
static int pex_fs_open(const char *p, int mode, pex_fs_cb cb, void *a) {
    if (strcmp(p, "lfs:/cfg/usb_meter.json") == 0) {
        if (mode == PEX_FS_READ && m_cfg_len == 0u) { return PEX_ENOENT; }
        for (int i = 0; i < 8; i++) {
            if (!m_fds[i].used) {
                m_fds[i].used = 1; m_fds[i].is_cfg = 1; m_fds[i].is_sd = 0; m_fds[i].pos = 0;
                if (mode == PEX_FS_WRITE) { m_cfg_len = 0; m_cfg_file[0] = '\0'; }
                return i;
            }
        }
        return PEX_ENOMEM;
    }
    if (mode == PEX_FS_READ) {
        for (int k = 0; k < m_lfs_n; k++) {
            if (strcmp(p, m_lfs_files[k]) == 0) {
                for (int i = 0; i < 8; i++) {
                    if (!m_fds[i].used) {
                        m_fds[i].used = 1; m_fds[i].is_cfg = 0; m_fds[i].is_sd = 0; m_fds[i].pos = 0;
                        return i;
                    }
                }
                return PEX_ENOMEM;
            }
        }
    }
    if (strncmp(p, "sd:/", 4) == 0 && m_sd_present) {
        mock_vfile_t *vf = mock_vf_find(p, mode != PEX_FS_READ);
        int rc = PEX_ENOENT;
        if (vf) {
            for (int i = 0; i < 8; i++) {
                if (!m_fds[i].used) {
                    m_fds[i].used = 1;
                    m_fds[i].vf_idx = (int)(vf - m_vfiles);
                    m_fds[i].is_cfg = 0;
                    m_fds[i].is_sd = 1;
                    if (mode == PEX_FS_WRITE) { vf->len = 0; m_fds[i].pos = 0; }
                    else if (mode == PEX_FS_APPEND) { m_fds[i].pos = vf->len; }
                    else { m_fds[i].pos = 0; }
                    rc = i;
                    break;
                }
            }
        }
        if (cb) { mock_sd_push_cb(cb, a, rc); return PEX_EPENDING; }
        return rc;
    }
    return PEX_ENOENT;
}
static int pex_fs_read(int fd, void *b, size_t n, pex_fs_cb cb, void *a) {
    if (fd < 0 || fd >= 8 || !m_fds[fd].used) { return -1; }
    if (m_fds[fd].is_cfg) {
        size_t rem = m_cfg_len > m_fds[fd].pos ? (m_cfg_len - m_fds[fd].pos) : 0u;
        size_t k = n < rem ? n : rem;
        memcpy(b, m_cfg_file + m_fds[fd].pos, k);
        m_fds[fd].pos += k;
        return (int)k;
    }
    mock_vfile_t *vf = &m_vfiles[m_fds[fd].vf_idx];
    size_t rem = vf->len > m_fds[fd].pos ? (vf->len - m_fds[fd].pos) : 0u;
    size_t k = n < rem ? n : rem;
    if (k > 0) { memcpy(b, vf->data + m_fds[fd].pos, k); m_fds[fd].pos += k; }
    m_sd_reads_seen++;
    if (m_sd_op_log_n < 63) { m_sd_op_log[m_sd_op_log_n++] = 'R'; m_sd_op_log[m_sd_op_log_n] = '\0'; }
    if (cb) { mock_sd_push_cb(cb, a, (int)k); return PEX_EPENDING; }
    return (int)k;
}
static int pex_fs_write(int fd, const void *b, size_t n, pex_fs_cb cb, void *a) {
    if (fd < 0 || fd >= 8 || !m_fds[fd].used) { return -1; }
    if (m_fds[fd].is_cfg) {
        size_t k = (m_fds[fd].pos + n < sizeof(m_cfg_file)) ? n : (sizeof(m_cfg_file) - 1u - m_fds[fd].pos);
        memcpy(m_cfg_file + m_fds[fd].pos, b, k);
        m_fds[fd].pos += k;
        m_cfg_len = m_fds[fd].pos;
        m_cfg_file[m_cfg_len] = '\0';
        return (int)k;
    }
    mock_vfile_t *vf = &m_vfiles[m_fds[fd].vf_idx];
    if (m_fds[fd].pos + n > vf->cap) {
        size_t ncap = vf->cap ? vf->cap * 2u : 65536u;
        while (ncap < m_fds[fd].pos + n) { ncap *= 2u; }
        uint8_t *nd = (uint8_t *)realloc(vf->data, ncap);
        if (!nd) { return PEX_ENOSPC; }
        vf->data = nd;
        vf->cap = ncap;
    }
    memcpy(vf->data + m_fds[fd].pos, b, n);
    m_fds[fd].pos += n;
    if (m_fds[fd].pos > vf->len) { vf->len = m_fds[fd].pos; }
    m_sd_writes_seen++;
    if (m_sd_op_log_n < 63) { m_sd_op_log[m_sd_op_log_n++] = 'W'; m_sd_op_log[m_sd_op_log_n] = '\0'; }
    if (cb) { mock_sd_push_cb(cb, a, (int)n); return PEX_EPENDING; }
    return (int)n;
}
static int pex_fs_seek(int fd, uint32_t p, pex_fs_cb cb, void *a) {
    if (fd < 0 || fd >= 8 || !m_fds[fd].used) { return -1; }
    m_fds[fd].pos = p;
    if (cb) { mock_sd_push_cb(cb, a, (int)p); return PEX_EPENDING; }
    return (int)p;
}
static int32_t pex_fs_size(int fd) {
    if (fd < 0 || fd >= 8 || !m_fds[fd].used) { return -1; }
    if (m_fds[fd].is_cfg) { return (int32_t)m_cfg_len; }
    return (int32_t)m_vfiles[m_fds[fd].vf_idx].len;
}
static int pex_fs_close(int fd) {
    if (fd >= 0 && fd < 8) { m_fds[fd].used = 0; }
    return 0;
}
static int pex_fs_mkdir(const char *p, pex_fs_cb cb, void *a) {
    (void)p;
    if (cb) { mock_sd_push_cb(cb, a, 0); return PEX_EPENDING; }
    return 0;
}
static int pex_fs_remove(const char *p, pex_fs_cb cb, void *a) { (void)p; (void)cb; (void)a; return -1; }
static int pex_fs_list(const char *d, pex_fs_list_cb cb, void *a) { (void)d; if (cb) cb(a, NULL); return 0; }

int pex_usb_host_info(pex_usb_host_info_t *o) { memset(o, 0, sizeof(*o)); return PEX_USB_OK; }
int pex_usb_vbus_set(int on) { (void)on; return PEX_USB_OK; }
int pex_usb_vbus_cycle(uint32_t ms) { (void)ms; return PEX_USB_OK; }
int pex_usb_list(pex_usb_dev_info_t *o, size_t m) { (void)o; (void)m; return 0; }
int pex_usb_dev_info(uint32_t h, pex_usb_dev_info_t *o) { (void)h; memset(o, 0, sizeof(*o)); return PEX_USB_ENODEV; }
int pex_usb_reset_device(uint32_t h) { (void)h; return PEX_USB_OK; }
int pex_usb_listen(uint16_t v, uint16_t p, pex_usb_fn fn, void *a) { (void)v; (void)p; (void)fn; (void)a; return 1; }
int pex_usb_unlisten(int id) { (void)id; return PEX_USB_OK; }

#include "usb_meter_app.c"

/* ---- Test harness ------------------------------------------------------- */
static int g_checks = 0, g_fails = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        g_fails++; \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
    } \
} while (0)

typedef struct {
    int      start_calls;
    int      stop_calls;
    int      pd_calls;
    uint32_t last_start_arg0;
    uint32_t last_pd_arg0;
    uint8_t  streaming;
} fake_drv_t;

static int fake_drv_ctrl(void *ctx, uint32_t dev_id, uint32_t cmd,
                         uint32_t arg0, const char *params_json,
                         char *out_json, size_t out_cap) {
    (void)params_json;
    fake_drv_t *fd = (fake_drv_t *)ctx;
    const meter_coord_vtable_t *vt = meter_coord_api();
    if (cmd == METER_CMD_START) {
        fd->start_calls++;
        fd->last_start_arg0 = arg0;
        fd->streaming = 1u;
        vt->update_state(dev_id, 1u, arg0 ? (uint16_t)arg0 : 10u, 0u, 0, 0);
        snprintf(out_json, out_cap, "{\"ok\":true}");
        return (int)strlen(out_json);
    }
    if (cmd == METER_CMD_STOP) {
        fd->stop_calls++;
        fd->streaming = 0u;
        vt->update_state(dev_id, 0u, 10u, 0u, 0, 0);
        snprintf(out_json, out_cap, "{\"ok\":true}");
        return (int)strlen(out_json);
    }
    if (cmd == METER_CMD_PD_ENABLE) {
        fd->pd_calls++;
        fd->last_pd_arg0 = arg0;
        vt->update_state(dev_id, fd->streaming, 10u, arg0 ? 1u : 0u, 0, 0);
        snprintf(out_json, out_cap, "{\"ok\":true}");
        return (int)strlen(out_json);
    }
    return -1;
}

static meter_desc_t make_desc(const char *serial, uint8_t is_boot) {
    meter_desc_t d;
    memset(&d, 0, sizeof(d));
    d.usb_handle = 0x0101u;
    d.vid = 0x5FC9u;
    d.pid = 0x0063u;
    d.is_bootloader = is_boot;
    snprintf(d.driver_name, sizeof(d.driver_name), "km003c");
    snprintf(d.model, sizeof(d.model), "KM003C");
    snprintf(d.serial, sizeof(d.serial), "%s", serial);
    d.n_channels = 2u;
    d.rates[0] = 2u; d.rates[1] = 10u; d.rates[2] = 50u; d.rates[3] = 1000u; d.n_rates = 4u;
    d.caps = METER_CAP_PD;
    return d;
}

static void test_auto_log_auto_starts_and_respects_manual_stop(void) {
    m_now_ms = 1000u;
    m_cfg_len = 0u;
    m_cfg_file[0] = '\0';
    m_sd_present = 0;
    mock_sd_reset();
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    CHECK(s_um.logger.cfg.auto_log == 1u, "auto_log enabled by default");
    CHECK(s_um.logger.cfg.default_sps == 10u, "default_sps defaults to 10");
    CHECK(m_tick_cb != NULL && m_op_control != NULL, "tick and control ops registered");

    /* 1. Register non-bootloader meter -> next tick must auto-start with default_sps (10) */
    fake_drv_t drv;
    memset(&drv, 0, sizeof(drv));
    meter_desc_t desc = make_desc("022862", 0u);
    const meter_coord_vtable_t *vt = meter_coord_api();
    int id = vt->dev_register(&desc, fake_drv_ctrl, &drv);
    CHECK(id > 0, "meter registered");
    CHECK(drv.start_calls == 0, "auto-start deferred until tick after dev_register returns");

    m_now_ms += 20u;
    m_tick_cb(NULL);
    CHECK(drv.start_calls == 1, "auto_log auto-started newly registered meter on tick");
    CHECK(drv.last_start_arg0 == 10u, "auto-start passes closest supported rate to default_sps (10)");
    CHECK(drv.streaming == 1u, "driver now streaming");

    /* Subsequent ticks do NOT issue duplicate starts */
    m_now_ms += 20u;
    m_tick_cb(NULL);
    CHECK(drv.start_calls == 1, "no duplicate auto-start on subsequent ticks");

    /* 2. Manual STOP must be respected and NOT overridden by auto_log */
    char reply[256];
    int rc = m_op_control(NULL, "{\"serial\":\"022862\",\"cmd\":\"stop\"}", reply, sizeof(reply));
    CHECK(rc > 0 && drv.stop_calls == 1 && drv.streaming == 0u, "manual stop succeeded");
    for (int i = 0; i < 10; i++) {
        m_now_ms += 20u;
        m_tick_cb(NULL);
    }
    CHECK(drv.start_calls == 1 && drv.streaming == 0u, "manual stop NOT overridden by auto_log");

    /* 3. Manual START works cleanly */
    rc = m_op_control(NULL, "{\"serial\":\"022862\",\"cmd\":\"start\"}", reply, sizeof(reply));
    CHECK(rc > 0 && drv.start_calls == 2 && drv.streaming == 1u, "manual start succeeded");

    /* 4. Bootloader meter must NOT be auto-started */
    fake_drv_t boot_drv;
    memset(&boot_drv, 0, sizeof(boot_drv));
    meter_desc_t bdesc = make_desc("BOOT01", 1u);
    int bid = vt->dev_register(&bdesc, fake_drv_ctrl, &boot_drv);
    CHECK(bid > 0, "bootloader meter registered");
    m_now_ms += 20u;
    m_tick_cb(NULL);
    CHECK(boot_drv.start_calls == 0, "bootloader meter NOT auto-started");

    /* 5. With auto_log disabled, new meters are NOT auto-started */
    rc = m_op_log_config(NULL, "{\"auto_log\":false}", reply, sizeof(reply));
    CHECK(rc > 0 && s_um.logger.cfg.auto_log == 0u, "auto_log disabled via log_config");
    fake_drv_t drv2;
    memset(&drv2, 0, sizeof(drv2));
    meter_desc_t desc2 = make_desc("099999", 0u);
    int id2 = vt->dev_register(&desc2, fake_drv_ctrl, &drv2);
    CHECK(id2 > 0, "second meter registered");
    m_now_ms += 20u;
    m_tick_cb(NULL);
    CHECK(drv2.start_calls == 0, "meter NOT auto-started when auto_log=false");

    pex_main(NULL, PEX_APP_STOP, NULL);
}

static void test_default_sps_persist_and_roster_dirty_and_on_alias(void) {
    m_now_ms = 2000u;
    m_cfg_len = 0u;
    m_cfg_file[0] = '\0';
    m_sd_present = 0;
    m_emitted_roster = 0;
    mock_sd_reset();

    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);

    /* Configure default_sps=50 via alias auto_start_sps and verify persistence */
    char reply[1024];
    int rc = m_op_log_config(NULL, "{\"auto_start_sps\":50,\"auto_log\":true}", reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"default_sps\":50") != NULL, "log_config sets & returns default_sps");
    CHECK(m_cfg_len > 0 && strstr(m_cfg_file, "\"default_sps\":50") != NULL, "config persisted to lfs:/cfg/usb_meter.json");

    /* Stop & restart coordinator -> must reload default_sps=50 from persisted file */
    pex_main(NULL, PEX_APP_STOP, NULL);
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    CHECK(s_um.logger.cfg.default_sps == 50u, "default_sps=50 reloaded on PEX_APP_RUN");
    rc = m_op_status(NULL, "{}", reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"default_sps\":50") != NULL, "status exposes default_sps");

    /* Register meter -> auto-start picks closest rate (50) */
    fake_drv_t drv;
    memset(&drv, 0, sizeof(drv));
    meter_desc_t desc = make_desc("033333", 0u);
    const meter_coord_vtable_t *vt = meter_coord_api();
    int id = vt->dev_register(&desc, fake_drv_ctrl, &drv);
    CHECK(id > 0, "meter registered");
    m_now_ms += 20u;
    m_tick_cb(NULL);
    CHECK(drv.start_calls == 1 && drv.last_start_arg0 == 50u, "auto-start uses persisted default_sps=50");

    /* Verify "on" alias in usb_meter.control and roster_dirty on pd_on change */
    int before_roster = m_emitted_roster;
    rc = m_op_control(NULL, "{\"serial\":\"033333\",\"cmd\":\"pd\",\"on\":true}", reply, sizeof(reply));
    CHECK(rc > 0 && drv.pd_calls == 1 && drv.last_pd_arg0 == 1u, "control accepts 'on' alias for 'enable'");
    CHECK(s_um.roster_dirty == 1u, "coord_update_state marks roster_dirty when pd_on changes");
    m_now_ms += 20u;
    m_tick_cb(NULL);
    CHECK(m_emitted_roster > before_roster, "roster emitted after pd_on state change");

    pex_main(NULL, PEX_APP_STOP, NULL);
}

static void test_async_mpd_fields_and_live_priority_yield(void) {
    m_now_ms = 10000u;
    m_cfg_len = 0u;
    m_cfg_file[0] = '\0';
    m_sd_present = 1;
    m_pd_chunks = 0;
    m_log_chunks = 0;
    m_last_pd_chunk[0] = '\0';
    m_last_log_chunk[0] = '\0';
    mock_sd_reset();

    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    /* Drain initial directory scan */
    for (int i = 0; i < 10; i++) { m_tick_cb(NULL); while (mock_sd_pump_one()) {} }

    fake_drv_t drv;
    memset(&drv, 0, sizeof(drv));
    meter_desc_t desc = make_desc("044444", 0u);
    const meter_coord_vtable_t *vt = meter_coord_api();
    int id = vt->dev_register(&desc, fake_drv_ctrl, &drv);
    CHECK(id > 0, "meter registered with SD present");
    m_now_ms += 20u;
    m_tick_cb(NULL); /* auto-start */

    /* Push 10 PD events (> 6 page cap) and flush to SD .mpd */
    for (uint32_t i = 0; i < 10u; i++) {
        meter_pd_event_t ev;
        memset(&ev, 0, sizeof(ev));
        ev.ts_us = 1000000ull + (uint64_t)i * 100000ull;
        ev.meter_ms = i * 100u;
        ev.kind = (i == 0u) ? METER_PD_EV_ATTACH : METER_PD_EV_MSG;
        ev.sop = 0u;
        ev.cc_pin = (i == 0u) ? 2u : 0u;
        ev.data_len = (i == 0u) ? 0u : 4u;
        ev.data[0] = 0x41u; ev.data[1] = 0x00u; ev.data[2] = (uint8_t)i; ev.data[3] = 0xBBu;
        vt->ingest_pd((uint32_t)id, &ev);
        if (i == 4u) {
            for (int k = 0; k < 16; k++) { m_tick_cb(NULL); while (mock_sd_pump_one()) {} }
        }
    }
    m_now_ms += 2500u; /* past flush_ms */
    for (int i = 0; i < 32; i++) {
        m_now_ms += 100u;
        m_tick_cb(NULL);
        while (mock_sd_pump_one()) {}
    }
    meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, (uint32_t)id);
    CHECK(st != NULL && st->pd_bytes_written > 0u, "PD events flushed to SD .mpd");

    /* 1. Request async SD MPD query with source="sd": must queue (not open synchronously!) */
    char qparams[160], reply[512];
    snprintf(qparams, sizeof(qparams),
             "{\"serial\":\"044444\",\"session_id\":\"%s\",\"source\":\"sd\",\"max_events\":6,\"cursor\":0}",
             st->session_id);
    int rc = m_op_pd_query(NULL, qparams, reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"pending\":true") != NULL, "SD pd_query returns pending");
    CHECK(s_um.qjob.state == QJOB_MPD_QUEUED, "op_pd_query queues job without sync open");

    /* 2. Pump until qjob is mid-read, then inject urgent live samples -> qjob must YIELD
     *    and meter_log_poll() must flush live samples BEFORE qjob finishes! */
    m_sd_op_log_n = 0;
    m_sd_op_log[0] = '\0';
    m_tick_cb(NULL); /* opens .mpd */
    mock_sd_pump_one(); /* OPEN done -> reads header */
    mock_sd_pump_one(); /* HDR done -> seeks to rec 0 */
    mock_sd_pump_one(); /* SEEK done -> reads rec 0 */
    /* Inject urgent samples filling > sd_tx_cap so meter_log_has_urgent_write() == 1 */
    for (uint32_t i = 0; i < 120u; i++) {
        meter_sample_t smp;
        memset(&smp, 0, sizeof(smp));
        smp.ts_us = 2000000ull + (uint64_t)i * 1000ull;
        smp.seq = i;
        smp.values[0] = 5000000;
        smp.values[1] = 500000;
        vt->ingest_samples((uint32_t)id, &smp, 1u);
    }
    CHECK(meter_log_has_urgent_write(&s_um.logger) == 1, "urgent live write pending");
    mock_sd_pump_one(); /* READ rec 0 completes -> qjob_should_yield parks in QJOB_YIELDED! */
    CHECK(s_um.qjob.state == QJOB_YIELDED && s_um.qjob.fd >= 0, "qjob yielded mid-read keeping fd open");

    /* Next ticks must flush live .mlog writes BEFORE resuming qjob */
    int writes_before = m_sd_writes_seen;
    int saw_write_while_yielded = 0;
    for (int i = 0; i < 64 && m_pd_chunks == 0; i++) {
        m_now_ms += 20u;
        m_tick_cb(NULL);
        while (mock_sd_pump_one()) {}
        if (m_sd_writes_seen > writes_before && m_pd_chunks == 0) {
            saw_write_while_yielded = 1;
        }
    }
    CHECK(saw_write_while_yielded == 1, "live SD write preempted and flushed before yielded query completed");
    CHECK(m_pd_chunks == 1, "yielded MPD query resumed and emitted usb_meter.pd_chunk");
    CHECK(strstr(m_last_pd_chunk, "\"cc_pin\":2") != NULL, "async MPD chunk uses 'cc_pin'");
    CHECK(strstr(m_last_pd_chunk, "\"data_len\":4") != NULL, "async MPD chunk includes 'data_len'");
    CHECK(strstr(m_last_pd_chunk, "\"data_hex\":\"410001bb\"") != NULL, "async MPD chunk uses 'data_hex'");
    CHECK(strstr(m_last_pd_chunk, "\"done\":false") != NULL, "first page of 10 PD events has done=false");
    CHECK(strstr(m_last_pd_chunk, "\"cursor_next\":6") != NULL, "first page advances cursor_next=6");

    /* 3. Time-filtered async MPD query pagination */
    m_pd_chunks = 0;
    snprintf(qparams, sizeof(qparams),
             "{\"serial\":\"044444\",\"session_id\":\"%s\",\"source\":\"sd\",\"t_start_us\":1200000,\"t_end_us\":1600000,\"max_events\":2,\"cursor\":1}",
             st->session_id);
    rc = m_op_pd_query(NULL, qparams, reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"pending\":true") != NULL, "filtered SD pd_query queued");
    for (int i = 0; i < 64 && m_pd_chunks == 0; i++) {
        m_now_ms += 20u;
        m_tick_cb(NULL);
        while (mock_sd_pump_one()) {}
    }
    CHECK(m_pd_chunks == 1, "filtered MPD chunk emitted");
    /* Matches are indices 2,3,4,5,6 (ts=1.2..1.6s); cursor=1, max=2 -> returns indices 3,4; cursor_next=3, done=false */
    CHECK(strstr(m_last_pd_chunk, "\"data_hex\":\"410003bb\"") != NULL, "filtered cursor=1 skips first match");
    CHECK(strstr(m_last_pd_chunk, "\"data_hex\":\"410004bb\"") != NULL, "filtered cursor=1 includes second match");
    CHECK(strstr(m_last_pd_chunk, "\"cursor_next\":3") != NULL, "filtered cursor_next uses matched count (3)");
    CHECK(strstr(m_last_pd_chunk, "\"done\":false") != NULL, "filtered page has done=false when more matches exist");

    pex_main(NULL, PEX_APP_STOP, NULL);
    mock_sd_reset();
}

/* ---- Helpers for decoding fmt:4 & fmt:2 wire responses ------------------- */
static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t test_b64_decode(const char *in, uint8_t *out, size_t out_cap) {
    size_t len = strlen(in), o = 0;
    for (size_t i = 0; i + 3 < len; i += 4) {
        int a = b64_val(in[i]), b = b64_val(in[i + 1]);
        int c = (in[i + 2] == '=') ? 0 : b64_val(in[i + 2]);
        int d = (in[i + 3] == '=') ? 0 : b64_val(in[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) break;
        uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6) | (uint32_t)d;
        if (o < out_cap) out[o++] = (uint8_t)((v >> 16) & 0xFFu);
        if (in[i + 2] != '=' && o < out_cap) out[o++] = (uint8_t)((v >> 8) & 0xFFu);
        if (in[i + 3] != '=' && o < out_cap) out[o++] = (uint8_t)(v & 0xFFu);
    }
    return o;
}

static int parse_int_array(const char *js, const char *key, int32_t *out, int max_n) {
    char pat[48]; snprintf(pat, sizeof(pat), "\"%s\":[", key);
    const char *p = strstr(js, pat);
    if (!p) return 0;
    p += strlen(pat);
    int n = 0;
    while (*p && *p != ']' && n < max_n) {
        char *end = NULL;
        long long v = strtoll(p, &end, 10);
        if (end == p) break;
        out[n++] = (int32_t)v;
        p = end;
        if (*p == ',') p++;
    }
    return n;
}

static uint16_t t_rd_u16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t t_rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void pump_ticks(int n_ticks, uint32_t dt_ms) {
    for (int i = 0; i < n_ticks; i++) {
        m_now_ms += dt_ms;
        m_tick_cb(NULL);
        while (mock_sd_pump_one()) {}
    }
}

static void test_mrol_status_sessions_auto_tier_and_fmt4(void) {
    m_now_ms = 20000u;
    m_cfg_len = 0u; m_cfg_file[0] = '\0';
    m_sd_present = 1;
    m_psram_enabled = 1;
    m_log_chunks = 0;
    m_last_log_chunk[0] = '\0';
    mock_sd_reset();

    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    pump_ticks(4, 20u);

    fake_drv_t drv;
    memset(&drv, 0, sizeof(drv));
    meter_desc_t desc = make_desc("MROL55", 0u);
    desc.n_channels = 5u;
    const meter_coord_vtable_t *vt = meter_coord_api();
    int id = vt->dev_register(&desc, fake_drv_ctrl, &drv);
    CHECK(id > 0, "5-ch meter registered");
    pump_ticks(2, 20u);
    /* Switch to 1000 SPS -> t100ms activates, tiers_mask = 0x1F (31) */
    vt->update_state((uint32_t)id, 1u, 1000u, 0u, 0, 0);

    /* Check status & log_sessions expose tiers_mask=31 */
    char reply[2048];
    int rc = m_op_status(NULL, "{}", reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"tiers_mask\":31") != NULL, "status exposes tiers_mask=31");
    rc = m_op_log_sessions(NULL, "{}", reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"tiers_mask\":31") != NULL, "log_sessions exposes tiers_mask=31");

    /* Push 70 s at 100 Hz (7000 samples) with negative current (-3.5 A) & VBUS spike (+20.123456 V) */
    uint64_t base_ts = 60000000ull; /* aligned to 60 s */
    for (uint32_t i = 0; i < 7000u; i++) {
        meter_sample_t smp;
        memset(&smp, 0, sizeof(smp));
        smp.ts_us = base_ts + (uint64_t)i * 10000ull;
        smp.seq = i;
        smp.values[0] = (i == 2505u) ? 20123456 : (5000000 + (int32_t)(i % 100u) * 1000);
        smp.values[1] = (i == 3505u) ? -3500000 : 800000;
        smp.values[2] = 600000;
        smp.values[3] = 600000;
        smp.values[4] = 32500 + (int32_t)i;
        vt->ingest_samples((uint32_t)id, &smp, 1u);
        if ((i % 200u) == 199u) { pump_ticks(4, 200u); }
    }
    /* Test live-edge RAM tail merge BEFORE stopping! (t1s buckets up to 69 must be visible!) */
    meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, (uint32_t)id);
    CHECK(st != NULL, "active stream found");
    char sid[32];
    snprintf(sid, sizeof(sid), "%s", st->session_id);
    {
        char live_qp[256], live_rep[3600];
        m_log_chunks = 0;
        snprintf(live_qp, sizeof(live_qp),
                 "{\"serial\":\"MROL55\",\"session_id\":\"%s\",\"tier\":\"t1s\","
                 "\"max_frame\":3400,\"target_points\":100}", sid);
        int lrc = m_op_log_query(NULL, live_qp, live_rep, sizeof(live_rep));
        CHECK(lrc > 0, "live-edge rollup query succeeded");
        const char *live_js = live_rep;
        if (strstr(live_rep, "\"pending\":true") != NULL) {
            pump_ticks(32, 20u);
            CHECK(m_log_chunks == 1, "live-edge SD+RAM rollup chunk emitted");
            live_js = m_last_log_chunk;
        }
        int64_t live_n = 0, live_end = 0;
        CHECK(pex_json_int(live_js, "n", &live_n) && live_n == 70,
              "live-edge rollup merge includes all 70 buckets up to open accumulator");
        CHECK(pex_json_int(live_js, "t_end_us", &live_end) &&
              live_end == (int64_t)(base_ts + 69ull * 1000000ull),
              "live-edge rollup reaches current live second (no 15-60s blank tail)");
    }

    /* Flush all pending rollups & stop session */
    rc = m_op_log_control(NULL, "{\"serial\":\"MROL55\",\"action\":\"stop\"}", reply, sizeof(reply));
    CHECK(rc > 0, "log_control stop ok");
    pump_ticks(64, 100u);

    /* 1. tier: "auto" on 0.2 s span -> raw */
    char qp[256];
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"MROL55\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"auto\","
             "\"t_start_us\":60000000,\"t_end_us\":60200000,\"target_points\":200}", sid);
    rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"pending\":true") != NULL, "auto short span queued");
    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 1 && strstr(m_last_log_chunk, "\"tier\":\"raw\"") != NULL,
          "auto selects raw for short span");

    /* 2. tier: "auto" on 20 s span (target=200) -> t100ms, fmt: 4 */
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"MROL55\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"auto\","
             "\"t_start_us\":60000000,\"t_end_us\":80000000,\"target_points\":200,\"max_frame\":3400}", sid);
    rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"pending\":true") != NULL, "auto 20s span queued");
    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 1 && strstr(m_last_log_chunk, "\"tier\":\"t100ms\"") != NULL,
          "auto selects t100ms for 20s span");
    CHECK(strstr(m_last_log_chunk, "\"fmt\":4") != NULL, "rollup returns fmt: 4");
    CHECK(strlen(m_last_log_chunk) <= 3400u, "PSRAM max_frame 3400 enforced");

    /* 3. Explicit tier: "t1s" with ch_mask=0x10 (must auto-OR 0x03 -> 19, n_ch=3, minmax_ch=2),
     *    max_frame=1024, verify exact fmt:4 decoding of spike (+20.123456V) & negative IBUS (-3.5A)! */
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"MROL55\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"t1s\","
             "\"ch_mask\":16,\"max_frame\":3400,\"target_points\":100}", sid);
    rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
    CHECK(rc > 0, "t1s query queued");
    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 1, "t1s chunk emitted");
    CHECK(strstr(m_last_log_chunk, "\"tier\":\"t1s\"") != NULL, "tier is t1s");
    CHECK(strstr(m_last_log_chunk, "\"bucket_us\":1000000") != NULL, "bucket_us is 1000000");
    CHECK(strstr(m_last_log_chunk, "\"fmt\":4") != NULL, "fmt is 4");
    CHECK(strstr(m_last_log_chunk, "\"ch_mask\":19") != NULL, "ch_mask OR'd with 0x03 -> 19");
    CHECK(strstr(m_last_log_chunk, "\"n_ch\":3") != NULL, "n_ch is 3 selected channels");
    CHECK(strstr(m_last_log_chunk, "\"minmax_ch\":2") != NULL, "minmax_ch is 2");
    CHECK(strstr(m_last_log_chunk, "\"done\":true") != NULL, "70 buckets fit in one 3400 B frame");

    /* Decode fmt:4 b64 payload and check quantization accuracy & negative current */
    int64_t n_pts = 0, first_idx = -1;
    CHECK(pex_json_int(m_last_log_chunk, "n", &n_pts) && n_pts == 70, "70 t1s buckets returned");
    CHECK(pex_json_int(m_last_log_chunk, "first_idx", &first_idx) && first_idx == 0, "first_idx == 0");
    int32_t q_base[8], q_step[8];
    CHECK(parse_int_array(m_last_log_chunk, "q_base", q_base, 8) == 3, "q_base has 3 entries");
    CHECK(parse_int_array(m_last_log_chunk, "q_step", q_step, 8) == 3, "q_step has 3 entries");
    CHECK(q_base[1] == -3500000, "q_base[1] captures negative current -3.5 A");

    char b64[3600];
    CHECK(pex_json_str(m_last_log_chunk, "b64", b64, sizeof(b64)) == 1, "b64 extracted");
    uint8_t raw[2560];
    size_t rlen = test_b64_decode(b64, raw, sizeof(raw));
    size_t rec_sz = 3u + 2u * 3u + 4u * 2u; /* 17 B */
    CHECK(rlen == (size_t)n_pts * rec_sz, "fmt:4 record stride matches 3 + 2*n_sel + 4*minmax_ch");

    uint32_t cur_idx = (uint32_t)first_idx;
    int saw_vbus_spike = 0, saw_neg_ibus = 0;
    for (int i = 0; i < (int)n_pts; i++) {
        const uint8_t *p = raw + (size_t)i * rec_sz;
        uint8_t d_idx = p[0];
        if (i == 0) CHECK(d_idx == 0u, "first record d_idx == 0");
        cur_idx += d_idx;
        uint16_t cnt = t_rd_u16(p + 1);
        CHECK(cnt == 100u, "t1s count == 100");
        int64_t v_mean = (int64_t)q_base[0] + (int64_t)t_rd_u16(p + 3) * (int64_t)q_step[0];
        int64_t i_mean = (int64_t)q_base[1] + (int64_t)t_rd_u16(p + 5) * (int64_t)q_step[1];
        int64_t v_min  = (int64_t)q_base[0] + (int64_t)t_rd_u16(p + 9) * (int64_t)q_step[0];
        int64_t v_max  = (int64_t)q_base[0] + (int64_t)t_rd_u16(p + 11) * (int64_t)q_step[0];
        int64_t i_min  = (int64_t)q_base[1] + (int64_t)t_rd_u16(p + 13) * (int64_t)q_step[1];
        int64_t i_max  = (int64_t)q_base[1] + (int64_t)t_rd_u16(p + 15) * (int64_t)q_step[1];
        if (!(v_min <= v_mean + q_step[0] && v_mean <= v_max + q_step[0])) {
            CHECK(0, "vbus min <= mean <= max");
        }
        if (!(i_min <= i_mean + q_step[1] && i_mean <= i_max + q_step[1])) {
            CHECK(0, "ibus min <= mean <= max");
        }
        if (cur_idx == 25u && v_max >= 20123456 && v_max <= 20123456 + q_step[0]) {
            saw_vbus_spike = 1;
        }
        if (cur_idx == 35u && i_min <= -3500000 && i_min >= -3500000 - q_step[1]) {
            saw_neg_ibus = 1;
        }
    }
    CHECK(saw_vbus_spike == 1, "fmt:4 accurately preserved +20.123456V spike within 1 q_step");
    CHECK(saw_neg_ibus == 1, "fmt:4 accurately preserved -3.5A negative current within 1 q_step");

    /* 4. Strict max_frame=1024 enforcement & pagination */
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"MROL55\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"t1s\","
             "\"max_frame\":1024,\"target_points\":100}", sid);
    rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
    CHECK(rc > 0, "max_frame=1024 query queued");
    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 1 && strlen(m_last_log_chunk) <= 1024u, "chunk strictly <= max_frame=1024");
    CHECK(strstr(m_last_log_chunk, "\"done\":false") != NULL, "paginates under max_frame=1024");

    pex_main(NULL, PEX_APP_STOP, NULL);
    m_psram_enabled = 0;
    mock_sd_reset();
}

static void test_mrol_pause_gap_gt255_and_legacy_fallback(void) {
    m_now_ms = 30000u;
    m_cfg_len = 0u; m_cfg_file[0] = '\0';
    m_sd_present = 1;
    m_psram_enabled = 1;
    m_log_chunks = 0;
    mock_sd_reset();

    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    pump_ticks(4, 20u);

    fake_drv_t drv;
    memset(&drv, 0, sizeof(drv));
    meter_desc_t desc = make_desc("GAP77", 0u);
    const meter_coord_vtable_t *vt = meter_coord_api();
    int id = vt->dev_register(&desc, fake_drv_ctrl, &drv);
    CHECK(id > 0, "meter registered for gap test");
    pump_ticks(2, 20u);

    meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, (uint32_t)id);
    char sid[32];
    snprintf(sid, sizeof(sid), "%s", st->session_id);

    /* Push 5 s (bucket 0..4), pause, resume 400 s later (bucket 405..409 -> gap 401 > 255!) */
    for (uint32_t s = 0; s < 5u; s++) {
        meter_sample_t smp = { .ts_us = (100ull + s) * 1000000ull, .seq = s, .values = {5000000, 100000} };
        vt->ingest_samples((uint32_t)id, &smp, 1u);
    }
    char reply[512];
    m_op_log_control(NULL, "{\"serial\":\"GAP77\",\"action\":\"pause\"}", reply, sizeof(reply));
    pump_ticks(16, 100u);
    m_op_log_control(NULL, "{\"serial\":\"GAP77\",\"action\":\"resume\"}", reply, sizeof(reply));
    for (uint32_t s = 0; s < 5u; s++) {
        meter_sample_t smp = { .ts_us = (505ull + s) * 1000000ull, .seq = 5u + s, .values = {9000000, 200000} };
        vt->ingest_samples((uint32_t)id, &smp, 1u);
    }
    m_op_log_control(NULL, "{\"serial\":\"GAP77\",\"action\":\"stop\"}", reply, sizeof(reply));
    pump_ticks(32, 100u);

    /* Page 1 must stop before d_idx > 255 gap, with cursor_next = 405, done = false */
    char qp[256];
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"GAP77\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"t1s\",\"target_points\":500}", sid);
    m_op_log_query(NULL, qp, reply, sizeof(reply));
    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 1, "gap page 1 emitted");
    CHECK(strstr(m_last_log_chunk, "\"n\":5") != NULL, "gap page 1 has 5 pre-gap buckets");
    CHECK(strstr(m_last_log_chunk, "\"done\":false") != NULL, "gap page 1 done=false");
    CHECK(strstr(m_last_log_chunk, "\"cursor_next\":405") != NULL, "gap page 1 cursor_next=405");

    /* Page 2 with cursor=405 returns post-gap 5 buckets with first_idx=405, done=true */
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"GAP77\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"t1s\",\"target_points\":500,\"cursor\":405}", sid);
    m_op_log_query(NULL, qp, reply, sizeof(reply));
    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 1, "gap page 2 emitted");
    CHECK(strstr(m_last_log_chunk, "\"first_idx\":405") != NULL, "gap page 2 starts at first_idx=405");
    CHECK(strstr(m_last_log_chunk, "\"n\":5") != NULL, "gap page 2 has 5 post-gap buckets");
    CHECK(strstr(m_last_log_chunk, "\"done\":true") != NULL, "gap page 2 done=true");

    /* Legacy raw-only session fallback: inject a session with ONLY .mlog (tiers_mask=1) */
    mock_vfile_t *vf = mock_vf_find("sd:/meter_logs/GAP77/legacy01.mlog", 1);
    CHECK(vf != NULL, "legacy vfile created");
    mlog_file_hdr_t lhdr;
    memset(&lhdr, 0, sizeof(lhdr));
    lhdr.magic = MLOG_MAGIC; lhdr.version = MLOG_VERSION;
    lhdr.hdr_size = sizeof(lhdr); lhdr.n_channels = 2u; lhdr.rec_size = 20u;
    memcpy(vf->data, &lhdr, sizeof(lhdr));
    vf->len = sizeof(lhdr);
    for (uint32_t i = 0; i < 10u; i++) {
        meter_sample_t smp = { .ts_us = 1000000ull + i * 100000ull, .seq = i, .values = {5000000, 100000} };
        vf->len += meter_log_pack_sample(vf->data + vf->len, &smp, 2u);
    }
    meter_log_session_t *lse = &s_um.logger.sessions[s_um.logger.n_sessions++];
    memset(lse, 0, sizeof(*lse));
    snprintf(lse->serial, sizeof(lse->serial), "GAP77");
    snprintf(lse->session_id, sizeof(lse->session_id), "legacy01");
    snprintf(lse->path, sizeof(lse->path), "sd:/meter_logs/GAP77/legacy01.mlog");
    lse->on_sd = 1u; lse->tiers_mask = MLOG_TIER_BIT_RAW; lse->n_channels = 2u;

    m_log_chunks = 0;
    m_op_log_query(NULL,
                   "{\"serial\":\"GAP77\",\"session_id\":\"legacy01\",\"source\":\"sd\",\"tier\":\"auto\"}",
                   reply, sizeof(reply));
    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 1 && strstr(m_last_log_chunk, "\"tier\":\"raw\"") != NULL &&
          strstr(m_last_log_chunk, "\"n\":10") != NULL,
          "legacy raw-only session falls back cleanly to .mlog");

    pex_main(NULL, PEX_APP_STOP, NULL);
    m_psram_enabled = 0;
    mock_sd_reset();
}

static void test_supersede_fmt2_and_raw_ram_tail_seam(void) {
    m_now_ms = 40000u;
    m_cfg_len = 0u; m_cfg_file[0] = '\0';
    m_sd_present = 1;
    m_psram_enabled = 1;
    m_log_chunks = 0;
    mock_sd_reset();

    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    pump_ticks(4, 20u);

    fake_drv_t drv;
    memset(&drv, 0, sizeof(drv));
    meter_desc_t desc = make_desc("SUP99", 0u);
    const meter_coord_vtable_t *vt = meter_coord_api();
    int id = vt->dev_register(&desc, fake_drv_ctrl, &drv);
    CHECK(id > 0, "meter registered for supersede/seam test");
    pump_ticks(2, 20u);

    meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, (uint32_t)id);
    char sid[32];
    snprintf(sid, sizeof(sid), "%s", st->session_id);

    /* Push 100 samples at 100 Hz and flush to SD .mlog */
    for (uint32_t i = 0; i < 100u; i++) {
        meter_sample_t smp = { .ts_us = 1000000ull + i * 10000ull, .seq = i,
                               .values = {5000000 + (int32_t)i * 100, 200000} };
        vt->ingest_samples((uint32_t)id, &smp, 1u);
    }
    m_now_ms += 2500u;
    pump_ticks(24, 100u);
    CHECK(st->sd_bytes_written > 0u, "100 samples flushed to .mlog");

    /* Push 15 MORE samples that stay unflushed in ram_ring (NOT yet on SD!) */
    for (uint32_t i = 100u; i < 115u; i++) {
        meter_sample_t smp = { .ts_us = 1000000ull + i * 10000ull, .seq = i,
                               .values = {5000000 + (int32_t)i * 100, 200000} };
        vt->ingest_samples((uint32_t)id, &smp, 1u);
    }

    /* 1. Raw SD query with fmt: 2 must return fmt: 2 AND seamlessly merge the 15 unflushed RAM tail samples! */
    char qp[256], reply[512];
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"SUP99\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"raw\","
             "\"fmt\":2,\"max_points\":200,\"cursor\":60}", sid);
    int rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"pending\":true") != NULL, "fmt:2 SD raw query queued");
    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 1, "fmt:2 SD raw chunk emitted");
    CHECK(strstr(m_last_log_chunk, "\"fmt\":2") != NULL, "raw query returned fmt: 2");
    CHECK(strstr(m_last_log_chunk, "\"seq0\":60") != NULL, "fmt:2 seq0 == 60");
    /* 40 disk samples (60..99) + 15 RAM tail samples (100..114) = 55 total samples! */
    int64_t got_n = 0, t_end_got = 0;
    CHECK(pex_json_int(m_last_log_chunk, "n", &got_n) && got_n == 55,
          "SD EOF seamlessly merged 15 unflushed RAM tail samples (40+15=55)");
    CHECK(pex_json_int(m_last_log_chunk, "t_end_us", &t_end_got) &&
          t_end_got == (int64_t)(1000000ull + 114ull * 10000ull),
          "merged raw query reaches very latest live sample timestamp");
    /* Decode fmt:2 payload byte-for-byte to verify continuity across SD->RAM seam */
    char b64_f2[1400];
    CHECK(pex_json_str(m_last_log_chunk, "b64", b64_f2, sizeof(b64_f2)) == 1, "fmt:2 b64 present");
    uint8_t raw_f2[1024];
    size_t rlen_f2 = test_b64_decode(b64_f2, raw_f2, sizeof(raw_f2));
    CHECK(rlen_f2 == 55u * 10u, "fmt:2 decoded length == 55 * (2 + 4*2)");
    /* Sample 40 in frame is seq 100 (first RAM tail sample!): dt=10000, VBUS=5010000 */
    CHECK(t_rd_u16(raw_f2 + 40u * 10u) == 10000u, "fmt:2 seam sample dt_us == 10000");
    CHECK((int32_t)t_rd_u32(raw_f2 + 40u * 10u + 2u) == 5010000, "fmt:2 seam sample VBUS exact");
    CHECK((int32_t)t_rd_u32(raw_f2 + 54u * 10u + 2u) == 5011400, "fmt:2 final RAM tail VBUS exact");

    /* 2. Superseding queued query: Q1 queued -> Q2 (supersede=true) cancels Q1 immediately */
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"SUP99\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"raw\"}", sid);
    m_op_log_query(NULL, qp, reply, sizeof(reply));
    int64_t q1 = 0, q2 = 0;
    pex_json_int(reply, "query_id", &q1);

    /* Non-superseding request while busy returns busy error */
    rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
    CHECK(strstr(reply, "\"error\":\"busy\"") != NULL, "supersede=false returns busy");

    snprintf(qp, sizeof(qp),
             "{\"serial\":\"SUP99\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"raw\","
             "\"cursor\":85,\"max_points\":50,\"supersede\":true}", sid);
    m_op_log_query(NULL, qp, reply, sizeof(reply));
    pex_json_int(reply, "query_id", &q2);
    CHECK(q2 > q1, "superseding query got fresh query_id");
    CHECK(m_log_chunks == 1 && strstr(m_last_log_chunk, "\"cancelled\":true") != NULL,
          "queued Q1 immediately emitted cancelled:true");
    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 2 && strstr(m_last_log_chunk, "\"done\":true") != NULL &&
          strstr(m_last_log_chunk, "\"cancelled\"") == NULL,
          "Q2 ran and completed cleanly");

    /* 3. Superseding mid-flight SD op + overwriting waiting qjob_next: ZERO FD leaks! */
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"SUP99\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"raw\",\"supersede\":true}", sid);
    m_op_log_query(NULL, qp, reply, sizeof(reply));
    int64_t q3 = 0, q4 = 0, q5 = 0;
    pex_json_int(reply, "query_id", &q3);
    /* Start Q3 so OPEN is mid-flight */
    m_tick_cb(NULL);
    CHECK(s_um.qjob.state == QJOB_MLOG_OPEN, "Q3 OPEN is mid-flight");

    /* Send Q4 (supersede=true) -> parks in qjob_next, sets cancel_pending */
    m_op_log_query(NULL, qp, reply, sizeof(reply));
    pex_json_int(reply, "query_id", &q4);
    CHECK(s_um.qjob.cancel_pending == 1u && s_um.qjob_next.valid == 1u, "Q4 staged in qjob_next");

    /* Send Q5 (supersede=true) -> cancels Q4 immediately and replaces qjob_next */
    m_op_log_query(NULL, qp, reply, sizeof(reply));
    pex_json_int(reply, "query_id", &q5);
    CHECK(m_log_chunks == 1 && strstr(m_last_log_chunk, "\"cancelled\":true") != NULL,
          "Q4 cancelled when Q5 replaced qjob_next");

    /* Complete Q3's mid-flight OPEN callback -> must close Q3's newly opened fd, cancel Q3, promote Q5! */
    mock_sd_pump_one();
    CHECK(m_log_chunks == 2 && strstr(m_last_log_chunk, "\"cancelled\":true") != NULL,
          "mid-flight Q3 cancelled cleanly on callback");
    CHECK(s_um.qjob.query_id == (uint32_t)q5, "Q5 promoted into active qjob");
    CHECK(mock_open_fd_count() == 0, "ZERO leaked SD FDs after cancelling mid-flight OPEN");

    pump_ticks(32, 20u);
    CHECK(m_log_chunks == 3 && strstr(m_last_log_chunk, "\"cancelled\"") == NULL,
          "Q5 completed and emitted data");
    CHECK(mock_open_fd_count() == 0, "ZERO open FDs after Q5 finishes");

    pex_main(NULL, PEX_APP_STOP, NULL);
    m_psram_enabled = 0;
    mock_sd_reset();
}

static void test_1000sps_concurrent_query_zero_drop(void) {
    m_now_ms = 50000u;
    m_cfg_len = 0u; m_cfg_file[0] = '\0';
    m_sd_present = 1;
    m_psram_enabled = 1;
    m_log_chunks = 0;
    mock_sd_reset();

    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    pump_ticks(4, 20u);

    fake_drv_t drv;
    memset(&drv, 0, sizeof(drv));
    meter_desc_t desc = make_desc("FAST1K", 0u);
    const meter_coord_vtable_t *vt = meter_coord_api();
    int id = vt->dev_register(&desc, fake_drv_ctrl, &drv);
    CHECK(id > 0, "1000 SPS meter registered");
    pump_ticks(2, 20u);
    vt->update_state((uint32_t)id, 1u, 1000u, 0u, 0, 0);

    meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, (uint32_t)id);
    char sid[32];
    snprintf(sid, sizeof(sid), "%s", st->session_id);

    /* Record 2 seconds (2000 samples at 1000 SPS) while pumping ticks */
    uint32_t seq = 0u;
    for (int t = 0; t < 100; t++) {
        for (int k = 0; k < 20; k++) {
            meter_sample_t smp = { .ts_us = 10000000ull + (uint64_t)seq * 1000ull, .seq = seq,
                                   .values = {5000000, 1000000} };
            vt->ingest_samples((uint32_t)id, &smp, 1u);
            seq++;
        }
        m_now_ms += 20u;
        m_tick_cb(NULL);
        while (mock_sd_pump_one()) {}
    }

    /* Now stream 3 MORE seconds (3000 samples at 1000 SPS) concurrently with repeated
     * SD rollup & raw queries! Must drop ZERO samples! */
    char qp[256], reply[512];
    int queries_issued = 0;
    m_log_chunks = 0;
    for (int t = 0; t < 150; t++) {
        for (int k = 0; k < 20; k++) {
            meter_sample_t smp = { .ts_us = 10000000ull + (uint64_t)seq * 1000ull, .seq = seq,
                                   .values = {5000000 + (int32_t)(seq % 50u), 1000000} };
            vt->ingest_samples((uint32_t)id, &smp, 1u);
            seq++;
        }
        if (t % 30 == 10 && s_um.qjob.state == QJOB_IDLE) {
            snprintf(qp, sizeof(qp),
                     "{\"serial\":\"FAST1K\",\"session_id\":\"%s\",\"source\":\"sd\",\"tier\":\"%s\"}",
                     sid, (queries_issued % 2 == 0) ? "t100ms" : "raw");
            int rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
            if (rc > 0 && strstr(reply, "\"pending\":true") != NULL) { queries_issued++; }
        }
        m_now_ms += 20u;
        m_tick_cb(NULL);
        while (mock_sd_pump_one()) {}
    }
    pump_ticks(32, 20u);

    CHECK(s_um.logger.sd_drops == 0u, "1000 SPS concurrent SD queries dropped ZERO samples");
    CHECK(queries_issued >= 3 && m_log_chunks == queries_issued,
          "all concurrent 1000 SPS rollup & raw queries completed cleanly");

    pex_main(NULL, PEX_APP_STOP, NULL);
    m_psram_enabled = 0;
    mock_sd_reset();
}

static void test_desc_order_psram_raw_and_fmt4_fold_stride(void) {
    m_now_ms = 80000u;
    m_cfg_len = 0u; m_cfg_file[0] = '\0';
    m_sd_present = 1;
    m_psram_enabled = 1;
    m_log_chunks = 0;
    mock_sd_reset();

    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    pump_ticks(4, 20u);

    fake_drv_t drv;
    memset(&drv, 0, sizeof(drv));
    meter_desc_t desc = make_desc("DESC10", 0u);
    const meter_coord_vtable_t *vt = meter_coord_api();
    int id = vt->dev_register(&desc, fake_drv_ctrl, &drv);
    CHECK(id > 0, "desc test meter registered");
    pump_ticks(2, 20u);
    vt->update_state((uint32_t)id, 1u, 10u, 0u, 0, 0);

    meter_log_stream_t *st = meter_log_stream_find(&s_um.logger, (uint32_t)id);
    char sid[32];
    snprintf(sid, sizeof(sid), "%s", st->session_id);

    /* Feed 240 samples at 10 SPS (24 s, dt = 100,000 us > 65,534 us!) */
    for (uint32_t i = 0; i < 240u; i++) {
        meter_sample_t smp = {
            .ts_us = 10000000ull + (uint64_t)i * 100000ull,
            .seq = i,
            .values = {5000000 + (int32_t)i * 1000, 1000000},
        };
        vt->ingest_samples((uint32_t)id, &smp, 1u);
    }
    pump_ticks(64, 20u);

    /* 1. RAM raw query with fmt=2, max_frame=3000, order="desc" at 10 SPS:
     *    - MUST auto-fallback from fmt:2 to fmt:1 (NEVER degenerate to n=1!)
     *    - MUST pack > 50 points in 1 frame using PSRAM wire buffer
     *    - Page 0 MUST return the NEWEST samples (ending at seq 239), sorted ascending! */
    char qp[300], reply[3840];
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"DESC10\",\"session_id\":\"%s\",\"source\":\"ram\",\"tier\":\"raw\","
             "\"fmt\":2,\"order\":\"desc\",\"max_points\":240,\"max_frame\":3000,\"cursor\":0}", sid);
    int rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
    CHECK(rc > 0, "RAM desc raw query succeeded");
    CHECK(strstr(reply, "\"fmt\":1") != NULL, "10 SPS fmt:2 auto-upgraded to fmt:1");
    CHECK(strstr(reply, "\"order\":\"desc\"") != NULL, "RAM desc reply echoes order:desc");
    int64_t n0 = 0, cnext0 = 0;
    CHECK(pex_json_int(reply, "n", &n0) && n0 >= 80, "PSRAM RAM raw packs >= 80 2-ch pts in 3000B frame");
    CHECK(pex_json_int(reply, "cursor_next", &cnext0) && cnext0 == n0, "desc cursor_next == n0");
    char b64_0[3456];
    CHECK(pex_json_str(reply, "b64", b64_0, sizeof(b64_0)) == 1, "page 0 b64 present");
    uint8_t raw0[2560];
    size_t rlen0 = test_b64_decode(b64_0, raw0, sizeof(raw0));
    CHECK(rlen0 == (size_t)n0 * 20u, "page 0 decoded length exact");
    uint32_t first_seq0 = t_rd_u32(raw0 + 8u);
    uint32_t last_seq0 = t_rd_u32(raw0 + (size_t)(n0 - 1) * 20u + 8u);
    CHECK(last_seq0 == 239u, "page 0 ends at newest sample seq=239");
    CHECK(first_seq0 == (uint32_t)(240 - n0), "page 0 starts at 240 - n0 (ascending inside page)");

    /* Page 1 continues leftward right before page 0 */
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"DESC10\",\"session_id\":\"%s\",\"source\":\"ram\",\"tier\":\"raw\","
             "\"fmt\":2,\"order\":\"desc\",\"max_points\":240,\"max_frame\":3000,\"cursor\":%lld}",
             sid, (long long)cnext0);
    rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
    CHECK(rc > 0, "RAM desc page 1 succeeded");
    int64_t n1 = 0;
    CHECK(pex_json_int(reply, "n", &n1) && n1 > 0, "RAM desc page 1 non-empty");
    CHECK(pex_json_str(reply, "b64", b64_0, sizeof(b64_0)) == 1, "page 1 b64 present");
    test_b64_decode(b64_0, raw0, sizeof(raw0));
    uint32_t last_seq1 = t_rd_u32(raw0 + (size_t)(n1 - 1) * 20u + 8u);
    CHECK(last_seq1 + 1u == first_seq0, "page 1 seamlessly precedes page 0");

    /* 2. SD t1s rollup with target_points=8 (fold_stride=3) & order="desc":
     *    - MUST emit wire byte stride (15) separately from fold_stride (3)! */
    m_log_chunks = 0;
    snprintf(qp, sizeof(qp),
             "{\"serial\":\"DESC10\",\"session_id\":\"%s\",\"tier\":\"t1s\","
             "\"target_points\":8,\"order\":\"desc\",\"max_frame\":2048}", sid);
    rc = m_op_log_query(NULL, qp, reply, sizeof(reply));
    const char *src_json = reply;
    if (strstr(reply, "\"pending\":true") != NULL) {
        pump_ticks(32, 20u);
        CHECK(m_log_chunks == 1, "async t1s desc chunk emitted");
        src_json = m_last_log_chunk;
    }
    int64_t wire_stride = 0, fold_stride = 0;
    CHECK(pex_json_int(src_json, "stride", &wire_stride) && wire_stride == 15,
          "fmt:4 stride is wire record size (3 + 2*2 + 4*2 = 15)");
    CHECK(pex_json_int(src_json, "fold_stride", &fold_stride) && fold_stride >= 3,
          "fmt:4 fold_stride reports time-folding factor >= 3");
    CHECK(strstr(src_json, "\"order\":\"desc\"") != NULL, "fmt:4 echoes order:desc");

    pex_main(NULL, PEX_APP_STOP, NULL);
    m_psram_enabled = 0;
    mock_sd_reset();
}

static void test_dynamic_pex_ui_and_adv_hub(void) {
    m_now_ms = 90000u;
    m_cfg_len = 0u; m_cfg_file[0] = '\0';
    m_sd_present = 0;
    m_fs_enabled = 1;
    m_ui_enabled = 1;
    mock_sd_reset();
    mock_lfs_reset();
    mock_ui_reset();

    /* 1. Without usb_meter_adv/index.js(.gz), falls back to legacy usb_meter hub UI */
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    CHECK(mock_ui_count() == 1, "fallback registers 1 hub UI");
    const mock_ui_reg_t *hub = mock_ui_find("usb_meter");
    CHECK(hub != NULL && strcmp(hub->title, "USB Meters") == 0 &&
          strcmp(hub->entry, "js/pexui/usb_meter/index.js") == 0,
          "fallback hub UI matches legacy UM_UI_*");
    CHECK(mock_open_fd_count() == 0, "no leaked fds after hub file probe");
    pex_main(NULL, PEX_APP_STOP, NULL);
    CHECK(mock_ui_count() == 0, "PEX_APP_STOP unregisters fallback hub UI");

    /* 2. With usb_meter_adv/index.js.gz present, registers lightweight usb_meter_adv hub */
    mock_lfs_reset();
    mock_ui_reset();
    mock_lfs_add("lfs:/js/pexui/usb_meter_adv/index.js.gz");
    mock_lfs_add("lfs:/js/pexui/usb_meter_km003c/index.js.gz");
    mock_lfs_add("lfs:/js/pexui/usb_meter_km001/index.js");
    mock_lfs_add("lfs:/js/pexui/usb_meter_fnirsi_fnb58/index.js.gz");

    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    CHECK(mock_ui_count() == 1, "adv hub registers 1 UI on start");
    hub = mock_ui_find("usb_meter_adv");
    CHECK(hub != NULL && strcmp(hub->title, "USB Meters (Advanced)") == 0 &&
          strcmp(hub->entry, "js/pexui/usb_meter_adv/index.js") == 0,
          "adv hub UI registered via .gz detection");
    CHECK(mock_ui_find("usb_meter") == NULL, "legacy hub UI not registered when adv exists");

    /* 3. Attach first KM003C -> registers usb_meter_km003c and exposes pex_ui in status */
    fake_drv_t d1, d2, d3, d4;
    memset(&d1, 0, sizeof(d1)); memset(&d2, 0, sizeof(d2));
    memset(&d3, 0, sizeof(d3)); memset(&d4, 0, sizeof(d4));
    const meter_coord_vtable_t *vt = meter_coord_api();
    meter_desc_t km1 = make_desc("KM3_01", 0u);
    int id1 = vt->dev_register(&km1, fake_drv_ctrl, &d1);
    CHECK(id1 > 0, "first KM003C registered");
    const mock_ui_reg_t *km_ui = mock_ui_find("usb_meter_km003c");
    CHECK(km_ui != NULL && strcmp(km_ui->title, "KM003C") == 0 &&
          strcmp(km_ui->entry, "js/pexui/usb_meter_km003c/index.js") == 0,
          "KM003C per-driver UI registered via .js.gz");

    char reply[2048];
    int rc = m_op_status(NULL, "{}", reply, sizeof(reply));
    CHECK(rc > 0 && strstr(reply, "\"pex_ui\":\"usb_meter_km003c\"") != NULL,
          "usb_meter.status includes pex_ui on meter object");

    /* 4. Attach second KM003C -> does NOT call pex_ui_register again */
    int reg_calls_before = m_ui_reg_calls;
    meter_desc_t km2 = make_desc("KM3_02", 0u);
    km2.usb_handle = 0x0102u;
    int id2 = vt->dev_register(&km2, fake_drv_ctrl, &d2);
    CHECK(id2 > 0 && m_ui_reg_calls == reg_calls_before,
          "second KM003C does not duplicate pex_ui_register");

    /* 5. Detach first KM003C -> UI stays registered while second KM003C is active */
    vt->dev_unregister((uint32_t)id1, METER_DETACH_UNPLUG);
    CHECK(mock_ui_find("usb_meter_km003c") != NULL,
          "KM003C UI stays registered while another KM003C remains");

    /* 6. Detach second KM003C -> UI unregisters */
    vt->dev_unregister((uint32_t)id2, METER_DETACH_UNPLUG);
    CHECK(mock_ui_find("usb_meter_km003c") == NULL,
          "KM003C UI unregistered when last KM003C detaches");

    /* 7. Attach KM001 (uncompressed .js) + generic driver + driver without UI file */
    meter_desc_t m_km001 = make_desc("KM1_01", 0u);
    snprintf(m_km001.driver_name, sizeof(m_km001.driver_name), "km001");
    snprintf(m_km001.model, sizeof(m_km001.model), "KM001C");
    int id3 = vt->dev_register(&m_km001, fake_drv_ctrl, &d3);
    CHECK(id3 > 0, "KM001 registered");
    const mock_ui_reg_t *km001_ui = mock_ui_find("usb_meter_km001");
    CHECK(km001_ui != NULL && strcmp(km001_ui->title, "KM001") == 0 &&
          strcmp(km001_ui->entry, "js/pexui/usb_meter_km001/index.js") == 0,
          "KM001 per-driver UI registered via uncompressed .js");

    meter_desc_t m_gen = make_desc("FNB_01", 0u);
    snprintf(m_gen.driver_name, sizeof(m_gen.driver_name), "fnirsi_fnb58");
    snprintf(m_gen.model, sizeof(m_gen.model), "FNB58");
    int id4 = vt->dev_register(&m_gen, fake_drv_ctrl, &d4);
    CHECK(id4 > 0, "generic driver meter registered");
    const mock_ui_reg_t *gen_ui = mock_ui_find("usb_meter_fnirsi_fnb58");
    CHECK(gen_ui != NULL && strcmp(gen_ui->title, "USB Meter (fnirsi_fnb58)") == 0 &&
          strcmp(gen_ui->entry, "js/pexui/usb_meter_fnirsi_fnb58/index.js") == 0,
          "generic alphanumeric/underscore driver UI spec works");

    /* Driver with missing UI file does not register and omits pex_ui */
    meter_desc_t m_nofile = make_desc("NOUI_1", 0u);
    snprintf(m_nofile.driver_name, sizeof(m_nofile.driver_name), "other_drv");
    int id5 = vt->dev_register(&m_nofile, fake_drv_ctrl, &d1);
    CHECK(id5 > 0 && mock_ui_find("usb_meter_other_drv") == NULL,
          "missing UI file skips pex_ui_register");

    /* Invalid driver name rejected by um_driver_ui_spec */
    char tid[32], ttitle[49], tentry[64];
    CHECK(um_driver_ui_spec("../bad", tid, sizeof(tid), ttitle, sizeof(ttitle), tentry, sizeof(tentry)) == 0,
          "invalid driver name with path traversal rejected");
    CHECK(um_driver_ui_spec("", tid, sizeof(tid), ttitle, sizeof(ttitle), tentry, sizeof(tentry)) == 0,
          "empty driver name rejected");

    /* 8. PEX_APP_STOP / PEX_DEINIT unregisters ALL tracked device UIs AND hub UI */
    CHECK(mock_ui_count() == 3, "3 UIs active before stop (adv hub + km001 + fnirsi_fnb58)");
    pex_main(NULL, PEX_APP_STOP, NULL);
    CHECK(mock_ui_count() == 0, "PEX_APP_STOP unregisters all device UIs and adv hub UI");
    CHECK(mock_open_fd_count() == 0, "zero leaked fds after full dynamic UI lifecycle");

    mock_lfs_reset();
    mock_ui_reset();
}

static void test_multi_client_subscribe_isolation(void) {
    m_now_ms = 1000u;
    mock_sd_reset();
    mock_lfs_reset();
    mock_ui_reset();
    pex_main(NULL, PEX_APP_RUN, NULL);

    char rep[256];
    /* Two devices subscribe with distinct client_ids (e.g. Fold + iPhone) */
    int r1 = op_subscribe(NULL,
                          "{\"client_id\":\"fold_1\",\"serial\":\"KM003C_1\",\"max_sps\":50,\"batch_hz\":15,\"pd\":true,\"ttl_ms\":30000}",
                          rep, sizeof(rep));
    CHECK(r1 > 0 && strstr(rep, "\"subscribed\":true") != NULL, "fold client subscribed");

    int r2 = op_subscribe(NULL,
                          "{\"client_id\":\"iphone_2\",\"serial\":\"KM003C_1\",\"max_sps\":10,\"batch_hz\":10,\"pd\":false,\"ttl_ms\":30000}",
                          rep, sizeof(rep));
    CHECK(r2 > 0 && strstr(rep, "\"subscribed\":true") != NULL, "iphone client subscribed alongside fold");
    CHECK(s_um.sub.active == 1u && s_um.sub.max_sps == 50u && s_um.sub.want_pd == 1u,
          "effective subscription takes max_sps and OR(pd) across active clients");

    /* iPhone/Android switches tab or closes -> sends ttl_ms: 0 for iphone_2 ONLY */
    int r3 = op_subscribe(NULL,
                          "{\"client_id\":\"iphone_2\",\"ttl_ms\":0}",
                          rep, sizeof(rep));
    CHECK(r3 > 0 && strstr(rep, "\"subscribed\":true") != NULL,
          "unsubscribing iphone_2 MUST keep fold_1 streaming without interruption");
    CHECK(s_um.sub.active == 1u && s_um.sub.max_sps == 50u && s_um.sub.want_pd == 1u,
          "fold_1 rate and PD preference remain intact after iphone_2 unsubscribes");

    /* Legacy client without client_id sending ttl_ms: 0 must NOT cancel fold_1 either */
    int r4 = op_subscribe(NULL, "{\"ttl_ms\":0}", rep, sizeof(rep));
    CHECK(r4 > 0 && strstr(rep, "\"subscribed\":true") != NULL && s_um.sub.active == 1u,
          "legacy unsubscribe without client_id does not disturb named clients");

    /* Unsubscribing the last active client (fold_1) cleanly stops emits */
    int r5 = op_subscribe(NULL,
                          "{\"client_id\":\"fold_1\",\"ttl_ms\":0}",
                          rep, sizeof(rep));
    CHECK(r5 > 0 && strstr(rep, "\"subscribed\":false") != NULL && s_um.sub.active == 0u,
          "unsubscribing last client sets effective subscribed=false");

    /* Individual TTL expiry keeps non-expired client active */
    m_now_ms = 1000u;
    op_subscribe(NULL, "{\"client_id\":\"short_c\",\"ttl_ms\":5000}", rep, sizeof(rep));
    op_subscribe(NULL, "{\"client_id\":\"long_c\",\"ttl_ms\":20000}", rep, sizeof(rep));
    m_now_ms = 7000u; /* short_c expired, long_c still valid */
    recompute_effective_sub(m_now_ms);
    CHECK(s_um.sub.active == 1u, "expiring one client keeps other active client subscribed");
    m_now_ms = 22000u; /* both expired */
    recompute_effective_sub(m_now_ms);
    CHECK(s_um.sub.active == 0u, "all clients expired stops effective subscription");

    pex_main(NULL, PEX_APP_STOP, NULL);
}

int main(void) {
    test_auto_log_auto_starts_and_respects_manual_stop();
    test_default_sps_persist_and_roster_dirty_and_on_alias();
    test_async_mpd_fields_and_live_priority_yield();
    test_mrol_status_sessions_auto_tier_and_fmt4();
    test_mrol_pause_gap_gt255_and_legacy_fallback();
    test_supersede_fmt2_and_raw_ram_tail_seam();
    test_1000sps_concurrent_query_zero_drop();
    test_desc_order_psram_raw_and_fmt4_fold_stride();
    test_dynamic_pex_ui_and_adv_hub();
    test_multi_client_subscribe_isolation();
    printf("usb_meter host tests: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}

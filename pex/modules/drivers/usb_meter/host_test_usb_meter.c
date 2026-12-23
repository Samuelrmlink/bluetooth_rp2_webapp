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
#define PEX_WEAK_IMPORT(sym)
#define PEX_META_STR(k, v)
#define PEX_EXPORT(fn)
#define PEX_PTR_TABLE
#define pex_avail(sym)   0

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
static pex_bus_op_fn m_op_log_query = NULL;
static pex_bus_op_fn m_op_pd_query = NULL;

static int  m_emitted_roster = 0;
static char m_last_pd_chunk[1536];
static char m_last_log_chunk[1536];
static int  m_pd_chunks = 0;
static int  m_log_chunks = 0;

/* Mock LFS config persistence + async SD virtual files */
static char   m_cfg_file[512];
static size_t m_cfg_len = 0;
static int    m_sd_present = 0;

typedef struct {
    int       used;
    char      path[128];
    uint8_t  *data;
    size_t    len;
    size_t    cap;
} mock_vfile_t;
static mock_vfile_t m_vfiles[8];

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
static mock_sd_cb_t m_sd_q[16];
static int m_sd_qh = 0, m_sd_qt = 0;
static int m_sd_writes_seen = 0;
static int m_sd_reads_seen = 0;
static char m_sd_op_log[64];
static int m_sd_op_log_n = 0;

static void mock_sd_reset(void) {
    for (int i = 0; i < 8; i++) {
        free(m_vfiles[i].data);
        memset(&m_vfiles[i], 0, sizeof(m_vfiles[i]));
        memset(&m_fds[i], 0, sizeof(m_fds[i]));
    }
    m_sd_qh = m_sd_qt = 0;
    m_sd_writes_seen = 0;
    m_sd_reads_seen = 0;
    m_sd_op_log_n = 0;
    m_sd_op_log[0] = '\0';
}

static void mock_sd_push_cb(pex_fs_cb cb, void *arg, int rc) {
    m_sd_q[m_sd_qt % 16].active = 1;
    m_sd_q[m_sd_qt % 16].cb = cb;
    m_sd_q[m_sd_qt % 16].arg = arg;
    m_sd_q[m_sd_qt % 16].rc = rc;
    m_sd_qt++;
}

static int mock_sd_pump_one(void) {
    if (m_sd_qh == m_sd_qt) { return 0; }
    mock_sd_cb_t item = m_sd_q[m_sd_qh % 16];
    m_sd_qh++;
    if (item.active && item.cb) { item.cb(item.arg, item.rc); }
    return 1;
}

static mock_vfile_t *mock_vf_find(const char *path, int create) {
    for (int i = 0; i < 8; i++) {
        if (m_vfiles[i].used && strcmp(m_vfiles[i].path, path) == 0) { return &m_vfiles[i]; }
    }
    if (!create) { return NULL; }
    for (int i = 0; i < 8; i++) {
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
static int      pex_psram_info(pex_psram_info_t *o) { memset(o, 0, sizeof(*o)); return PEX_OK; }
static void    *pex_psram_alloc(size_t n) { (void)n; return NULL; }
static void     pex_psram_free(void *p) { (void)p; }
static int pex_sched_every(uint32_t ms, pex_task_fn fn, void *arg) { (void)ms; (void)arg; m_tick_cb = fn; return 1; }
static void pex_sched_cancel(int id) { (void)id; m_tick_cb = NULL; }
static int pex_bus_op(const char *name, pex_bus_op_fn fn, void *arg) {
    (void)arg;
    if (strcmp(name, "usb_meter.status") == 0)     { m_op_status = fn; }
    if (strcmp(name, "usb_meter.control") == 0)    { m_op_control = fn; }
    if (strcmp(name, "usb_meter.log_config") == 0) { m_op_log_config = fn; }
    if (strcmp(name, "usb_meter.log_query") == 0)  { m_op_log_query = fn; }
    if (strcmp(name, "usb_meter.pd_query") == 0)   { m_op_pd_query = fn; }
    return PEX_OK;
}
static int pex_bus_emit(const char *t, const char *j) {
    if (strcmp(t, "usb_meter.roster") == 0) { m_emitted_roster++; }
    else if (strcmp(t, "usb_meter.pd_chunk") == 0) {
        m_pd_chunks++;
        snprintf(m_last_pd_chunk, sizeof(m_last_pd_chunk), "%s", j ? j : "");
    } else if (strcmp(t, "usb_meter.log_chunk") == 0) {
        m_log_chunks++;
        snprintf(m_last_log_chunk, sizeof(m_last_log_chunk), "%s", j ? j : "");
    }
    return PEX_OK;
}
static int pex_bus_call(const char *op, const char *p, char *r, size_t c) { (void)op; (void)p; (void)r; (void)c; return -1; }
static int pex_bus_mod_launch(const char *n, const char *a) { (void)n; (void)a; return PEX_OK; }
static int pex_bus_mod_stop(const char *n, int f) { (void)n; (void)f; return PEX_OK; }
static int pex_bus_mod_state(const char *n, char *o, size_t c) { (void)n; snprintf(o, c, "running"); return PEX_OK; }
static int pex_ui_register(const char *id, const char *t, const char *e) { (void)id; (void)t; (void)e; return PEX_OK; }
static int pex_ui_unregister(const char *id) { (void)id; return PEX_OK; }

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
    if (m_fds[fd].pos + n > vf->cap) { return PEX_ENOSPC; }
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

int main(void) {
    test_auto_log_auto_starts_and_respects_manual_stop();
    test_default_sps_persist_and_roster_dirty_and_on_alias();
    test_async_mpd_fields_and_live_priority_yield();
    printf("usb_meter host tests: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}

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
static pex_bus_op_fn m_op_control = NULL;
static pex_bus_op_fn m_op_log_config = NULL;

static uint32_t pex_ms(void) { return m_now_ms; }
static int64_t  pex_sys_time(void) { return 1750000000LL; }
static void    *pex_alloc_long(size_t n) { return malloc(n); }
static void     pex_free(void *p) { free(p); }
static int pex_sched_every(uint32_t ms, pex_task_fn fn, void *arg) { (void)ms; (void)arg; m_tick_cb = fn; return 1; }
static void pex_sched_cancel(int id) { (void)id; m_tick_cb = NULL; }
static int pex_bus_op(const char *name, pex_bus_op_fn fn, void *arg) {
    (void)arg;
    if (strcmp(name, "usb_meter.control") == 0)    { m_op_control = fn; }
    if (strcmp(name, "usb_meter.log_config") == 0) { m_op_log_config = fn; }
    return PEX_OK;
}
static int pex_bus_emit(const char *t, const char *j) { (void)t; (void)j; return PEX_OK; }
static int pex_bus_call(const char *op, const char *p, char *r, size_t c) { (void)op; (void)p; (void)r; (void)c; return -1; }
static int pex_bus_mod_launch(const char *n, const char *a) { (void)n; (void)a; return PEX_OK; }
static int pex_bus_mod_stop(const char *n, int f) { (void)n; (void)f; return PEX_OK; }
static int pex_bus_mod_state(const char *n, char *o, size_t c) { (void)n; snprintf(o, c, "running"); return PEX_OK; }
static int pex_ui_register(const char *id, const char *t, const char *e) { (void)id; (void)t; (void)e; return PEX_OK; }
static int pex_ui_unregister(const char *id) { (void)id; return PEX_OK; }

static int pex_fs_media(pex_fs_media_t *m) { memset(m, 0, sizeof(*m)); snprintf(m->sd_state, sizeof(m->sd_state), "none"); return PEX_OK; }
static int pex_fs_open(const char *p, int m, pex_fs_cb cb, void *a) { (void)p; (void)m; (void)cb; (void)a; return PEX_ENOENT; }
static int pex_fs_read(int fd, void *b, size_t n, pex_fs_cb cb, void *a) { (void)fd; (void)b; (void)n; (void)cb; (void)a; return -1; }
static int pex_fs_write(int fd, const void *b, size_t n, pex_fs_cb cb, void *a) { (void)fd; (void)b; (void)n; (void)cb; (void)a; return -1; }
static int pex_fs_seek(int fd, uint32_t p, pex_fs_cb cb, void *a) { (void)fd; (void)p; (void)cb; (void)a; return -1; }
static int32_t pex_fs_size(int fd) { (void)fd; return -1; }
static int pex_fs_close(int fd) { (void)fd; return 0; }
static int pex_fs_mkdir(const char *p, pex_fs_cb cb, void *a) { (void)p; (void)cb; (void)a; return -1; }
static int pex_fs_remove(const char *p, pex_fs_cb cb, void *a) { (void)p; (void)cb; (void)a; return -1; }
static int pex_fs_list(const char *d, pex_fs_list_cb cb, void *a) { (void)d; (void)cb; (void)a; return -1; }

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
    uint32_t last_start_arg0;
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
        vt->update_state(dev_id, 1u, 10u, 0u, 0, 0);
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
    d.rates[0] = 2u; d.rates[1] = 10u; d.n_rates = 2u;
    return d;
}

static void test_auto_log_auto_starts_and_respects_manual_stop(void) {
    m_now_ms = 1000u;
    pex_main(NULL, PEX_INIT, NULL);
    pex_main(NULL, PEX_APP_RUN, NULL);
    CHECK(s_um.logger.cfg.auto_log == 1u, "auto_log enabled by default");
    CHECK(m_tick_cb != NULL && m_op_control != NULL, "tick and control ops registered");

    /* 1. Register non-bootloader meter -> next tick must auto-start with default rate (arg0=0) */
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
    CHECK(drv.last_start_arg0 == 0u, "auto-start uses default/driver rate (arg0=0)");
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

int main(void) {
    test_auto_log_auto_starts_and_respects_manual_stop();
    printf("usb_meter host tests: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}

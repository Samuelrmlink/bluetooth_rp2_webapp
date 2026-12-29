/*
 * Host unit tests for pex/modules/mcumgr_ble (BLE MCUmgr SMP OTA central):
 *   - Scan, connect-by-name, quiet slot management, SMP char discovery & notify subscribe
 *   - Interactive SMP commands: echo, params, image list (multi-notify RX reassembly), test, confirm, reset
 *   - Autonomous file OTA from virtual sd:/ (on-board SHA-256, PEX_EBUSY retry, dropped-notify retransmit,
 *     post-upload image list -> test -> reset)
 *   - WebSocket streaming OTA (begin + multi-packet base64 chunks)
 *   - Clean teardown on PEX_APP_STOP
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pex.h"
#include "sha256.h"
#include "smp_cbor.h"

static int g_fail;
static void expect(int cond, const char *msg) {
    if (cond) { return; }
    fprintf(stderr, "FAIL (mcumgr_ble): %s\n", msg);
    g_fail++;
}

static uint32_t g_ms = 1000;

typedef struct {
    char name[32];
    pex_op_fn fn;
    void *arg;
} sim_op_t;
static sim_op_t g_ops[12];
static int g_nops;

typedef struct {
    char topic[32];
    char json[1200];
} sim_evt_t;
static sim_evt_t g_evts[64];
static int g_nevts;

typedef struct {
    int id;
    int kind;
    uint32_t period;
    uint32_t due;
    pex_task_fn fn;
    void *arg;
} sim_task_t;
static sim_task_t g_tasks[8];
static int g_next_tid = 1;

/* Virtual FS */
typedef struct {
    int used;
    char path[64];
    uint8_t data[4096];
    uint32_t size;
} mem_file_t;
static mem_file_t g_files[4];
typedef struct {
    int used;
    int fidx;
    uint32_t pos;
} fd_t;
static fd_t g_fds[4];

/* Simulated BLE GATT SMP target */
static const uint8_t PEER_ADDR[6] = { 0x88, 0x0F, 0x62, 0x3F, 0xCB, 0x75 };
static pex_bt_fn g_bt_fn;
static void *g_bt_arg;
static int g_bt_listen_active;
static int g_scanning;
static int g_quiet_held;
static int g_connected;
static int g_subscribed;
static int g_mtu = 247;

static struct {
    uint8_t  slot0_hash[32];
    uint8_t  slot1_hash[32];
    uint8_t  up_buf[4096];
    uint32_t up_off;
    uint32_t up_len;
    uint8_t  up_sha[32];
    int      have_up_sha;
    int      slot1_present;
    int      slot1_pending;
    int      slot1_confirmed;
    int      reset_count;
    int      drop_next_rsp;
    int      busy_next_write;
    int      split_next_notify;
    int      write_calls;
} g_smp;

static void emit_bt(int kind, int chr, int status, const uint8_t *data, uint16_t len) {
    if (!g_bt_listen_active || !g_bt_fn) { return; }
    pex_bt_event_t ev;
    memset(&ev, 0, sizeof ev);
    memcpy(ev.addr, PEER_ADDR, 6u);
    ev.kind = (uint8_t)kind;
    ev.chr = (int16_t)chr;
    ev.status = (int16_t)status;
    ev.len = len;
    ev.data = data;
    g_bt_fn(g_bt_arg, &ev);
}

static void smp_notify(uint8_t op, uint16_t grp, uint8_t seq, uint8_t id,
                       const uint8_t *cbor, size_t cbor_len) {
    uint8_t pkt[512];
    smp_hdr_t h = { op, 0u, (uint16_t)cbor_len, grp, seq, id };
    smp_hdr_encode(pkt, &h);
    if (cbor_len > 0u) { memcpy(pkt + 8u, cbor, cbor_len); }
    size_t total = 8u + cbor_len;
    if (g_smp.split_next_notify && total > 20u) {
        g_smp.split_next_notify = 0;
        emit_bt(PEX_BT_NOTIFY, 1, 0, pkt, 16u);
        emit_bt(PEX_BT_NOTIFY, 1, 0, pkt + 16u, (uint16_t)(total - 16u));
    } else {
        emit_bt(PEX_BT_NOTIFY, 1, 0, pkt, (uint16_t)total);
    }
}

/* Minimal CBOR key extractors for simulated SMP target */
static int find_cbor_uint(const uint8_t *p, size_t n, const char *key, uint32_t *out) {
    size_t kl = strlen(key);
    for (size_t i = 0; i + 1 + kl < n; i++) {
        if (p[i] == (uint8_t)(0x60u | kl) && memcmp(p + i + 1, key, kl) == 0) {
            size_t v = i + 1 + kl;
            if (v >= n) { return 0; }
            uint8_t b = p[v];
            if ((b >> 5) != 0u) { return 0; }
            uint8_t ai = b & 0x1Fu;
            if (ai < 24u) { *out = ai; return 1; }
            if (ai == 24u && v + 1 < n) { *out = p[v + 1]; return 1; }
            if (ai == 25u && v + 2 < n) { *out = ((uint32_t)p[v + 1] << 8) | p[v + 2]; return 1; }
            if (ai == 26u && v + 4 < n) {
                *out = ((uint32_t)p[v + 1] << 24) | ((uint32_t)p[v + 2] << 16) |
                       ((uint32_t)p[v + 3] << 8) | p[v + 4];
                return 1;
            }
        }
    }
    return 0;
}

static int find_cbor_bstr(const uint8_t *p, size_t n, const char *key, const uint8_t **ptr, size_t *len) {
    size_t kl = strlen(key);
    for (size_t i = 0; i + 1 + kl < n; i++) {
        if (p[i] == (uint8_t)(0x60u | kl) && memcmp(p + i + 1, key, kl) == 0) {
            size_t v = i + 1 + kl;
            if (v >= n) { return 0; }
            uint8_t b = p[v];
            if ((b >> 5) != 2u) { return 0; }
            uint8_t ai = b & 0x1Fu;
            size_t blen = 0, hdr = 1;
            if (ai < 24u) { blen = ai; }
            else if (ai == 24u && v + 1 < n) { blen = p[v + 1]; hdr = 2; }
            else if (ai == 25u && v + 2 < n) { blen = ((size_t)p[v + 1] << 8) | p[v + 2]; hdr = 3; }
            else { return 0; }
            if (v + hdr + blen <= n) {
                *ptr = p + v + hdr;
                *len = blen;
                return 1;
            }
        }
    }
    return 0;
}

static void smp_handle_req(const uint8_t *pkt, size_t len) {
    smp_hdr_t h;
    if (smp_hdr_decode(pkt, len, &h) < 0) { return; }
    const uint8_t *body = pkt + 8u;
    size_t blen = h.len;
    if (8u + blen > len) { return; }

    if (g_smp.drop_next_rsp) {
        g_smp.drop_next_rsp = 0;
        return; /* Simulate lost notification -> forces client retry */
    }

    uint8_t rsp[400];
    smp_cw_t w;
    smp_cw_init(&w, rsp, sizeof rsp);

    if (h.group == SMP_GRP_OS && h.id == SMP_OS_ECHO) {
        smp_cw_map(&w, 1u);
        smp_cw_tstr(&w, "r");
        smp_cw_tstr(&w, "hello-xiao");
        smp_notify(SMP_OP_WRITE_RSP, SMP_GRP_OS, h.seq, SMP_OS_ECHO, rsp, w.len);
        return;
    }
    if (h.group == SMP_GRP_OS && h.id == SMP_OS_PARAMS) {
        smp_cw_map(&w, 2u);
        smp_cw_tstr(&w, "buf_size"); smp_cw_uint(&w, 2475u);
        smp_cw_tstr(&w, "buf_count"); smp_cw_uint(&w, 4u);
        smp_notify(SMP_OP_READ_RSP, SMP_GRP_OS, h.seq, SMP_OS_PARAMS, rsp, w.len);
        return;
    }
    if (h.group == SMP_GRP_OS && h.id == SMP_OS_RESET) {
        g_smp.reset_count++;
        smp_cw_map(&w, 0u);
        smp_notify(SMP_OP_WRITE_RSP, SMP_GRP_OS, h.seq, SMP_OS_RESET, rsp, w.len);
        return;
    }
    if (h.group == SMP_GRP_IMG && h.id == SMP_IMG_STATE) {
        if (h.op == SMP_OP_WRITE) {
            for (size_t i = 0; i + 8 < blen; i++) {
                if (memcmp(body + i, "confirm", 7) == 0 && i + 7 < blen) {
                    if (body[i + 7] == 0xF5u) { g_smp.slot1_confirmed = 1; }
                    else if (body[i + 7] == 0xF4u) { g_smp.slot1_pending = 1; }
                }
            }
        }
        uint32_t nslots = g_smp.slot1_present ? 2u : 1u;
        smp_cw_map(&w, 1u);
        smp_cw_tstr(&w, "images");
        /* CBOR array of nslots */
        rsp[w.len++] = (uint8_t)(0x80u | nslots);
        /* Slot 0 */
        smp_cw_map(&w, 7u);
        smp_cw_tstr(&w, "image"); smp_cw_uint(&w, 0u);
        smp_cw_tstr(&w, "slot"); smp_cw_uint(&w, 0u);
        smp_cw_tstr(&w, "version"); smp_cw_tstr(&w, "1.0.0");
        smp_cw_tstr(&w, "hash"); smp_cw_bstr(&w, g_smp.slot0_hash, 32u);
        smp_cw_tstr(&w, "bootable"); smp_cw_bool(&w, 1);
        smp_cw_tstr(&w, "confirmed"); smp_cw_bool(&w, 1);
        smp_cw_tstr(&w, "active"); smp_cw_bool(&w, 1);
        if (g_smp.slot1_present) {
            smp_cw_map(&w, 8u);
            smp_cw_tstr(&w, "image"); smp_cw_uint(&w, 0u);
            smp_cw_tstr(&w, "slot"); smp_cw_uint(&w, 1u);
            smp_cw_tstr(&w, "version"); smp_cw_tstr(&w, "1.1.0");
            smp_cw_tstr(&w, "hash"); smp_cw_bstr(&w, g_smp.slot1_hash, 32u);
            smp_cw_tstr(&w, "bootable"); smp_cw_bool(&w, 1);
            smp_cw_tstr(&w, "pending"); smp_cw_bool(&w, g_smp.slot1_pending);
            smp_cw_tstr(&w, "confirmed"); smp_cw_bool(&w, g_smp.slot1_confirmed);
            smp_cw_tstr(&w, "active"); smp_cw_bool(&w, 0);
        }
        smp_notify(h.op == SMP_OP_WRITE ? SMP_OP_WRITE_RSP : SMP_OP_READ_RSP,
                   SMP_GRP_IMG, h.seq, SMP_IMG_STATE, rsp, w.len);
        return;
    }
    if (h.group == SMP_GRP_IMG && h.id == SMP_IMG_UPLOAD) {
        uint32_t off = 0, total = 0;
        const uint8_t *dptr = NULL, *sptr = NULL;
        size_t dlen = 0, slen = 0;
        find_cbor_uint(body, blen, "off", &off);
        if (off == 0u) {
            if (find_cbor_uint(body, blen, "len", &total)) { g_smp.up_len = total; }
            if (find_cbor_bstr(body, blen, "sha", &sptr, &slen) && slen == 32u) {
                memcpy(g_smp.up_sha, sptr, 32u);
                g_smp.have_up_sha = 1;
            }
            g_smp.up_off = 0u;
        }
        if (off == g_smp.up_off && find_cbor_bstr(body, blen, "data", &dptr, &dlen)) {
            if (off + dlen <= sizeof g_smp.up_buf) {
                memcpy(g_smp.up_buf + off, dptr, dlen);
                g_smp.up_off = off + (uint32_t)dlen;
            }
        }
        if (g_smp.up_len > 0u && g_smp.up_off >= g_smp.up_len) {
            g_smp.slot1_present = 1;
        }
        smp_cw_map(&w, 2u);
        smp_cw_tstr(&w, "rc"); smp_cw_uint(&w, 0u);
        smp_cw_tstr(&w, "off"); smp_cw_uint(&w, g_smp.up_off);
        smp_notify(SMP_OP_WRITE_RSP, SMP_GRP_IMG, h.seq, SMP_IMG_UPLOAD, rsp, w.len);
    }
}

/* ---- PEX Host API Stubs --------------------------------------------------- */
uint32_t pex_ms(void) { return g_ms; }
int pex_snprintf(char *dst, size_t cap, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); int r = vsnprintf(dst, cap, fmt, ap); va_end(ap); return r;
}
int pex_bus_op(const char *name, pex_op_fn fn, void *arg) {
    for (int i = 0; i < g_nops; i++) {
        if (strcmp(g_ops[i].name, name) == 0) { g_ops[i].fn = fn; g_ops[i].arg = arg; return PEX_OK; }
    }
    if (g_nops >= 12) { return PEX_ENOMEM; }
    snprintf(g_ops[g_nops].name, sizeof g_ops[0].name, "%s", name);
    g_ops[g_nops].fn = fn; g_ops[g_nops].arg = arg; g_nops++;
    return PEX_OK;
}
int pex_bus_op_remove(const char *name) {
    for (int i = 0; i < g_nops; i++) {
        if (strcmp(g_ops[i].name, name) == 0) { g_ops[i].fn = NULL; return PEX_OK; }
    }
    return PEX_ENOENT;
}
int pex_bus_emit(const char *topic, const char *json) {
    if (g_nevts < 64) {
        snprintf(g_evts[g_nevts].topic, sizeof g_evts[0].topic, "%s", topic);
        snprintf(g_evts[g_nevts].json, sizeof g_evts[0].json, "%s", json);
        g_nevts++;
    }
    return PEX_OK;
}
int pex_bus_declare_events(const pex_ev_desc_t *descs, uint32_t count) {
    (void)descs; (void)count;
    return PEX_OK;
}
uint64_t pex_bus_caller(void) { return 0u; }
int32_t pex_bus_caller_id(void) { return 0; }
int pex_bus_emit_to(uint64_t caller, int32_t rid, const char *topic, const char *json) {
    (void)caller; (void)rid;
    return pex_bus_emit(topic, json);
}
int pex_bus_has_subs(const char *topic) { (void)topic; return 1; }
int pex_sched_every(uint32_t ms, pex_task_fn fn, void *arg) {
    for (int i = 0; i < 8; i++) {
        if (!g_tasks[i].kind) {
            g_tasks[i].kind = 1; g_tasks[i].period = ms ? ms : 1;
            g_tasks[i].due = g_ms + ms; g_tasks[i].fn = fn; g_tasks[i].arg = arg;
            g_tasks[i].id = g_next_tid++; return g_tasks[i].id;
        }
    }
    return PEX_ENOMEM;
}
int pex_sched_cancel(int id) {
    for (int i = 0; i < 8; i++) {
        if (g_tasks[i].kind && g_tasks[i].id == id) { g_tasks[i].kind = 0; return PEX_OK; }
    }
    return PEX_ENOENT;
}

/* BT host API stubs */
uint32_t pex_has(uint32_t group) { (void)group; return 0x00010000u; }
int pex_ui_register(const char *id, const char *title, const char *entry) {
    (void)id; (void)title; (void)entry; return PEX_OK;
}
int pex_ui_unregister(const char *id) { (void)id; return PEX_OK; }
int pex_bt_scan(uint32_t duration_ms, int active) { (void)duration_ms; (void)active; g_scanning = 1; return PEX_OK; }
void pex_bt_scan_stop(void) { g_scanning = 0; }
int pex_bt_scanning(void) { return g_scanning; }
int pex_bt_quiet(uint32_t ms) { (void)ms; g_quiet_held = 1; return 7; }
int pex_bt_quiet_extend(int id, uint32_t ms) { (void)id; (void)ms; return g_quiet_held ? 180000 : PEX_ENOENT; }
int pex_bt_quiet_release(int id) { (void)id; g_quiet_held = 0; return PEX_OK; }
int pex_bt_devices(pex_bt_dev_t *out, uint32_t max, const char *name_prefix, const char *uuid128) {
    (void)uuid128;
    if (!out || max == 0u) { return 0; }
    if (name_prefix && strncmp("Xiao Test App", name_prefix, strlen(name_prefix)) != 0) { return 0; }
    memset(&out[0], 0, sizeof out[0]);
    memcpy(out[0].addr, PEER_ADDR, 6u);
    snprintf(out[0].name, sizeof out[0].name, "Xiao Test App");
    out[0].rssi = -48;
    return 1;
}
int pex_bt_addr(const char *s, uint8_t *a) {
    unsigned b[6];
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return PEX_EINVAL;
    }
    for (int i = 0; i < 6; i++) { a[i] = (uint8_t)b[i]; }
    return PEX_OK;
}
void pex_bt_addr_str(const uint8_t *a, char *out) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}
int pex_bt_state(const uint8_t *addr, int *ready) {
    (void)addr;
    if (ready) { *ready = g_connected; }
    return g_connected ? PEX_BT_CONNECTED : PEX_BT_DISCONNECTED;
}
int pex_bt_connect(const uint8_t *addr) {
    (void)addr;
    if (g_connected) { return PEX_OK; }
    g_connected = 1;
    emit_bt(PEX_BT_LINK_UP, -1, 0, NULL, 0);
    emit_bt(PEX_BT_READY, -1, 0, NULL, 0);
    return PEX_EPENDING;
}
int pex_bt_disconnect(const uint8_t *addr) {
    (void)addr;
    if (g_connected) {
        g_connected = 0;
        g_subscribed = 0;
        emit_bt(PEX_BT_LINK_DOWN, -1, 0, NULL, 0);
    }
    return PEX_OK;
}
int pex_bt_mtu(const uint8_t *addr) { (void)addr; return g_mtu; }
int pex_bt_find(const uint8_t *addr, const char *svc, const char *chr, int inst) {
    (void)addr; (void)inst;
    if (strcmp(svc, "8d53dc1d-1db7-4cd3-868b-8a527460aa84") == 0 &&
        strcmp(chr, "da2e7828-fbce-4e01-ae9e-261174997c48") == 0) {
        return 1;
    }
    return PEX_ENOENT;
}
int pex_bt_subscribe(const uint8_t *addr, int chr, int mode) {
    (void)addr; (void)chr;
    g_subscribed = (mode != 0);
    return PEX_OK;
}
int pex_bt_write(const uint8_t *addr, int chr, const void *data, size_t len, int with_rsp, int want_done) {
    (void)addr; (void)chr; (void)with_rsp;
    g_smp.write_calls++;
    if (g_smp.busy_next_write) {
        g_smp.busy_next_write = 0;
        return PEX_EBUSY;
    }
    if (want_done) { emit_bt(PEX_BT_WRITE, chr, 0, NULL, 0); }
    smp_handle_req((const uint8_t *)data, len);
    return PEX_OK;
}
int pex_bt_listen(const uint8_t *addr, pex_bt_fn fn, void *arg) {
    (void)addr;
    g_bt_fn = fn; g_bt_arg = arg; g_bt_listen_active = 1;
    return 1;
}
int pex_bt_unlisten(int id) { (void)id; g_bt_listen_active = 0; g_bt_fn = NULL; return PEX_OK; }

/* FS stubs */
static void reg_file(const char *path, const uint8_t *data, uint32_t size) {
    for (int i = 0; i < 4; i++) {
        if (!g_files[i].used || strcmp(g_files[i].path, path) == 0) {
            g_files[i].used = 1;
            snprintf(g_files[i].path, sizeof g_files[i].path, "%s", path);
            memcpy(g_files[i].data, data, size);
            g_files[i].size = size;
            return;
        }
    }
}
int pex_fs_open(const char *path, int mode, pex_fs_cb cb, void *arg) {
    (void)mode; (void)cb; (void)arg;
    for (int i = 0; i < 4; i++) {
        if (g_files[i].used && strcmp(g_files[i].path, path) == 0) {
            for (int fd = 0; fd < 4; fd++) {
                if (!g_fds[fd].used) { g_fds[fd].used = 1; g_fds[fd].fidx = i; g_fds[fd].pos = 0; return fd; }
            }
        }
    }
    return PEX_ENOENT;
}
int pex_fs_seek(int fd, uint32_t pos, pex_fs_cb cb, void *arg) {
    (void)cb; (void)arg;
    if (fd < 0 || fd >= 4 || !g_fds[fd].used) { return PEX_EINVAL; }
    g_fds[fd].pos = pos;
    return PEX_OK;
}
int pex_fs_read(int fd, void *buf, size_t n, pex_fs_cb cb, void *arg) {
    (void)cb; (void)arg;
    if (fd < 0 || fd >= 4 || !g_fds[fd].used) { return PEX_EINVAL; }
    mem_file_t *mf = &g_files[g_fds[fd].fidx];
    uint32_t rem = mf->size - g_fds[fd].pos;
    uint32_t take = (uint32_t)n > rem ? rem : (uint32_t)n;
    if (take > 0u) { memcpy(buf, mf->data + g_fds[fd].pos, take); g_fds[fd].pos += take; }
    return (int)take;
}
int32_t pex_fs_size(int fd) {
    if (fd < 0 || fd >= 4 || !g_fds[fd].used) { return PEX_EINVAL; }
    return (int32_t)g_files[g_fds[fd].fidx].size;
}
int pex_fs_close(int fd) {
    if (fd < 0 || fd >= 4 || !g_fds[fd].used) { return PEX_EINVAL; }
    g_fds[fd].used = 0; return PEX_OK;
}

static int call_op(const char *name, const char *params, char *reply, size_t cap) {
    for (int i = 0; i < g_nops; i++) {
        if (g_ops[i].fn && strcmp(g_ops[i].name, name) == 0) {
            return g_ops[i].fn(g_ops[i].arg, params, reply, cap);
        }
    }
    return PEX_ENOENT;
}

static void pump(uint32_t total_ms, uint32_t step_ms) {
    for (uint32_t t = 0; t <= total_ms; t += step_ms) {
        for (int i = 0; i < 8; i++) {
            if (g_tasks[i].kind && (int32_t)(g_ms - g_tasks[i].due) >= 0) {
                g_tasks[i].due = g_ms + g_tasks[i].period;
                if (g_tasks[i].fn(g_tasks[i].arg) == PEX_TASK_DONE) { g_tasks[i].kind = 0; }
            }
        }
        g_ms += step_ms;
    }
}

static const char *last_evt(const char *topic) {
    for (int i = g_nevts - 1; i >= 0; i--) {
        if (strcmp(g_evts[i].topic, topic) == 0) { return g_evts[i].json; }
    }
    return NULL;
}

static void b64_enc(const uint8_t *in, size_t n, char *out) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t j = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < n) { v |= (uint32_t)in[i + 1] << 8; }
        if (i + 2 < n) { v |= (uint32_t)in[i + 2]; }
        out[j++] = T[(v >> 18) & 63];
        out[j++] = T[(v >> 12) & 63];
        out[j++] = (i + 1 < n) ? T[(v >> 6) & 63] : '=';
        out[j++] = (i + 2 < n) ? T[v & 63] : '=';
    }
    out[j] = 0;
}

int main(void) {
    char reply[1024];
    pex_host_t host = { sizeof host, 1, 0, PEX_TARGET_ARMV8M_MAIN, 1, "test", NULL };
    for (int i = 0; i < 32; i++) {
        g_smp.slot0_hash[i] = (uint8_t)(0x10 + i);
        g_smp.slot1_hash[i] = (uint8_t)(0xA0 + i);
    }

    expect(pex_main(&host, PEX_INIT, NULL) == PEX_OK, "PEX_INIT");
    expect(pex_main(&host, PEX_APP_RUN, NULL) == PEX_OK, "PEX_APP_RUN");

    /* 1. Scan & list SMP devices */
    expect(call_op("mcumgr.scan", "{\"action\":\"start\",\"duration_ms\":3000}", reply, sizeof reply) > 0, "scan start");
    expect(call_op("mcumgr.scan", "{\"action\":\"list\"}", reply, sizeof reply) > 0, "scan list");
    expect(strstr(reply, "Xiao Test App") != NULL, "scan list shows Xiao Test App");
    expect(strstr(reply, "88:0F:62:3F:CB:75") != NULL, "scan list shows peer addr");

    /* 2. Connect by name -> quiet slot, SMP char subscribe, mcumgr.ready */
    g_nevts = 0;
    expect(call_op("mcumgr.ctl", "{\"action\":\"connect\",\"name\":\"Xiao\"}", reply, sizeof reply) > 0, "connect by name");
    pump(200, 100);
    expect(g_connected == 1 && g_subscribed == 1 && g_quiet_held == 1, "connected, subscribed, quiet held");
    const char *rdy = last_evt("mcumgr.ready");
    expect(rdy != NULL && strstr(rdy, "\"mtu\":247") != NULL && strstr(rdy, "\"max_gatt\":244") != NULL,
           "mcumgr.ready emitted with MTU 247");

    /* 3. Interactive commands: echo, params, multi-notify image list */
    g_nevts = 0;
    expect(call_op("mcumgr.cmd", "{\"op\":\"echo\",\"data\":\"ping\"}", reply, sizeof reply) > 0, "cmd echo");
    const char *er = last_evt("mcumgr.rsp");
    expect(er != NULL && strstr(er, "\"r\":\"hello-xiao\"") != NULL, "echo response parsed");

    g_nevts = 0;
    expect(call_op("mcumgr.cmd", "{\"op\":\"params\"}", reply, sizeof reply) > 0, "cmd params");
    const char *pr = last_evt("mcumgr.rsp");
    expect(pr != NULL && strstr(pr, "\"buf_size\":2475") != NULL && strstr(pr, "\"buf_count\":4") != NULL,
           "params response parsed");

    g_nevts = 0;
    g_smp.split_next_notify = 1; /* Split response across 2 BLE notifications to test RX reassembly! */
    expect(call_op("mcumgr.cmd", "{\"op\":\"list\"}", reply, sizeof reply) > 0, "cmd list");
    const char *lr = last_evt("mcumgr.rsp");
    expect(lr != NULL && strstr(lr, "\"version\":\"1.0.0\"") != NULL && strstr(lr, "\"active\":true") != NULL,
           "split-notify image list parsed");

    /* 4. Autonomous file OTA from sd:/fw.bin with PEX_EBUSY + lost notification retry + test + reset */
    uint8_t fw[1500];
    for (uint32_t i = 0; i < sizeof fw; i++) { fw[i] = (uint8_t)((i * 7u) ^ 0x3Cu); }
    uint8_t exp_sha[32];
    mcu_sha256_t sc;
    mcu_sha256_init(&sc);
    mcu_sha256_update(&sc, fw, sizeof fw);
    mcu_sha256_final(&sc, exp_sha);
    reg_file("sd:/fw.bin", fw, sizeof fw);

    g_nevts = 0;
    g_smp.busy_next_write = 1;
    g_smp.drop_next_rsp = 1;
    expect(call_op("mcumgr.upload",
                   "{\"action\":\"start\",\"path\":\"sd:/fw.bin\",\"test\":true,\"reset\":true}",
                   reply, sizeof reply) > 0, "start autonomous sd:/ upload");
    pump(4000, 100);
    const char *dn = last_evt("mcumgr.done");
    expect(dn != NULL && strstr(dn, "\"rc\":0") != NULL, "autonomous upload finished rc=0");
    expect(g_smp.up_off == sizeof fw && memcmp(g_smp.up_buf, fw, sizeof fw) == 0,
           "uploaded 1500B firmware matches bit-exact");
    expect(g_smp.have_up_sha && memcmp(g_smp.up_sha, exp_sha, 32u) == 0,
           "on-board SHA-256 matched chunk 0 sha");
    expect(g_smp.slot1_pending == 1, "post-upload image list + test marked slot 1 pending");
    expect(g_smp.reset_count == 1, "post-upload OS reset sent");

    /* 5. Streaming upload (begin + 512B base64 chunks) */
    uint8_t fw2[1100];
    for (uint32_t i = 0; i < sizeof fw2; i++) { fw2[i] = (uint8_t)(0xE1u ^ i); }
    memset(g_smp.up_buf, 0, sizeof g_smp.up_buf);
    g_smp.up_off = 0; g_smp.up_len = 0;
    expect(call_op("mcumgr.upload",
                   "{\"action\":\"begin\",\"size\":1100,\"image\":0}",
                   reply, sizeof reply) > 0, "stream begin");
    for (uint32_t off = 0; off < sizeof fw2; off += 512u) {
        uint32_t n = sizeof fw2 - off;
        if (n > 512u) { n = 512u; }
        char b64[800], req[1024];
        b64_enc(fw2 + off, n, b64);
        snprintf(req, sizeof req, "{\"action\":\"chunk\",\"off\":%u,\"b64\":\"%s\"}", (unsigned)off, b64);
        g_nevts = 0;
        expect(call_op("mcumgr.upload", req, reply, sizeof reply) > 0, "stream chunk submit");
        const char *cd = last_evt("mcumgr.chunk.done");
        expect(cd != NULL && strstr(cd, "\"rc\":0") != NULL, "stream chunk done rc=0");
    }
    expect(g_smp.up_off == sizeof fw2 && memcmp(g_smp.up_buf, fw2, sizeof fw2) == 0,
           "streamed 1100B firmware matches bit-exact");

    /* 6. Clean stop releases BT listener, quiet slot, and tasks */
    expect(pex_main(&host, PEX_APP_STOP, NULL) == PEX_OK, "PEX_APP_STOP");
    expect(g_bt_listen_active == 0 && g_quiet_held == 0 && g_connected == 0,
           "clean teardown released listener, quiet slot, and BLE link");

    if (g_fail) {
        fprintf(stderr, "mcumgr_ble_unit_test: %d failures\n", g_fail);
        return 1;
    }
    printf("mcumgr_ble_unit_test: all checks passed\n");
    return 0;
}

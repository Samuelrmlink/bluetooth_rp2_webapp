/*
 * The web app's Bluetooth ops on the ESP32-C5/C6, as the RP2350 answers them
 * (src/bt/bt.c, src/bt/le/central.c): dev.connect, dev.disconnect, dev.list,
 * gatt.tree, gatt.read, gatt.write, gatt.subscribe, bt.state and bt.mtu, and
 * the events dev.connected, dev.disconnected, dev.connect_failed,
 * gatt.discovered, gatt.failed, char.value and gatt.op_failed.
 *
 * Built on ble_pex.c's links, which PEX modules use too. A link has one
 * driver: the web (dev.connect) or the module that connected it. The other
 * side gets "busy" for its ops. Events go out for every link, as on the
 * RP2350, so the GATT Events window also shows what a driver is doing.
 *
 * Differences from the RP2350, all from the smaller database here:
 *  - one GATT op in flight per link, so a second one answers queue_full;
 *  - a characteristic's descriptors list only its CCCD;
 *  - the database holds DB_SVC services and DB_CHR characteristics, and
 *    gatt.tree says "truncated" when a device has more;
 *  - bt.mtu reports the build's MTU and cannot change it.
 */
#include "ble_web.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "ble_pex.h"
#include "http_api.h"
#include "pex_host.h"

int pex_json_str(const char *json, const char *path, char *out, size_t cap);
int pex_json_int(const char *json, const char *path, int64_t *out);
int pex_json_bool(const char *json, const char *path, int *out);

#if CONFIG_C5_BLE

#if defined(CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU)
#define BUILD_MTU CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU
#else
#define BUILD_MTU 256
#endif

static const char *const OPS[] = {
    "dev.connect", "dev.disconnect", "dev.list",
    "gatt.tree", "gatt.read", "gatt.write", "gatt.subscribe",
    "bt.state", "bt.mtu", NULL
};

bool ble_web_owns(const char *op) {
    for (int i = 0; OPS[i]; i++) if (!strcmp(op, OPS[i])) return true;
    return false;
}

#define FAIL(c, m) do { *code = (c); *err = (m); return -1; } while (0)

static const char HELD[] = "a PEX module holds this link";

/* {"device":"AA:BB:.."} */
static int dev_param(const char *frame, uint8_t addr[6]) {
    char s[24];
    if (!pex_json_str(frame, "params.device", s, sizeof s)) return -1;
    return pex_bt_addr(s, addr) == PEX_OK ? 0 : -1;
}

/* The scan table's JSON for this address (bt_device_json shape), or a bare
 * one when the device was never scanned (an incoming link). */
static int device_json(const uint8_t *addr, char *dst, size_t cap) {
    char a[18], key[32];
    pex_bt_addr_str(addr, a);
    int klen = snprintf(key, sizeof key, "{\"addr\":\"%s\"", a);
    int total = ble_scan_count();
    for (int i = 0; i < total; i++) {
        int n = ble_scan_json(i, dst, cap);
        if (n > klen && !strncmp(dst, key, (size_t)klen)) return n;
    }
    ble_link_view_t v;
    int up = ble_link_view(addr, &v) == PEX_OK && v.up;
    return snprintf(dst, cap, "{\"addr\":\"%s\",\"transport\":\"le\",\"connected\":%s}", a, up ? "true" : "false");
}

static int op_connect(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    if (dev_param(frame, a)) FAIL("bad_request", "need \"device\" as AA:BB:CC:DD:EE:FF");
    ble_link_view_t v;
    if (ble_link_view(a, &v) == PEX_OK && v.module) FAIL("busy", HELD);
    int rc = ble_web_connect(a);
    if (rc == PEX_OK) { snprintf(dst, cap, "{\"connected\":true,\"already\":true}"); return 0; }
    if (rc == PEX_EPENDING) { snprintf(dst, cap, "{\"connecting\":true}"); return 0; }
    if (rc == PEX_ENOENT)
        FAIL("unknown_device", "address not in the scan table -- scan first, so the address type is known");
    if (rc == PEX_EBUSY) FAIL("busy", "a connection or its service discovery is still in progress");
    if (rc == PEX_ESTATE) FAIL("busy", "the radio is not taking connections yet");
    FAIL("connect_failed", "the stack refused the connection");
}

static int op_disconnect(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    if (dev_param(frame, a)) FAIL("not_connected", "no such open connection");
    int rc = ble_web_disconnect(a);
    if (rc == PEX_EBUSY) FAIL("busy", HELD);
    if (rc != PEX_OK) FAIL("not_connected", "no such open connection");
    snprintf(dst, cap, "{\"disconnecting\":true}");
    return 0;
}

static int op_list(char *dst, size_t cap) {
    static char one[768];
    size_t n = (size_t)snprintf(dst, cap, "{\"devices\":[");
    int first = 1;
    for (int i = 0; i < ble_link_max(); i++) {
        uint8_t a[6];
        if (ble_link_at(i, a) != PEX_OK) continue;
        int k = device_json(a, one, sizeof one);
        if (k <= 0 || n + (size_t)k + 4 >= cap) break;
        n += (size_t)snprintf(dst + n, cap - n, "%s%s", first ? "" : ",", one);
        first = 0;
    }
    snprintf(dst + n, cap - n, "]}");
    return 0;
}

static int op_tree(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    ble_link_view_t v;
    if (dev_param(frame, a) || ble_link_view(a, &v) != PEX_OK || !v.up)
        FAIL("not_connected", "device is not connected");
    if (!v.ready) FAIL("discovering", "discovery still in progress");
    char svc[8];
    int64_t si = -1;
    if (pex_json_str(frame, "params.service", svc, sizeof svc)) si = strtol(svc, NULL, 10);
    else if (!pex_json_int(frame, "params.service", &si)) si = -1;
    if (si < 0 && strstr(frame, "\"service\"")) FAIL("no_such_service", "no service with that index");
    int n = si >= 0 ? ble_gatt_service_json(a, (int)si, dst, cap) : ble_gatt_summary_json(a, dst, cap);
    if (n < 0) FAIL("no_such_service", "no service with that index");
    return 0;
}

/* Either addressing form, as on the RP2350:
 *   {"device":..,"id":"2.1"}
 *   {"device":..,"service":"<uuid>","characteristic":"<uuid>","instance":0} */
static int resolve(const char *frame, uint8_t a[6], int *chr, const char **err, const char **code) {
    ble_link_view_t v;
    if (dev_param(frame, a) || ble_link_view(a, &v) != PEX_OK || !v.up)
        FAIL("bad_target", "device is not connected");
    if (!v.ready) FAIL("bad_target", "discovery still in progress");
    if (v.module) FAIL("busy", HELD);
    char id[24];
    if (pex_json_str(frame, "params.id", id, sizeof id)) {
        *chr = ble_gatt_resolve(a, id);
        if (*chr < 0) FAIL("bad_target", "no such path");
        return 0;
    }
    char su[40] = "", cu[40] = "";
    pex_json_str(frame, "params.service", su, sizeof su);
    if (!pex_json_str(frame, "params.characteristic", cu, sizeof cu))
        FAIL("bad_target", "need \"id\" or \"characteristic\"");
    int64_t inst = 0;
    pex_json_int(frame, "params.instance", &inst);
    *chr = pex_bt_find(a, su[0] ? su : NULL, cu, (int)inst);
    if (*chr < 0) FAIL("bad_target", "no such characteristic");
    return 0;
}

static int queue_err(int rc, const char *what, const char **err, const char **code) {
    if (rc == PEX_EBUSY) FAIL("queue_full", "this link's GATT operation queue is full");
    if (rc == PEX_EINVAL) FAIL("bad_request", "value is longer than the link's MTU - 3");
    if (rc == PEX_ENOENT && !strcmp(what, "subscribe_failed")) FAIL(what, "this characteristic has no CCCD");
    *code = what;
    *err = !strcmp(what, "read_failed") ? "the stack refused the read"
         : !strcmp(what, "write_failed") ? "the stack refused the write"
         : "the stack refused the CCCD write";
    return -1;
}

static int op_read(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    int chr;
    if (resolve(frame, a, &chr, err, code)) return -1;
    int rc = pex_bt_read(a, chr);
    if (rc != PEX_OK) return queue_err(rc, "read_failed", err, code);
    /* The value comes as char.value with source "read". */
    snprintf(dst, cap, "{\"reading\":true}");
    return 0;
}

static int op_write(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    int chr;
    if (resolve(frame, a, &chr, err, code)) return -1;
    static char hex[1032];
    static uint8_t buf[512];
    if (!pex_json_str(frame, "params.value", hex, sizeof hex)) FAIL("bad_request", "need \"value\" as a hex string");
    size_t hl = strlen(hex);
    if (hl % 2) FAIL("bad_request", "\"value\" is not valid hex");
    size_t n = hl / 2;
    if (n > sizeof buf) FAIL("bad_request", "value is longer than the link's MTU - 3");
    for (size_t i = 0; i < n; i++) {
        unsigned b;
        if (sscanf(hex + 2 * i, "%2x", &b) != 1) FAIL("bad_request", "\"value\" is not valid hex");
        buf[i] = (uint8_t)b;
    }
    int rsp = 1;
    pex_json_bool(frame, "params.response", &rsp);
    /* want_done: a failed write comes back as gatt.op_failed. */
    int rc = pex_bt_write(a, chr, buf, n, rsp, 1);
    if (rc != PEX_OK) return queue_err(rc, "write_failed", err, code);
    snprintf(dst, cap, "{\"written\":%u,\"response\":%s}", (unsigned)n, rsp ? "true" : "false");
    return 0;
}

static int op_subscribe(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    int chr;
    if (resolve(frame, a, &chr, err, code)) return -1;
    char mode[12] = "notify";
    pex_json_str(frame, "params.mode", mode, sizeof mode);
    int m = !strcmp(mode, "indicate") ? 2 : !strcmp(mode, "off") ? 0 : 1;
    int rc = pex_bt_subscribe(a, chr, m);
    if (rc != PEX_OK) return queue_err(rc, "subscribe_failed", err, code);
    snprintf(dst, cap, "{\"mode\":\"%s\"}", m == 2 ? "indicate" : m == 0 ? "off" : "notify");
    return 0;
}

static int op_state(char *dst, size_t cap) {
    char a[18];
    int ready = ble_state(a);
    snprintf(dst, cap, "{\"ready\":%s,\"address\":\"%s\",\"max_links\":%d}",
             ready ? "true" : "false", a, ble_link_max());
    return 0;
}

static int op_mtu(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    int64_t want = 0;
    if (pex_json_int(frame, "params.max_mtu", &want) && want != BUILD_MTU) {
        static char e[64];
        snprintf(e, sizeof e, "max_mtu is %d on this build", BUILD_MTU);
        FAIL("bad_request", e);
    }
    size_t n = (size_t)snprintf(dst, cap,
        "{\"max_mtu\":%d,\"ceiling\":%d,\"saved\":%d,\"reboot_needed\":false,\"links\":[",
        BUILD_MTU, BUILD_MTU, BUILD_MTU);
    int first = 1;
    for (int i = 0; i < ble_link_max() && n + 48 < cap; i++) {
        uint8_t a[6];
        ble_link_view_t v;
        if (ble_link_at(i, a) != PEX_OK || ble_link_view(a, &v) != PEX_OK) continue;
        char s[18];
        pex_bt_addr_str(a, s);
        n += (size_t)snprintf(dst + n, cap - n, "%s{\"addr\":\"%s\",\"mtu\":%d}", first ? "" : ",", s, v.mtu);
        first = 0;
    }
    snprintf(dst + n, cap - n, "]}");
    return 0;
}

int ble_web_op(const char *op, const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    int rc;
    pex_host_lock();
    if (!strcmp(op, "dev.connect")) rc = op_connect(frame, dst, cap, err, code);
    else if (!strcmp(op, "dev.disconnect")) rc = op_disconnect(frame, dst, cap, err, code);
    else if (!strcmp(op, "dev.list")) rc = op_list(dst, cap);
    else if (!strcmp(op, "gatt.tree")) rc = op_tree(frame, dst, cap, err, code);
    else if (!strcmp(op, "gatt.read")) rc = op_read(frame, dst, cap, err, code);
    else if (!strcmp(op, "gatt.write")) rc = op_write(frame, dst, cap, err, code);
    else if (!strcmp(op, "gatt.subscribe")) rc = op_subscribe(frame, dst, cap, err, code);
    else if (!strcmp(op, "bt.state")) rc = op_state(dst, cap);
    else if (!strcmp(op, "bt.mtu")) rc = op_mtu(frame, dst, cap, err, code);
    else { *err = "not supported on this image"; rc = -1; }
    pex_host_unlock();
    return rc;
}

/* ---- Events. Runs on the poll task with pex_host_lock held. ---- */

static void ev_addr(const uint8_t *addr, char *s) { pex_bt_addr_str(addr, s); }

static void on_event(void *arg, const pex_bt_event_t *e) {
    (void)arg;
    /* char.value carries up to QDATA bytes as hex; the tree summary is about
     * 80 bytes a service. Static: the poll task has a small stack. */
    static char ev[1100];
    char a[18];
    ev_addr(e->addr, a);
    switch (e->kind) {
    case PEX_BT_LINK_UP:
        if (device_json(e->addr, ev, sizeof ev) > 0) http_api_emit("dev.connected", ev);
        break;
    case PEX_BT_LINK_DOWN:
        snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"reason\":%d}", a, e->status);
        http_api_emit("dev.disconnected", ev);
        break;
    case PEX_BT_READY: {
        int n = snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"gatt\":", a);
        int k = ble_gatt_summary_json(e->addr, ev + n, sizeof ev - (size_t)n - 2);
        if (k > 0) {
            snprintf(ev + n + k, sizeof ev - (size_t)(n + k), "}");
            http_api_emit("gatt.discovered", ev);
        }
        break;
    }
    case PEX_BT_FAILED: {
        ble_link_view_t v;
        if (ble_link_view(e->addr, &v) == PEX_OK && v.up) {
            snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"reason\":\"discovery failed\",\"att_error\":0}", a);
            http_api_emit("gatt.failed", ev);
        } else {
            snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"reason\":\"hci status 0x%02x\"}", a, e->status & 0xff);
            http_api_emit("dev.connect_failed", ev);
        }
        break;
    }
    case PEX_BT_NOTIFY:
    case PEX_BT_INDICATE:
    case PEX_BT_READ: {
        if (e->kind == PEX_BT_READ && e->status) {
            snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"op\":\"read\",\"chr\":%d,\"att_error\":%d}",
                     a, e->chr, e->status & 0xff);
            http_api_emit("gatt.op_failed", ev);
            break;
        }
        int si, k;
        char u[40];
        if (ble_gatt_where(e->addr, e->chr, &si, &k, u, sizeof u) != PEX_OK) break;
        const char *src = e->kind == PEX_BT_NOTIFY ? "notify" : e->kind == PEX_BT_INDICATE ? "indicate" : "read";
        size_t n = (size_t)snprintf(ev, sizeof ev,
            "{\"addr\":\"%s\",\"id\":\"%d.%d\",\"uuid\":\"%s\",\"source\":\"%s\",\"len\":%u,\"value\":\"",
            a, si, k, u, src, (unsigned)e->len);
        for (uint16_t i = 0; i < e->len && n + 4 < sizeof ev; i++)
            n += (size_t)snprintf(ev + n, sizeof ev - n, "%02x", e->data[i]);
        snprintf(ev + n, sizeof ev - n, "\"}");
        http_api_emit("char.value", ev);
        break;
    }
    case PEX_BT_WRITE:
        if (e->status) {
            snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"op\":\"write\",\"chr\":%d,\"att_error\":%d}",
                     a, e->chr, e->status & 0xff);
            http_api_emit("gatt.op_failed", ev);
        }
        break;
    default:
        break;
    }
}

void ble_web_start(void) {
    /* Called from app_main: pex_self() is NULL, so this is a host listener
     * that no module unload removes. */
    if (pex_bt_listen(NULL, on_event, NULL) < 0)
        http_api_emit("log", "{\"msg\":\"ble_web: no listener slot\"}");
}

#else

bool ble_web_owns(const char *op) { (void)op; return false; }
int ble_web_op(const char *op, const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    (void)op; (void)frame; (void)dst; (void)cap; (void)code;
    *err = "not supported on this image";
    return -1;
}
void ble_web_start(void) {}

#endif

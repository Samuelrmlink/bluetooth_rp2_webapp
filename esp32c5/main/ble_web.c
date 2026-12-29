/*
 * The web app's Bluetooth ops on the ESP32-C5/C6, as the RP2350 answers them
 * (src/bt/bt.c, src/bt/le/central.c, src/bt/le/bond.c): dev.connect,
 * dev.disconnect, dev.list, gatt.tree, gatt.read, gatt.write, gatt.subscribe,
 * gatt.mtu, bt.state, bt.mtu, bt.discoverable, bond.policy, bond.pair,
 * bond.passkey, bond.confirm, bond.io, bond.list and bond.remove, and the
 * events dev.connected, dev.disconnected, dev.connect_failed, gatt.discovered,
 * gatt.failed, gatt.mtu, char.value, gatt.op_failed and security.*.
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
 *    gatt.tree says "truncated" when a device has more.
 */
#include "ble_web.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "api/pipe_sub.h"
#include "ble_pex.h"
#include "http_api.h"
#include "pex_host.h"

int pex_json_str(const char *json, const char *path, char *out, size_t cap);
int pex_json_int(const char *json, const char *path, int64_t *out);
int pex_json_bool(const char *json, const char *path, int *out);

#if CONFIG_C5_BLE

static const char *const OPS[] = {
    "dev.connect", "dev.disconnect", "dev.list",
    "gatt.tree", "gatt.read", "gatt.write", "gatt.subscribe", "gatt.mtu",
    "bt.state", "bt.mtu", "bt.discoverable", "bt.smp", "bt.scan_rate",
    "bond.policy", "bond.pair", "bond.passkey", "bond.confirm",
    "bond.io", "bond.list", "bond.remove",
    NULL,
};

bool ble_web_owns(const char *op) {
    for (int i = 0; OPS[i]; i++) if (!strcmp(op, OPS[i])) return true;
    return false;
}

#define FAIL(c, m) do { *code = (c); *err = (m); return -1; } while (0)

static const char HELD[] = "a PEX module holds this link";

/* Originating-pipe tracking for Class 2 async GATT replies (ESP32 has <= 4 links). */
#define WEB_ORIGIN_SLOTS 4
typedef struct {
    bool       used;
    uint8_t    addr[6];
    pipe_ref_t read_origin;
    long       read_rid;
    pipe_ref_t write_origin;
    long       write_rid;
    pipe_ref_t sub_origin;
    pipe_ref_t mtu_origin;
    long       mtu_rid;
} web_link_origin_t;
static web_link_origin_t s_origins[WEB_ORIGIN_SLOTS];

static web_link_origin_t *origin_for(const uint8_t addr[6], bool create) {
    int free_i = -1;
    for (int i = 0; i < WEB_ORIGIN_SLOTS; i++) {
        if (s_origins[i].used && memcmp(s_origins[i].addr, addr, 6) == 0) return &s_origins[i];
        if (!s_origins[i].used && free_i < 0) free_i = i;
    }
    if (!create || free_i < 0) return NULL;
    memset(&s_origins[free_i], 0, sizeof s_origins[free_i]);
    s_origins[free_i].used = true;
    memcpy(s_origins[free_i].addr, addr, 6);
    return &s_origins[free_i];
}

static void origin_clear(const uint8_t addr[6]) {
    for (int i = 0; i < WEB_ORIGIN_SLOTS; i++) {
        if (s_origins[i].used && memcmp(s_origins[i].addr, addr, 6) == 0) {
            memset(&s_origins[i], 0, sizeof s_origins[i]);
        }
    }
}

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
    if (up) {
        return snprintf(dst, cap,
                        "{\"addr\":\"%s\",\"transport\":\"le\",\"connected\":true,\"role\":\"%s\"}",
                        a, v.role == PEX_BT_ROLE_PERIPHERAL ? "peripheral" : "central");
    }
    return snprintf(dst, cap, "{\"addr\":\"%s\",\"transport\":\"le\",\"connected\":false}", a);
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
    {
        static char e[80];
        snprintf(e, sizeof e, "the stack refused the connection (rc=%d)", ble_pex_last_conn_rc());
        FAIL("connect_failed", e);
    }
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
    if (v.role == PEX_BT_ROLE_PERIPHERAL)
        FAIL("bad_target", "device is connected as a peripheral (no client GATT)");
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
    if (v.role == PEX_BT_ROLE_PERIPHERAL)
        FAIL("bad_target", "device is connected as a peripheral (no client GATT)");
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
    web_link_origin_t *orig = origin_for(a, true);
    if (orig) {
        orig->read_origin = http_api_current_pipe();
        orig->read_rid = http_api_current_rpc_id();
    }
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
    web_link_origin_t *orig = origin_for(a, true);
    if (orig) {
        orig->write_origin = http_api_current_pipe();
        orig->write_rid = http_api_current_rpc_id();
    }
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
    web_link_origin_t *orig = origin_for(a, true);
    if (orig) {
        if (m == 0) memset(&orig->sub_origin, 0, sizeof orig->sub_origin);
        else orig->sub_origin = http_api_current_pipe();
    }
    snprintf(dst, cap, "{\"mode\":\"%s\"}", m == 2 ? "indicate" : m == 0 ? "off" : "notify");
    return 0;
}

#if CONFIG_BTGW_BLE_GATT_SMP
#define BLE_SMP_SUP_JSON "true"
#else
#define BLE_SMP_SUP_JSON "false"
#endif

static int op_state(char *dst, size_t cap) {
    char a[18];
    int ready = ble_state(a);
    snprintf(dst, cap,
             "{\"ready\":%s,\"address\":\"%s\",\"max_links\":%d,"
             "\"ble_peripheral\":true,\"ble_discoverable\":%s,"
             "\"ble_mode\":\"%s\",\"ble_smp_supported\":" BLE_SMP_SUP_JSON ",\"ble_smp\":%s,"
             "\"ble_ws_supported\":true,\"ble_ws\":%s}",
             ready ? "true" : "false", a, ble_link_max(),
             ble_pex_is_discoverable() ? "true" : "false",
             ble_pex_disc_mode_name(ble_pex_get_disc_mode()),
             ble_pex_smp_enabled() ? "true" : "false",
             ble_pex_ws_enabled() ? "true" : "false");
    return 0;
}

static int op_discoverable(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    int want_classic = 0;
    if (pex_json_bool(frame, "params.classic", &want_classic)) {
        (void)want_classic;
        FAIL("unsupported", "Bluetooth Classic not enabled in this build");
    }

    ble_disc_mode_t prev_mode = ble_pex_get_disc_mode();
    uint32_t prev_boot = ble_pex_get_boot_timeout_s();
    uint16_t prev_adv = ble_pex_get_default_adv_interval_ms();
    bool prev_ws = ble_pex_ws_enabled();
    bool dirty = false;

    int want_ws = 0;
    if (pex_json_bool(frame, "params.ble_ws", &want_ws)) {
        if (!ble_pex_set_ws(want_ws != 0)) {
            static char ws_err[96];
            int rej = pex_gatt_last_error(ws_err, sizeof ws_err);
            bool conflict = (rej == PEX_GATT_REJ_SVC_EXISTS || rej == PEX_GATT_REJ_CHR_EXISTS);
            FAIL(conflict ? "conflict" : "gatt_full",
                 ws_err[0] ? ws_err : "could not toggle BLE-WS service");
        }
        dirty = true;
    }

    int64_t want_boot = 0;
    if (pex_json_int(frame, "params.ble_boot_timeout_s", &want_boot)) {
        if (want_boot < (int64_t)BLE_BOOT_TIMEOUT_MIN_S || want_boot > (int64_t)BLE_BOOT_TIMEOUT_MAX_S) {
            FAIL("invalid", "ble_boot_timeout_s must be 30..86400");
        }
        ble_pex_set_boot_timeout_s((uint32_t)want_boot);
        dirty = true;
    }
    int64_t want_adv = 0;
    if (pex_json_int(frame, "params.ble_adv_interval_ms", &want_adv)) {
        if (want_adv < (int64_t)BLE_ADV_INT_MIN_MS || want_adv > (int64_t)BLE_ADV_INT_MAX_MS) {
            FAIL("invalid", "ble_adv_interval_ms must be 20..10240");
        }
        ble_pex_set_default_adv_interval_ms((uint16_t)want_adv);
        dirty = true;
    }
    char mode_s[24] = "";
    int want_ble = 0;
    if (pex_json_str(frame, "params.ble_mode", mode_s, sizeof mode_s)) {
        ble_disc_mode_t m;
        if (!ble_pex_disc_mode_parse(mode_s, &m)) {
            FAIL("invalid", "ble_mode must be never|always|wifi|wireguard|recent_boot");
        }
#if !CONFIG_BTGW_WIREGUARD
        if (m == BLE_DISC_WIREGUARD) {
            FAIL("unsupported", "WireGuard is not enabled in this build");
        }
#endif
        ble_pex_set_disc_mode(m);
        dirty = true;
    } else if (pex_json_bool(frame, "params.ble", &want_ble)) {
        ble_pex_set_discoverable(want_ble != 0);
        dirty = true;
    }

    if (dirty && ble_pex_cfg_save() != PEX_OK) {
        ble_pex_set_boot_timeout_s(prev_boot);
        ble_pex_set_default_adv_interval_ms(prev_adv);
        ble_pex_set_disc_mode(prev_mode);
        ble_pex_set_ws(prev_ws);
        FAIL("fs_error", "could not save cfg/bt.json");
    }

    snprintf(dst, cap,
             "{\"ble_supported\":true,\"ble\":%s,\"ble_active\":%s,"
             "\"ble_mode\":\"%s\",\"ble_boot_timeout_s\":%lu,\"ble_boot_remaining_s\":%lu,"
             "\"ble_adv_interval_ms\":%u,\"wireguard_supported\":"
#if CONFIG_BTGW_WIREGUARD
             "true"
#else
             "false"
#endif
             ","
             "\"ble_smp_supported\":" BLE_SMP_SUP_JSON ",\"ble_smp\":%s,"
             "\"ble_ws_supported\":true,\"ble_ws\":%s,"
             "\"classic_supported\":false,\"classic\":false}",
             ble_pex_is_discoverable() ? "true" : "false",
             ble_pex_is_adv_active() ? "true" : "false",
             ble_pex_disc_mode_name(ble_pex_get_disc_mode()),
             (unsigned long)ble_pex_get_boot_timeout_s(),
             (unsigned long)ble_pex_boot_remaining_s(),
             (unsigned)ble_pex_get_default_adv_interval_ms(),
             ble_pex_smp_enabled() ? "true" : "false",
             ble_pex_ws_enabled() ? "true" : "false");
    return 0;
}

static int op_smp(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
#if !CONFIG_BTGW_BLE_GATT_SMP
    int want = 0;
    if (pex_json_bool(frame, "params.enabled", &want) && want) {
        FAIL("unsupported", "BLE GATT SMP not enabled in this build");
    }
    snprintf(dst, cap, "{\"supported\":false,\"enabled\":false}");
    return 0;
#else
    int want = 0;
    if (pex_json_bool(frame, "params.enabled", &want)) {
        bool was = ble_pex_smp_enabled();
        if (!ble_pex_set_smp(want != 0)) {
            static char smp_err[96];
            int rej = pex_gatt_last_error(smp_err, sizeof smp_err);
            bool conflict = (rej == PEX_GATT_REJ_SVC_EXISTS || rej == PEX_GATT_REJ_CHR_EXISTS);
            FAIL(conflict ? "conflict" : "failed",
                 smp_err[0] ? smp_err : "could not toggle MCUmgr BLE SMP service");
        }
        if (ble_pex_cfg_save() != PEX_OK) {
            ble_pex_set_smp(was);
            FAIL("fs_error", "could not save cfg/bt.json");
        }
    }
    snprintf(dst, cap, "{\"supported\":true,\"enabled\":%s}",
             ble_pex_smp_enabled() ? "true" : "false");
    return 0;
#endif
}

static int op_scan_rate(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    ble_scan_rate_t prev, sr;
    ble_pex_scan_rate_get(&prev);
    sr = prev;
    bool changed = false;
    int64_t v = 0;
    if (pex_json_int(frame, "params.idle_interval_ms", &v)) {
        if (v < 30 || v > 2000) FAIL("invalid", "idle_interval_ms must be 30..2000");
        sr.idle_interval_ms = (uint16_t)v;
        changed = true;
    }
    if (pex_json_int(frame, "params.idle_window_ms", &v)) {
        if (v < 10 || v > 2000) FAIL("invalid", "idle_window_ms must be 10..2000");
        sr.idle_window_ms = (uint16_t)v;
        changed = true;
    }
    if (pex_json_int(frame, "params.conn_interval_ms", &v)) {
        if (v < 30 || v > 2000) FAIL("invalid", "conn_interval_ms must be 30..2000");
        sr.conn_interval_ms = (uint16_t)v;
        changed = true;
    }
    if (pex_json_int(frame, "params.conn_window_ms", &v)) {
        if (v < 10 || v > 2000) FAIL("invalid", "conn_window_ms must be 10..2000");
        sr.conn_window_ms = (uint16_t)v;
        changed = true;
    }
    if (pex_json_int(frame, "params.connect_retries", &v)) {
        if (v < 0 || v > 5) FAIL("invalid", "connect_retries must be 0..5");
        sr.connect_retries = (uint8_t)v;
        changed = true;
    }
    if (changed) {
        if (sr.idle_window_ms > sr.idle_interval_ms || sr.conn_window_ms > sr.conn_interval_ms) {
            FAIL("invalid", "scan window cannot exceed scan interval");
        }
        if (!ble_pex_scan_rate_set(&sr)) {
            FAIL("invalid", "invalid scan rate parameters");
        }
        if (ble_pex_cfg_save() != PEX_OK) {
            ble_pex_scan_rate_set(&prev);
            FAIL("fs_error", "could not save cfg/bt.json");
        }
    }
    ble_pex_scan_rate_get(&sr);
    unsigned idle_pct = (unsigned)(((uint32_t)sr.idle_window_ms * 100u + sr.idle_interval_ms / 2u) / sr.idle_interval_ms);
    unsigned conn_pct = (unsigned)(((uint32_t)sr.conn_window_ms * 100u + sr.conn_interval_ms / 2u) / sr.conn_interval_ms);
    snprintf(dst, cap,
             "{\"idle_interval_ms\":%u,\"idle_window_ms\":%u,\"idle_duty_pct\":%u,"
             "\"conn_interval_ms\":%u,\"conn_window_ms\":%u,\"conn_duty_pct\":%u,"
             "\"connect_retries\":%u}",
             (unsigned)sr.idle_interval_ms, (unsigned)sr.idle_window_ms, idle_pct,
             (unsigned)sr.conn_interval_ms, (unsigned)sr.conn_window_ms, conn_pct,
             (unsigned)sr.connect_retries);
    return 0;
}

static int op_mtu(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint16_t ceil_mtu = ble_pex_mtu_ceiling();
    int64_t want = 0;
    if (pex_json_int(frame, "params.max_mtu", &want)) {
        if (want < 23 || want > ceil_mtu) {
            static char e[64];
            snprintf(e, sizeof e, "max_mtu is 23..%u on this build", (unsigned)ceil_mtu);
            FAIL("bad_request", e);
        }
        uint16_t was_pref = ble_pex_mtu_get();
        uint16_t was_saved = ble_pex_mtu_saved();
        if (ble_pex_mtu_set((uint16_t)want) != PEX_OK) {
            FAIL("bad_request", "invalid max_mtu");
        }
        if (ble_pex_cfg_save() != PEX_OK) {
            ble_pex_mtu_restore(was_pref, was_saved);
            FAIL("fs_error", "could not save cfg/bt.json");
        }
    }
    uint16_t cur = ble_pex_mtu_get();
    uint16_t saved = ble_pex_mtu_saved();
    size_t n = (size_t)snprintf(dst, cap,
        "{\"max_mtu\":%u,\"ceiling\":%u,\"saved\":%u,\"reboot_needed\":false,\"links\":[",
        (unsigned)cur, (unsigned)ceil_mtu, (unsigned)saved);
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

static int op_gatt_mtu(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    ble_link_view_t v;
    if (dev_param(frame, a) || ble_link_view(a, &v) != PEX_OK || !v.up)
        FAIL("not_connected", "device is not connected");
    if (v.module) FAIL("busy", HELD);
    int64_t want = 0;
    if (!pex_json_int(frame, "params.mtu", &want))
        FAIL("bad_request", "need \"mtu\": 23..ceiling");
    uint16_t ceil_mtu = ble_pex_mtu_ceiling();
    if (want < 23 || want > ceil_mtu) {
        static char e[64];
        snprintf(e, sizeof e, "mtu must be 23..%u on this build", (unsigned)ceil_mtu);
        FAIL("bad_request", e);
    }
    uint16_t old_mtu = 0;
    int rc = ble_pex_request_mtu(a, (uint16_t)want, &old_mtu);
    if (rc == PEX_ENOENT || rc == PEX_ESTATE) FAIL("not_connected", "device is not connected");
    if (rc == PEX_EBUSY) FAIL("busy", "an MTU request is already in progress");
    if (rc == PEX_EINVAL) FAIL("bad_request", "mtu out of range");
    if (rc != PEX_OK) FAIL("failed", "could not request MTU");
    web_link_origin_t *orig = origin_for(a, true);
    if (orig) {
        orig->mtu_origin = http_api_current_pipe();
        orig->mtu_rid = http_api_current_rpc_id();
    }
    snprintf(dst, cap,
             "{\"requesting\":true,\"previous\":%u,\"requested\":%u,\"ceiling\":%u}",
             (unsigned)old_mtu, (unsigned)want, (unsigned)ceil_mtu);
    return 0;
}

static void emit_answered(const uint8_t addr[6], const char *by) {
    char a[18], ev[96];
    pex_bt_addr_str(addr, a);
    snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"by\":\"%s\"}", a, by ? by : "api");
    http_api_emit("security.answered", ev);
}

static int op_bond_policy(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    char name[16];
    if (pex_json_str(frame, "params.policy", name, sizeof name) && pex_bt_set_policy(name) != PEX_OK) {
        FAIL("bad_request", "policy is never|on_demand|always");
    }
    snprintf(dst, cap, "{\"policy\":\"%s\"}", ble_pex_policy_name());
    return 0;
}

static int op_bond_pair(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    ble_link_view_t v;
    if (dev_param(frame, a) || ble_link_view(a, &v) != PEX_OK || !v.up)
        FAIL("not_connected", "connect first");
    int rc = pex_bt_pair(a);
    if (rc == PEX_ESTATE) FAIL("refused", "bond policy is \"never\"");
    if (rc == PEX_ENOENT) FAIL("not_connected", "connect first");
    if (rc != PEX_OK) FAIL("failed", "could not start pairing");
    snprintf(dst, cap, "{\"pairing\":true}");
    return 0;
}

static int op_bond_passkey(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    ble_link_view_t v;
    if (dev_param(frame, a) || ble_link_view(a, &v) != PEX_OK || !v.up)
        FAIL("not_connected", "need a connected device");
    int cancel = 0;
    if (pex_json_bool(frame, "params.cancel", &cancel) && cancel) {
        ble_pex_decline(a);
        emit_answered(a, "api");
        snprintf(dst, cap, "{\"declined\":true}");
        return 0;
    }
    int64_t pk = 0;
    if (!pex_json_int(frame, "params.passkey", &pk) || pk < 0 || pk > 999999)
        FAIL("bad_request", "passkey is 0..999999");
    int rc = pex_bt_passkey(a, (uint32_t)pk);
    if (rc == PEX_ESTATE) FAIL("refused", "bond policy is \"never\"");
    if (rc == PEX_ENOENT) FAIL("not_connected", "need a connected device");
    if (rc != PEX_OK) FAIL("bad_request", "no passkey request pending");
    emit_answered(a, "api");
    snprintf(dst, cap, "{\"supplied\":true}");
    return 0;
}

static int op_bond_confirm(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    ble_link_view_t v;
    if (dev_param(frame, a) || ble_link_view(a, &v) != PEX_OK || !v.up)
        FAIL("not_connected", "need a connected device");
    int accept = 0;
    pex_json_bool(frame, "params.accept", &accept);
    int rc = pex_bt_confirm(a, accept ? 1 : 0);
    if (rc == PEX_ESTATE) FAIL("refused", "bond policy is \"never\"");
    if (rc == PEX_ENOENT) FAIL("not_connected", "need a connected device");
    if (rc != PEX_OK) FAIL("failed", "no numeric comparison pending");
    emit_answered(a, "api");
    snprintf(dst, cap, accept ? "{\"accepted\":true}" : "{\"accepted\":false}");
    return 0;
}

static int op_bond_io(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    char io[24];
    int have_io = pex_json_str(frame, "params.io_capability", io, sizeof io);
    int mb = 0;
    int mitm = pex_json_bool(frame, "params.mitm", &mb) ? (mb ? 1 : 0) : -1;
    if (have_io || mitm >= 0) {
        const char *was_io = ble_pex_io_name();
        int was_mitm = ble_pex_mitm() ? 1 : 0;
        if (pex_bt_set_io(have_io ? io : NULL, mitm) != PEX_OK) {
            FAIL("bad_request",
                 "io_capability is no_input_no_output|display_only|display_yes_no|keyboard_only|keyboard_display");
        }
        if (ble_pex_cfg_save() != PEX_OK) {
            pex_bt_set_io(was_io, was_mitm);
            FAIL("fs_error", "could not save cfg/bt.json");
        }
    }
    snprintf(dst, cap,
             "{\"io_capability\":\"%s\",\"mitm\":%s,\"options\":"
             "[\"no_input_no_output\",\"display_only\",\"display_yes_no\",\"keyboard_only\",\"keyboard_display\"]}",
             ble_pex_io_name(), ble_pex_mitm() ? "true" : "false");
    return 0;
}

static int op_bond_list(char *dst, size_t cap) {
    size_t n = (size_t)snprintf(dst, cap,
        "{\"policy\":\"%s\",\"io_capability\":\"%s\",\"mitm\":%s,\"bonds\":",
        ble_pex_policy_name(), ble_pex_io_name(), ble_pex_mitm() ? "true" : "false");
    if (n + 2 < cap) {
        int k = ble_pex_bonds_json(dst + n, cap - n - 1);
        if (k > 0) n += (size_t)k;
    }
    snprintf(dst + n, cap - n, "}");
    return 0;
}

static int op_bond_remove(const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    uint8_t a[6];
    if (dev_param(frame, a) || pex_bt_forget(a) != PEX_OK)
        FAIL("not_found", "no stored bond for that device");
    snprintf(dst, cap, "{\"removed\":true}");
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
    else if (!strcmp(op, "gatt.mtu")) rc = op_gatt_mtu(frame, dst, cap, err, code);
    else if (!strcmp(op, "bt.state")) rc = op_state(dst, cap);
    else if (!strcmp(op, "bt.mtu")) rc = op_mtu(frame, dst, cap, err, code);
    else if (!strcmp(op, "bt.discoverable")) rc = op_discoverable(frame, dst, cap, err, code);
    else if (!strcmp(op, "bt.smp")) rc = op_smp(frame, dst, cap, err, code);
    else if (!strcmp(op, "bt.scan_rate")) rc = op_scan_rate(frame, dst, cap, err, code);
    else if (!strcmp(op, "bond.policy")) rc = op_bond_policy(frame, dst, cap, err, code);
    else if (!strcmp(op, "bond.pair")) rc = op_bond_pair(frame, dst, cap, err, code);
    else if (!strcmp(op, "bond.passkey")) rc = op_bond_passkey(frame, dst, cap, err, code);
    else if (!strcmp(op, "bond.confirm")) rc = op_bond_confirm(frame, dst, cap, err, code);
    else if (!strcmp(op, "bond.io")) rc = op_bond_io(frame, dst, cap, err, code);
    else if (!strcmp(op, "bond.list")) rc = op_bond_list(dst, cap);
    else if (!strcmp(op, "bond.remove")) rc = op_bond_remove(frame, dst, cap, err, code);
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
        origin_clear(e->addr);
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
        web_link_origin_t *orig = origin_for(e->addr, false);
        if (e->kind == PEX_BT_READ && e->status) {
            snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"op\":\"read\",\"chr\":%d,\"att_error\":%d}",
                     a, e->chr, e->status & 0xff);
            if (orig && pipe_ref_valid(orig->read_origin)) {
                (void)http_api_emit_to(orig->read_origin, orig->read_rid, "gatt.op_failed", ev);
            } else {
                http_api_emit("gatt.op_failed", ev);
            }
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
        if (e->kind == PEX_BT_READ) {
            if (orig && pipe_ref_valid(orig->read_origin)) {
                (void)http_api_emit_to(orig->read_origin, orig->read_rid, "char.value", ev);
            } else {
                http_api_emit_bit(TOPIC_BIT_GATT_RAW, PIPE_RATE_MED, "char.value", ev);
            }
        } else {
            ble_link_view_t v;
            bool pex_owned = (ble_link_view(e->addr, &v) == PEX_OK && v.module);
            if (!pex_owned && orig && pipe_ref_valid(orig->sub_origin)) {
                (void)http_api_emit_to(orig->sub_origin, 0, "char.value", ev);
            } else {
                http_api_emit_bit(TOPIC_BIT_GATT_RAW, PIPE_RATE_HIGH, "char.value", ev);
            }
        }
        break;
    }
    case PEX_BT_WRITE:
        if (e->status) {
            web_link_origin_t *orig = origin_for(e->addr, false);
            snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"op\":\"write\",\"chr\":%d,\"att_error\":%d}",
                     a, e->chr, e->status & 0xff);
            if (orig && pipe_ref_valid(orig->write_origin)) {
                (void)http_api_emit_to(orig->write_origin, orig->write_rid, "gatt.op_failed", ev);
            } else {
                http_api_emit("gatt.op_failed", ev);
            }
        }
        break;
    case PEX_BT_JUST_WORKS:
        snprintf(ev, sizeof ev, "{\"addr\":\"%s\"}", a);
        http_api_emit("security.just_works", ev);
        break;
    case PEX_BT_PASSKEY:
        snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"action\":\"input\"}", a);
        http_api_emit("security.passkey_request", ev);
        break;
    case PEX_BT_PASSKEY_DISP:
        if (e->data && e->len >= sizeof(uint32_t)) {
            uint32_t num = 0;
            memcpy(&num, e->data, sizeof num);
            snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"action\":\"display\",\"number\":%lu}",
                     a, (unsigned long)num);
            http_api_emit("security.passkey_display", ev);
        }
        break;
    case PEX_BT_CONFIRM: {
        uint32_t num = 0;
        if (e->data && e->len >= sizeof num) memcpy(&num, e->data, sizeof num);
        snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"action\":\"compare\",\"number\":%lu}",
                 a, (unsigned long)num);
        http_api_emit("security.numeric_comparison", ev);
        break;
    }
    case PEX_BT_BONDED:
        snprintf(ev, sizeof ev, "{\"addr\":\"%s\"}", a);
        http_api_emit("security.bonded", ev);
        break;
    case PEX_BT_PAIR_FAIL: {
        int reason = e->status & 0xff;
        if (reason == 0 && strcmp(ble_pex_policy_name(), "never") == 0) {
            snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"policy\":\"never\"}", a);
            http_api_emit("security.required", ev);
        }
        snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"status\":%d,\"reason\":%d}",
                 a, reason ? reason : 1, reason);
        http_api_emit("security.failed", ev);
        break;
    }
    default:
        break;
    }
}

static void on_mtu_done(const ble_mtu_result_t *r) {
    if (!r) return;
    static char ev[256];
    char a[18];
    pex_bt_addr_str(r->addr, a);
    snprintf(ev, sizeof ev,
             "{\"addr\":\"%s\",\"previous\":%u,\"requested\":%u,\"mtu\":%u,"
             "\"changed\":%s,\"status\":\"%s\",\"message\":\"%s\"}",
             a, (unsigned)r->previous, (unsigned)r->requested, (unsigned)r->mtu,
             r->changed ? "true" : "false", r->status, r->message);
    web_link_origin_t *orig = origin_for(r->addr, false);
    if (orig && pipe_ref_valid(orig->mtu_origin)) {
        (void)http_api_emit_to(orig->mtu_origin, orig->mtu_rid, "gatt.mtu", ev);
    } else {
        http_api_emit("gatt.mtu", ev);
    }
}

static void on_sec_cb(const uint8_t addr[6], int kind, uint32_t value, const char *detail) {
    static char ev[160];
    char a[18];
    pex_bt_addr_str(addr, a);
    if (kind == BLE_SEC_CB_DISP) {
        snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"action\":\"display\",\"number\":%lu}",
                 a, (unsigned long)value);
        http_api_emit("security.passkey_display", ev);
    } else if (kind == BLE_SEC_CB_REQUIRED) {
        snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"att_error\":%lu,\"policy\":\"%s\"}",
                 a, (unsigned long)value, detail && *detail ? detail : ble_pex_policy_name());
        http_api_emit("security.required", ev);
    } else if (kind == BLE_SEC_CB_ANSWERED) {
        snprintf(ev, sizeof ev, "{\"addr\":\"%s\",\"by\":\"%s\"}",
                 a, detail && *detail ? detail : "script");
        http_api_emit("security.answered", ev);
    }
}

void ble_web_start(void) {
    /* Called from app_main: pex_self() is NULL, so this is a host listener
     * that no module unload removes. */
    ble_pex_set_mtu_cb(on_mtu_done);
    ble_pex_set_sec_cb(on_sec_cb);
    if (pex_bt_listen(NULL, on_event, NULL) < 0)
        http_api_emit("log", "{\"msg\":\"ble_web: no listener slot\"}");
}

#else

bool ble_web_owns(const char *op) {
    return op && (strcmp(op, "bt.discoverable") == 0 || strcmp(op, "bt.smp") == 0);
}
int ble_web_op(const char *op, const char *frame, char *dst, size_t cap, const char **err, const char **code) {
    if (op && strcmp(op, "bt.discoverable") == 0) {
        int b = 0;
        char ms[24];
        int64_t iv = 0;
        if (pex_json_bool(frame, "params.ble", &b) ||
            pex_json_str(frame, "params.ble_mode", ms, sizeof ms) ||
            pex_json_int(frame, "params.ble_boot_timeout_s", &iv) ||
            pex_json_int(frame, "params.ble_adv_interval_ms", &iv)) {
            *code = "unsupported";
            *err = "BLE peripheral not enabled in this build";
            return -1;
        }
        if (pex_json_bool(frame, "params.classic", &b)) {
            *code = "unsupported";
            *err = "Bluetooth Classic not enabled in this build";
            return -1;
        }
        snprintf(dst, cap,
                 "{\"ble_supported\":false,\"ble\":false,\"ble_active\":false,"
                 "\"ble_mode\":\"never\",\"ble_boot_timeout_s\":300,\"ble_boot_remaining_s\":0,"
                 "\"ble_adv_interval_ms\":100,\"wireguard_supported\":"
#if CONFIG_BTGW_WIREGUARD
                 "true"
#else
                 "false"
#endif
                 ","
                 "\"ble_smp_supported\":false,\"ble_smp\":false,"
                 "\"ble_ws_supported\":false,\"ble_ws\":false,"
                 "\"classic_supported\":false,\"classic\":false}");
        return 0;
    }
    if (op && strcmp(op, "bt.smp") == 0) {
        int b = 0;
        if (pex_json_bool(frame, "params.enabled", &b) && b) {
            *code = "unsupported";
            *err = "BLE peripheral not enabled in this build";
            return -1;
        }
        snprintf(dst, cap, "{\"supported\":false,\"enabled\":false}");
        return 0;
    }
    (void)frame; (void)dst; (void)cap; (void)code;
    *err = "not supported on this image";
    return -1;
}
void ble_web_start(void) {}

#endif

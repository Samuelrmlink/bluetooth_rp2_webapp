/*
 * Dual-Role BLE Peripheral Demo PEX Module (ble_periph_demo)
 *
 * Exercises the BT host API v1.5 composable peripheral features on RP2040,
 * RP2350, ESP32-C5, and ESP32-C6 alongside System MCUmgr SMP and simultaneous
 * BLE Central links:
 *   - Dynamic reaction to PEX_BT_PERIPH_STATE runtime ON/OFF notifications
 *     (from user toggle or wifi/wireguard/recent_boot policy changes)
 *   - Structured registration rejection inspection via pex_gatt_last_error()
 *   - Composable 128-bit service:  a1b2c3d4-0001-4000-8000-00805f9b34fb
 *     - ...0002: cached READ | WRITE | NOTIFY | INDICATE
 *     - ...0003: on-demand read callback (pex_gatt_on_read) returning live stats
 *     - ...0004: WRITE_NO_RSP echo -> notifies ...0002
 *   - Composable broadcast UUID registration via pex_gatt_advertise_service()
 *   - WebSocket bus ops:
 *       ble_demo.status   -> JSON stats, registration & peripheral state
 *       ble_demo.notify   -> {"text":"..."} broadcast notify on ...0002
 *       ble_demo.indicate -> {"device":"AA:BB:..","text":"..."} indicate on ...0002
 *       ble_demo.beacon   -> {"text":"...","duration_ms":3000,"interval_ms":100}
 *       ble_demo.interval -> {"min_ms":200,"max_ms":200} (0,0 restores default)
 *       ble_demo.test_rej -> {"kind":"reserved"|"smp_dup"|"chr_dup"|"svc_dup"}
 */
#include "pex.h"
#include <string.h>

static const char DEMO_SVC_UUID[]  = "a1b2c3d4-0001-4000-8000-00805f9b34fb";
static const char DEMO_RW_UUID[]   = "a1b2c3d4-0002-4000-8000-00805f9b34fb";
static const char DEMO_DYN_UUID[]  = "a1b2c3d4-0003-4000-8000-00805f9b34fb";
static const char DEMO_CMD_UUID[]  = "a1b2c3d4-0004-4000-8000-00805f9b34fb";
static const char DEMO_BOND_UUID[] = "a1b2c3d4-0005-4000-8000-00805f9b34fb";
static const char SMP_SVC_UUID[]   = "8d53dc1d-1db7-4cd3-868b-8a527460aa84";
static const char SMP_CHR_UUID[]   = "da2e7828-fbce-4e01-ae9e-261174997c48";
static const char NUS_SVC_UUID[]   = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";
static const char NUS_RX_UUID[]    = "6e400002-b5a3-f393-e0a9-e50e24dcca9e";
static const char NUS_TX_UUID[]    = "6e400003-b5a3-f393-e0a9-e50e24dcca9e";

static int s_running;
static int s_listen_id;
static int s_ble_registered;
static int s_chr_rw   = -1;
static int s_chr_dyn  = -1;
static int s_chr_cmd  = -1;
static int s_chr_bond = -1;
static uint32_t s_reads;
static uint32_t s_writes;
static uint32_t s_ind_done;
static uint32_t s_periph_ups;
static uint32_t s_central_ups;
static uint32_t s_state_events;
static int s_last_state_flags;
static char s_last_mode[24];
static int s_last_rej_code;
static char s_last_rej_msg[96];
static uint8_t s_last_peer[6];
static int s_have_peer;
static char s_last_write[64];

static size_t append_str(char *dst, size_t cap, size_t off, const char *s) {
    while (*s && off + 1 < cap) { dst[off++] = *s++; }
    if (cap) { dst[off] = '\0'; }
    return off;
}

static size_t append_json_str(char *dst, size_t cap, size_t off, const char *s) {
    off = append_str(dst, cap, off, "\"");
    for (; *s && off + 2 < cap; s++) {
        if (*s == '"' || *s == '\\') { dst[off++] = '\\'; }
        dst[off++] = *s;
    }
    off = append_str(dst, cap, off, "\"");
    return off;
}

static size_t append_u32(char *dst, size_t cap, size_t off, uint32_t v) {
    char tmp[12];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v && n < (int)sizeof tmp);
    while (n > 0 && off + 1 < cap) { dst[off++] = tmp[--n]; }
    if (cap) { dst[off] = '\0'; }
    return off;
}

static size_t append_i32(char *dst, size_t cap, size_t off, int32_t v) {
    if (v < 0) {
        off = append_str(dst, cap, off, "-");
        return append_u32(dst, cap, off, (uint32_t)(-(v + 1)) + 1u);
    }
    return append_u32(dst, cap, off, (uint32_t)v);
}

static int on_dyn_read(void *arg, const pex_gatt_read_t *req) {
    (void)arg;
    if (!req || !req->out || req->max_len == 0) { return PEX_EINVAL; }
    s_reads++;
    char buf[96];
    size_t n = 0;
    n = append_str(buf, sizeof buf, n, "up=");
    n = append_u32(buf, sizeof buf, n, pex_ms());
    n = append_str(buf, sizeof buf, n, ",r=");
    n = append_u32(buf, sizeof buf, n, s_reads);
    n = append_str(buf, sizeof buf, n, ",w=");
    n = append_u32(buf, sizeof buf, n, s_writes);
    n = append_str(buf, sizeof buf, n, ",s=");
    int subs = (s_chr_rw >= 0) ? pex_gatt_subs(NULL, s_chr_rw) : 0;
    n = append_i32(buf, sizeof buf, n, subs < 0 ? 0 : subs);
    if (req->offset >= n) { return 0; }
    size_t avail = n - req->offset;
    if (avail > req->max_len) { avail = req->max_len; }
    memcpy(req->out, buf + req->offset, avail);
    return (int)avail;
}

static void record_rej(void) {
    s_last_rej_code = pex_gatt_last_error(s_last_rej_msg, sizeof s_last_rej_msg);
}

static int try_register_ble(void) {
    int rc = pex_gatt_begin();
    if (rc != PEX_OK) {
        record_rej();
        pex_log(PEX_LOG_INFO, "ble_periph_demo: GATT rejected (%d, rej=%d: %s)",
                rc, s_last_rej_code, s_last_rej_msg);
        return rc;
    }
    rc = pex_gatt_service(DEMO_SVC_UUID);
    if (rc != PEX_OK) { record_rej(); pex_gatt_reset(); return rc; }

    static const uint8_t init_val[] = "hello-btgw";
    pex_gatt_set(init_val, (uint16_t)(sizeof init_val - 1));
    s_chr_rw = pex_gatt_characteristic(DEMO_RW_UUID, 0x02 | 0x08 | 0x10 | 0x20);
    s_chr_dyn = pex_gatt_characteristic(DEMO_DYN_UUID, 0x02);
    s_chr_cmd = pex_gatt_characteristic(DEMO_CMD_UUID, 0x04 | 0x08);
    static const uint8_t bond_val[] = "bonded-secret";
    pex_gatt_set(bond_val, (uint16_t)(sizeof bond_val - 1));
    s_chr_bond = pex_gatt_characteristic(DEMO_BOND_UUID,
                                         0x02 | 0x08 | PEX_GATT_READ_BOND | PEX_GATT_WRITE_BOND);
    if (s_chr_rw < 0 || s_chr_dyn < 0 || s_chr_cmd < 0 || s_chr_bond < 0) {
        record_rej();
        pex_gatt_reset();
        s_chr_rw = s_chr_dyn = s_chr_cmd = s_chr_bond = -1;
        return PEX_ENOMEM;
    }
    rc = pex_gatt_commit();
    if (rc != PEX_OK) {
        record_rej();
        pex_gatt_reset();
        s_chr_rw = s_chr_dyn = s_chr_cmd = s_chr_bond = -1;
        return rc;
    }
    pex_gatt_on_read(s_chr_dyn, on_dyn_read, NULL);
    pex_gatt_advertise_service(DEMO_SVC_UUID, 1);
    s_ble_registered = 1;
    s_last_rej_code = PEX_GATT_REJ_NONE;
    s_last_rej_msg[0] = '\0';
    pex_log(PEX_LOG_INFO, "ble_periph_demo: BLE service registered (rw=%d dyn=%d cmd=%d bond=%d)",
            s_chr_rw, s_chr_dyn, s_chr_cmd, s_chr_bond);
    return PEX_OK;
}

static void on_bt_event(void *arg, const pex_bt_event_t *e) {
    (void)arg;
    if (!s_running || !e) { return; }
    switch (e->kind) {
    case PEX_BT_PERIPH_STATE: {
        s_state_events++;
        s_last_state_flags = e->status;
        size_t ml = e->len < sizeof s_last_mode - 1 ? e->len : sizeof s_last_mode - 1;
        if (ml && e->data) { memcpy(s_last_mode, e->data, ml); }
        s_last_mode[ml] = '\0';
        int enabled = (e->status & PEX_BT_PERIPH_ENABLED) != 0;
        pex_log(PEX_LOG_INFO, "ble_periph_demo: periph state=0x%x mode=%s enabled=%d",
                (unsigned)e->status, s_last_mode, enabled);
        if (enabled && !s_ble_registered) {
            try_register_ble();
        } else if (!enabled && s_ble_registered) {
            pex_gatt_reset();
            s_ble_registered = 0;
            s_chr_rw = s_chr_dyn = s_chr_cmd = s_chr_bond = -1;
            pex_log(PEX_LOG_INFO, "ble_periph_demo: unregistered BLE service (peripheral disabled)");
        }
        break;
    }
    case PEX_BT_LINK_UP:
        if (e->status == 1) {
            s_periph_ups++;
            memcpy(s_last_peer, e->addr, 6);
            s_have_peer = 1;
            pex_log(PEX_LOG_INFO, "ble_periph_demo: peripheral peer connected (role=%d)",
                    pex_bt_role(e->addr));
        } else {
            s_central_ups++;
        }
        break;
    case PEX_BT_LINK_DOWN:
        if (s_have_peer && memcmp(s_last_peer, e->addr, 6) == 0) {
            s_have_peer = 0;
        }
        break;
    case PEX_BT_LOCAL_WRITE:
        if (e->chr == s_chr_rw || e->chr == s_chr_cmd) {
            s_writes++;
            size_t n = e->len;
            if (n >= sizeof s_last_write) { n = sizeof s_last_write - 1; }
            if (n && e->data) { memcpy(s_last_write, e->data, n); }
            s_last_write[n] = '\0';
            if (e->chr == s_chr_cmd && s_chr_rw >= 0 && e->data && e->len) {
                pex_gatt_notify(NULL, s_chr_rw, e->data, e->len);
            }
        }
        break;
    case PEX_BT_LOCAL_SUB:
        if (e->chr == s_chr_rw) {
            pex_log(PEX_LOG_INFO, "ble_periph_demo: chr_rw sub mode=%d", (int)e->status);
        }
        break;
    case PEX_BT_LOCAL_IND_DONE:
        if (e->chr == s_chr_rw && e->status == 0) {
            s_ind_done++;
        }
        break;
    default:
        break;
    }
}

static int op_status(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg; (void)params;
    int subs = (s_chr_rw >= 0) ? pex_gatt_subs(NULL, s_chr_rw) : 0;
    int role = s_have_peer ? pex_bt_role(s_last_peer) : 0;
    int pstate = pex_bt_periph_state();
    size_t n = 0;
    n = append_str(reply, cap, n, "{\"ble_registered\":");
    n = append_str(reply, cap, n, s_ble_registered ? "true" : "false");
    n = append_str(reply, cap, n, ",\"periph_state\":");
    n = append_i32(reply, cap, n, pstate);
    n = append_str(reply, cap, n, ",\"state_events\":");
    n = append_u32(reply, cap, n, s_state_events);
    n = append_str(reply, cap, n, ",\"last_mode\":");
    n = append_json_str(reply, cap, n, s_last_mode);
    n = append_str(reply, cap, n, ",\"rej_code\":");
    n = append_i32(reply, cap, n, s_last_rej_code);
    n = append_str(reply, cap, n, ",\"rej_msg\":");
    n = append_json_str(reply, cap, n, s_last_rej_msg);
    n = append_str(reply, cap, n, ",\"chr_rw\":");
    n = append_i32(reply, cap, n, s_chr_rw);
    n = append_str(reply, cap, n, ",\"chr_dyn\":");
    n = append_i32(reply, cap, n, s_chr_dyn);
    n = append_str(reply, cap, n, ",\"chr_cmd\":");
    n = append_i32(reply, cap, n, s_chr_cmd);
    n = append_str(reply, cap, n, ",\"reads\":");
    n = append_u32(reply, cap, n, s_reads);
    n = append_str(reply, cap, n, ",\"writes\":");
    n = append_u32(reply, cap, n, s_writes);
    n = append_str(reply, cap, n, ",\"subs\":");
    n = append_i32(reply, cap, n, subs < 0 ? 0 : subs);
    n = append_str(reply, cap, n, ",\"ind_done\":");
    n = append_u32(reply, cap, n, s_ind_done);
    n = append_str(reply, cap, n, ",\"periph_ups\":");
    n = append_u32(reply, cap, n, s_periph_ups);
    n = append_str(reply, cap, n, ",\"central_ups\":");
    n = append_u32(reply, cap, n, s_central_ups);
    n = append_str(reply, cap, n, ",\"last_peer_role\":");
    n = append_i32(reply, cap, n, role);
    n = append_str(reply, cap, n, "}");
    return (int)n;
}

static int op_notify(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char txt[128] = "ping";
    if (params) { pex_json_str(params, "text", txt, sizeof txt); }
    int rc = pex_gatt_notify(NULL, s_chr_rw, txt, (uint16_t)strlen(txt));
    if (rc < 0) {
        append_str(reply, cap, 0, "notify failed");
        return rc;
    }
    size_t n = 0;
    n = append_str(reply, cap, n, "{\"sent\":");
    n = append_i32(reply, cap, n, rc);
    n = append_str(reply, cap, n, "}");
    return (int)n;
}

static int op_indicate(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char txt[128] = "ind", dev[24] = "";
    uint8_t addr[6];
    if (params) {
        pex_json_str(params, "text", txt, sizeof txt);
        pex_json_str(params, "device", dev, sizeof dev);
    }
    if (dev[0]) {
        if (pex_bt_addr(dev, addr) != PEX_OK) {
            append_str(reply, cap, 0, "invalid device addr");
            return PEX_EINVAL;
        }
    } else if (s_have_peer) {
        memcpy(addr, s_last_peer, 6);
    } else {
        append_str(reply, cap, 0, "no peripheral peer connected");
        return PEX_ENOENT;
    }
    int rc = pex_gatt_indicate(addr, s_chr_rw, txt, (uint16_t)strlen(txt));
    if (rc < 0) {
        append_str(reply, cap, 0, "indicate failed");
        return rc;
    }
    size_t n = 0;
    n = append_str(reply, cap, n, "{\"sent\":");
    n = append_i32(reply, cap, n, rc);
    n = append_str(reply, cap, n, "}");
    return (int)n;
}

static int op_beacon(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char txt[24] = "BTGW-MESH";
    int64_t dur = 3000, iv = 100;
    if (params) {
        pex_json_str(params, "text", txt, sizeof txt);
        pex_json_int(params, "duration_ms", &dur);
        pex_json_int(params, "interval_ms", &iv);
    }
    size_t tlen = strlen(txt);
    if (tlen > 24) { tlen = 24; }
    /* AD structure: Manufacturer Specific Data (0xFF), Company ID 0xFFFF + text */
    uint8_t pkt[31];
    pkt[0] = (uint8_t)(3 + tlen);
    pkt[1] = 0xFF;
    pkt[2] = 0xFF;
    pkt[3] = 0xFF;
    if (tlen) { memcpy(pkt + 4, txt, tlen); }
    uint16_t plen = (uint16_t)(4 + tlen);
    int rc = pex_adv_beacon(pkt, plen, (uint32_t)dur, (uint16_t)iv);
    if (rc != PEX_OK) {
        append_str(reply, cap, 0, "pex_adv_beacon failed");
        return rc;
    }
    size_t n = 0;
    n = append_str(reply, cap, n, "{\"beaconing\":true,\"len\":");
    n = append_u32(reply, cap, n, plen);
    n = append_str(reply, cap, n, ",\"duration_ms\":");
    n = append_u32(reply, cap, n, (uint32_t)dur);
    n = append_str(reply, cap, n, "}");
    return (int)n;
}

static int op_interval(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    int64_t mn = 0, mx = 0;
    if (params) {
        pex_json_int(params, "min_ms", &mn);
        pex_json_int(params, "max_ms", &mx);
    }
    int rc = pex_adv_set_interval((uint16_t)mn, (uint16_t)mx);
    if (rc != PEX_OK) {
        append_str(reply, cap, 0, "invalid interval");
        return rc;
    }
    size_t n = 0;
    n = append_str(reply, cap, n, "{\"min_ms\":");
    n = append_u32(reply, cap, n, (uint32_t)mn);
    n = append_str(reply, cap, n, ",\"max_ms\":");
    n = append_u32(reply, cap, n, (uint32_t)mx);
    n = append_str(reply, cap, n, "}");
    return (int)n;
}

/* Exercises GATT rejection diagnostics without clobbering active committed services. */
static int op_test_rej(void *arg, const char *params, char *reply, size_t cap) {
    (void)arg;
    char kind[24] = "reserved";
    if (params) { pex_json_str(params, "kind", kind, sizeof kind); }
    int rc = pex_gatt_begin();
    if (rc == PEX_OK) {
        if (strcmp(kind, "reserved") == 0) {
            rc = pex_gatt_service("1800");
        } else if (strcmp(kind, "smp_dup") == 0) {
            rc = pex_gatt_service(SMP_SVC_UUID);
        } else if (strcmp(kind, "nus_dup") == 0) {
            rc = pex_gatt_service(NUS_SVC_UUID);
        } else if (strcmp(kind, "smp_chr_dup") == 0) {
            rc = pex_gatt_service("ccc0");
            if (rc == PEX_OK) { rc = pex_gatt_characteristic(SMP_CHR_UUID, 0x04 | 0x10); }
        } else if (strcmp(kind, "nus_chr_dup") == 0) {
            rc = pex_gatt_service("ccc0");
            if (rc == PEX_OK) { rc = pex_gatt_characteristic(NUS_TX_UUID, 0x10); }
            if (rc >= 0) { rc = pex_gatt_characteristic(NUS_RX_UUID, 0x08); }
        } else if (strcmp(kind, "svc_dup") == 0) {
            rc = pex_gatt_service("ccc0");
            if (rc == PEX_OK) { rc = pex_gatt_service("ccc0"); }
        } else if (strcmp(kind, "chr_dup") == 0) {
            rc = pex_gatt_service("ccc0");
            if (rc == PEX_OK) {
                int c1 = pex_gatt_characteristic("ccc1", 0x02);
                rc = (c1 >= 0) ? pex_gatt_characteristic("ccc1", 0x02) : c1;
            }
        }
    }
    char msg[96];
    int rej = pex_gatt_last_error(msg, sizeof msg);
    size_t n = 0;
    n = append_str(reply, cap, n, "{\"rc\":");
    n = append_i32(reply, cap, n, rc);
    n = append_str(reply, cap, n, ",\"rej_code\":");
    n = append_i32(reply, cap, n, rej);
    n = append_str(reply, cap, n, ",\"rej_msg\":");
    n = append_json_str(reply, cap, n, msg);
    n = append_str(reply, cap, n, "}");
    return (int)n;
}

static void cleanup(void) {
    s_running = 0;
    s_ble_registered = 0;
    pex_bus_op_remove("ble_demo.status");
    pex_bus_op_remove("ble_demo.notify");
    pex_bus_op_remove("ble_demo.indicate");
    pex_bus_op_remove("ble_demo.beacon");
    pex_bus_op_remove("ble_demo.interval");
    pex_bus_op_remove("ble_demo.test_rej");
    if (s_listen_id > 0) {
        pex_bt_unlisten(s_listen_id);
        s_listen_id = 0;
    }
    pex_gatt_reset();
    s_chr_rw = s_chr_dyn = s_chr_cmd = -1;
}

static int start_demo(void) {
    cleanup();
    s_reads = s_writes = s_ind_done = s_periph_ups = s_central_ups = 0;
    s_state_events = 0;
    s_last_state_flags = pex_bt_periph_state();
    s_last_mode[0] = '\0';
    s_last_rej_code = PEX_GATT_REJ_NONE;
    s_last_rej_msg[0] = '\0';
    s_have_peer = 0;
    s_last_write[0] = '\0';

    s_running = 1;
    s_listen_id = pex_bt_listen(NULL, on_bt_event, NULL);
    pex_bus_op("ble_demo.status", op_status, NULL);
    pex_bus_op("ble_demo.notify", op_notify, NULL);
    pex_bus_op("ble_demo.indicate", op_indicate, NULL);
    pex_bus_op("ble_demo.beacon", op_beacon, NULL);
    pex_bus_op("ble_demo.interval", op_interval, NULL);
    pex_bus_op("ble_demo.test_rej", op_test_rej, NULL);

    /* Attempt BLE registration immediately; if peripheral mode is currently off,
     * stay running and auto-register on PEX_BT_PERIPH_STATE when enabled! */
    try_register_ble();
    return PEX_OK;
}

int pex_main(const pex_host_t *host, uint32_t reason, void *arg) {
    (void)host; (void)arg;
    switch (reason) {
    case PEX_APP_RUN:
        return start_demo();
    case PEX_APP_STOP:
    case PEX_DEINIT:
        cleanup();
        return PEX_OK;
    default:
        return PEX_OK;
    }
}

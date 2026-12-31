/*
 * Host unit tests for separated, persistent BLE Peripheral & Classic
 * Discoverable controls across all compile-time feature combinations:
 *   - TEST_BT_PERIPHERAL=0, TEST_BT_CLASSIC=0, TEST_BT_CLASSIC_NAP=0
 *   - TEST_BT_PERIPHERAL=1, TEST_BT_CLASSIC=0, TEST_BT_CLASSIC_NAP=0
 *   - TEST_BT_PERIPHERAL=1, TEST_BT_CLASSIC=1, TEST_BT_CLASSIC_NAP=0
 *   - TEST_BT_PERIPHERAL=1, TEST_BT_CLASSIC=1, TEST_BT_CLASSIC_NAP=1
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <autoconf.h>
#include <btstack.h>
#include <pico/time.h>
#include "api/api.h"
#include "api/ops.h"
#include "bt/bt.h"
#include "bt/registry.h"
#include "bt/le/central.h"
#include "bt/le/gattdb.h"
#include "bt/le/bond.h"
#include "bt/le/gattserver.h"
#include "config/config.h"
#if CONFIG_BT_PERIPHERAL
#include "bt/le/peripheral.h"
#endif
#if CONFIG_BT_CLASSIC
#include "bt/classic/spp.h"
#endif
#if CONFIG_BT_CLASSIC_NAP
#include "bt/classic/nap.h"
#endif

static int g_checks, g_failed;
#define CHECK(c, msg) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)

/* ---- fake BTstack state ---- */
static btstack_packet_callback_registration_t *g_hci_cbs[8];
static int g_hci_cb_n;
static int g_adv_enabled;
static int g_adv_enable_calls;
static int g_adv_disable_calls;
static int g_adv_params_calls;
static uint8_t g_last_adv[31];
static uint8_t g_last_adv_len;
static uint8_t g_last_scan[31];
static uint8_t g_last_scan_len;
static int g_classic_disc_ctrl = -1;
static int g_classic_disc_calls;
static uint16_t g_le_mtu = 255;

void hci_add_event_handler(btstack_packet_callback_registration_t *cb) {
    if (g_hci_cb_n < 8) { g_hci_cbs[g_hci_cb_n++] = cb; }
}
static void emit_hci_state(uint8_t st) {
    uint8_t pkt[3] = { BTSTACK_EVENT_STATE, 1, st };
    for (int i = 0; i < g_hci_cb_n; i++) {
        g_hci_cbs[i]->callback(HCI_EVENT_PACKET, 0, pkt, sizeof pkt);
    }
}
#if CONFIG_BT_PERIPHERAL
static void emit_hci_cmd_complete(uint16_t opcode, uint8_t status) {
    uint8_t pkt[6] = {
        HCI_EVENT_COMMAND_COMPLETE, 4, 1,
        (uint8_t)(opcode & 0xFFu), (uint8_t)(opcode >> 8),
        status
    };
    for (int i = 0; i < g_hci_cb_n; i++) {
        g_hci_cbs[i]->callback(HCI_EVENT_PACKET, 0, pkt, sizeof pkt);
    }
}
static void emit_hci_le_adv_set_terminated(void) {
    uint8_t pkt[8] = { HCI_EVENT_LE_META, 6, 0x12u, 0x00u, 0x00u, 0x40u, 0x00u, 0x00u };
    for (int i = 0; i < g_hci_cb_n; i++) {
        g_hci_cbs[i]->callback(HCI_EVENT_PACKET, 0, pkt, sizeof pkt);
    }
}
static bool ad_find(const uint8_t *buf, uint8_t len, uint8_t ad_type,
                    const uint8_t **val_out, uint8_t *vlen_out) {
    uint8_t i = 0;
    while (i + 1 < len) {
        uint8_t fl = buf[i];
        if (fl == 0 || i + 1 + fl > len) { break; }
        if (buf[i + 1] == ad_type) {
            if (val_out)  { *val_out = buf + i + 2; }
            if (vlen_out) { *vlen_out = (uint8_t)(fl - 1); }
            return true;
        }
        i = (uint8_t)(i + 1 + fl);
    }
    return false;
}
#endif
void hci_power_control(int mode) { (void)mode; }
void l2cap_init(void) {}
uint16_t l2cap_max_mtu(void) { return 255; }
uint16_t l2cap_max_le_mtu(void) { return g_le_mtu; }
void l2cap_set_max_le_mtu(uint16_t mtu) { g_le_mtu = mtu; }
void sm_init(void) {}
void gatt_client_init(void) {}
uint8_t gatt_client_get_mtu(hci_con_handle_t h, uint16_t *mtu) { (void)h; *mtu = g_le_mtu; return 0; }
void gap_local_bd_addr(bd_addr_t addr) {
    uint8_t a[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
    memcpy(addr, a, 6);
}
const char *bd_addr_to_str(const bd_addr_t addr) {
    static char s[18];
    snprintf(s, sizeof s, "%02X:%02X:%02X:%02X:%02X:%02X",
             addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
    return s;
}
void gap_advertisements_set_params(uint16_t imin, uint16_t imax, uint8_t type,
                                   uint8_t own_addr_type, bd_addr_t direct_addr,
                                   uint8_t channel_map, uint8_t filter_policy) {
    (void)imin; (void)imax; (void)type; (void)own_addr_type;
    (void)direct_addr; (void)channel_map; (void)filter_policy;
    g_adv_params_calls++;
}
void gap_advertisements_set_data(uint8_t len, uint8_t *data) {
    g_last_adv_len = len;
    if (len) { memcpy(g_last_adv, data, len); }
}
void gap_scan_response_set_data(uint8_t len, uint8_t *data) {
    g_last_scan_len = len;
    if (len) { memcpy(g_last_scan, data, len); }
}
void gap_advertisements_enable(int enabled) {
    g_adv_enabled = enabled ? 1 : 0;
    if (enabled) { g_adv_enable_calls++; } else { g_adv_disable_calls++; }
}
void gap_random_address_set(const bd_addr_t addr) { (void)addr; }
void gap_discoverable_control(uint8_t enable) {
    g_classic_disc_ctrl = enable ? 1 : 0;
    g_classic_disc_calls++;
}

/* ---- fake config file store ---- */
static char g_bt_cfg[512];
static bool g_bt_cfg_exists;
static int g_cfg_write_calls;

/* ---- fake clock and launch gates ---- */
static uint32_t g_now_ms = 1000;
absolute_time_t get_absolute_time(void) { return g_now_ms; }
uint32_t to_ms_since_boot(absolute_time_t t) { return t; }
bool launch_gate_wifi_up(void) { return true; }
bool launch_gate_wg_up(void) { return false; }

bool cfg_file_read(const char *path, char *buf, size_t cap) {
    if (strcmp(path, "cfg/bt.json") != 0 || !g_bt_cfg_exists) { return false; }
    snprintf(buf, cap, "%s", g_bt_cfg);
    return true;
}
bool cfg_file_write(const char *path, const char *data) {
    g_cfg_write_calls++;
    if (strcmp(path, "cfg/bt.json") != 0) { return false; }
    snprintf(g_bt_cfg, sizeof g_bt_cfg, "%s", data);
    g_bt_cfg_exists = true;
    return true;
}

/* ---- fake API helpers ---- */
static char g_scratch[4096];
static char g_reply_buf[1024];
static bool g_reply_ok;
static char g_reply_err_code[64];
static char g_reply_err_msg[128];

char *api_scratch(void) { return g_scratch; }
size_t api_scratch_size(void) { return sizeof g_scratch; }
void api_emit(const char *topic, const char *json) { (void)topic; (void)json; }
size_t api_json_escape(char *dst, size_t cap, const char *src) {
    snprintf(dst, cap, "%s", src ? src : "");
    return strlen(dst);
}
void api_reply_ok(api_reply_fn reply, void *ctx, long id, const char *result_json) {
    (void)reply; (void)ctx; (void)id;
    g_reply_ok = true;
    snprintf(g_reply_buf, sizeof g_reply_buf, "%s", result_json ? result_json : "null");
}
void api_reply_err(api_reply_fn reply, void *ctx, long id, const char *code, const char *msg) {
    (void)reply; (void)ctx; (void)id;
    g_reply_ok = false;
    snprintf(g_reply_err_code, sizeof g_reply_err_code, "%s", code ? code : "");
    snprintf(g_reply_err_msg, sizeof g_reply_err_msg, "%s", msg ? msg : "");
}

static const char *json_find(const char *json, const char *key) {
    if (!json) { return NULL; }
    char pat[40];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) { return NULL; }
    p += strlen(pat);
    while (*p == ' ' || *p == '\t') p++;
    if (*p != ':') { return NULL; }
    p++;
    while (*p == ' ' || *p == '\t') p++;
    return p;
}
bool api_json_str(const char *json, const char *key, char *out, size_t cap) {
    const char *p = json_find(json, key);
    if (!p || *p != '"') { return false; }
    p++;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) { out[n++] = *p++; }
    out[n] = 0;
    return *p == '"';
}
bool api_json_int(const char *json, const char *key, long *out) {
    const char *p = json_find(json, key);
    if (!p) { return false; }
    char *end = NULL;
    long v = strtol(p, &end, 0);
    if (end == p) { return false; }
    *out = v;
    return true;
}
bool api_json_bool(const char *json, const char *key, bool *out) {
    const char *p = json_find(json, key);
    if (!p) { return false; }
    if (strncmp(p, "true", 4) == 0) { *out = true; return true; }
    if (strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

/* ---- stubs for linked BT submodules ---- */
void bt_registry_reset(void) {}
size_t bt_registry_count(void) { return 0; }
bt_device_t *bt_registry_at(size_t i) { (void)i; return NULL; }
bt_device_t *bt_registry_by_handle(uint16_t h) { (void)h; return NULL; }
bt_device_t *bt_registry_by_str(const char *s, bt_transport_t t) { (void)s; (void)t; return NULL; }
size_t bt_device_json(const bt_device_t *d, char *out, size_t cap) { (void)d; (void)out; (void)cap; return 0; }
static le_scan_rate_t g_scan_rate = { 100, 30, 150, 30, 2 };
void le_scan_rate_get(le_scan_rate_t *out) { if (out) { *out = g_scan_rate; } }
bool le_scan_rate_set(const le_scan_rate_t *in) {
    if (!in || in->idle_window_ms > in->idle_interval_ms || in->conn_window_ms > in->conn_interval_ms) {
        return false;
    }
    g_scan_rate = *in;
    return true;
}
void le_central_init(void) {}
bool le_radio_busy(void) { return false; }
bool le_scanning(void) { return false; }
bool le_scan_start(const le_scan_filter_t *f, uint32_t d) { (void)f; (void)d; return true; }
void le_scan_stop(void) {}
bool le_bringup_busy(void) { return false; }
bool le_connect(const uint8_t *addr, uint8_t addr_type) { (void)addr; (void)addr_type; return false; }
bool le_disconnect(const uint8_t *addr) { (void)addr; return false; }
void le_on_connected(uint16_t h, const uint8_t *a, uint8_t t) { (void)h; (void)a; (void)t; }
void le_on_connect_failed(uint8_t s, const uint8_t *a) { (void)s; (void)a; }
void le_on_disconnected(uint16_t h, uint8_t r) { (void)h; (void)r; }
void le_on_incoming(uint16_t h, const uint8_t *a, uint8_t t) { (void)h; (void)a; (void)t; }
static int g_central_links;
int le_link_count(void) {
#if CONFIG_BT_PERIPHERAL
    return g_central_links + bt_adv_periph_link_count();
#else
    return g_central_links;
#endif
}
int le_role(const uint8_t *a) { (void)a; return 0; }
gattdb_t *le_db_for(uint16_t h) { (void)h; return NULL; }
int le_read(const uint8_t *a, uint8_t s, uint8_t c) { (void)a; (void)s; (void)c; return -1; }
int le_write(const uint8_t *a, uint8_t s, uint8_t c, const uint8_t *v, uint16_t l, bool w, bool p) {
    (void)a; (void)s; (void)c; (void)v; (void)l; (void)w; (void)p; return -1;
}
int le_subscribe(const uint8_t *a, uint8_t s, uint8_t c, int m) { (void)a; (void)s; (void)c; (void)m; return -1; }
int le_request_mtu(const uint8_t *a, uint16_t w, uint16_t *o) { (void)a; (void)w; if (o) { *o = g_le_mtu; } return -1; }
size_t gattdb_summary_json(const gattdb_t *db, char *o, size_t c) { (void)db; (void)o; (void)c; return 0; }
size_t gattdb_service_json(const gattdb_t *db, uint8_t s, char *o, size_t c) { (void)db; (void)s; (void)o; (void)c; return 0; }
bool gattdb_resolve_chr(const gattdb_t *db, const char *p, uint8_t *s, uint8_t *c) { (void)db; (void)p; (void)s; (void)c; return false; }
bool gattdb_find_chr(const gattdb_t *db, const char *su, const char *cu, int i, uint8_t *s, uint8_t *c) {
    (void)db; (void)su; (void)cu; (void)i; (void)s; (void)c; return false;
}
void bond_init(void) {}
bond_policy_t bond_policy(void) { return (bond_policy_t)0; }
const char *bond_policy_name(bond_policy_t p) { (void)p; return "on_demand"; }
bool bond_set_policy(const char *n) { (void)n; return true; }
bool bond_request(uint16_t h) { (void)h; return false; }
bool bond_supply_passkey(uint16_t h, uint32_t p, const char *s) { (void)h; (void)p; (void)s; return true; }
bool bond_confirm(uint16_t h, bool a, const char *s) { (void)h; (void)a; (void)s; return true; }
bool bond_decline(uint16_t h, const char *s) { (void)h; (void)s; return true; }
bool bond_set_io(const char *io, int mitm) { (void)io; (void)mitm; return true; }
const char *bond_io_name(void) { return "no_input_no_output"; }
bool bond_mitm(void) { return false; }
size_t bond_list_json(char *o, size_t c) { snprintf(o, c, "[]"); return 2; }
bool bond_forget(const char *a) { (void)a; return false; }
static bool g_smp_on;
static const char *g_gatt_name = CONFIG_NET_HOSTNAME;
void gatt_server_init(const char *n) { (void)n; g_smp_on = false; }
const char *gatt_server_get_name(void) { return g_gatt_name; }
bool gatt_server_set_smp(bool en, const char **e) { (void)e; g_smp_on = en; return true; }
bool gatt_server_smp_enabled(void) { return g_smp_on; }
static bool g_ws_on = true;
bool gatt_server_set_ws(bool en, const char **e) { (void)e; g_ws_on = en; return true; }
bool gatt_server_ws_enabled(void) { return g_ws_on; }
int gatt_server_last_rej(const char **msg) { if (msg) { *msg = ""; } return GATTS_REJ_NONE; }
void gatt_server_set_ws_handler(gatts_ws_rx_fn_t fn) { (void)fn; }
void gatt_server_ws_poll(void) {}
void gatt_server_ws_send_line(uint16_t con, const char *line) { (void)con; (void)line; }
bool gatt_server_ws_get_sub_mask(uint16_t con, uint16_t *out) { (void)con; if (out) { *out = 0; } return false; }
bool gatt_server_ws_set_sub_mask(uint16_t con, uint16_t mask) { (void)con; (void)mask; return false; }
pipe_sub_t *gatt_server_ws_pipe_sub(uint16_t con) { (void)con; return NULL; }
pipe_ref_t gatt_server_ws_pipe_ref(uint16_t con) { (void)con; pipe_ref_t none = {0, 0, 0, 0}; return none; }
void gatt_server_reset_all_links(void) {}
void api_handle_text(const char *text, api_reply_fn reply, void *ctx) { (void)text; (void)reply; (void)ctx; }
size_t gatt_server_json(char *o, size_t c) { snprintf(o, c, "{}"); return 2; }
void gatt_server_begin(void) {}
bool gatt_server_add_service(const char *u, const char **e) { (void)u; (void)e; return true; }
bool gatt_server_add_characteristic(const char *u, uint16_t p, const uint8_t *i, uint16_t l, uint16_t *h, const char **e) {
    (void)u; (void)p; (void)i; (void)l; (void)h; (void)e; return true;
}
bool gatt_server_commit(const char **e) { (void)e; return true; }

#if CONFIG_BT_CLASSIC
void classic_init(void) {}
bool classic_radio_busy(void) { return false; }
void op_classic_scan(const char *p, api_reply_fn r, void *c, long id) { (void)p; (void)r; (void)c; (void)id; }
void op_classic_connect(const char *p, api_reply_fn r, void *c, long id) { (void)p; (void)r; (void)c; (void)id; }
void op_classic_state(const char *p, api_reply_fn r, void *c, long id) { (void)p; (void)r; (void)c; (void)id; }
void op_classic_disconnect(const char *p, api_reply_fn r, void *c, long id) { (void)p; (void)r; (void)c; (void)id; }
void op_classic_send(const char *p, api_reply_fn r, void *c, long id) { (void)p; (void)r; (void)c; (void)id; }
void op_classic_pin(const char *p, api_reply_fn r, void *c, long id) { (void)p; (void)r; (void)c; (void)id; }
void op_classic_passkey(const char *p, api_reply_fn r, void *c, long id) { (void)p; (void)r; (void)c; (void)id; }
void op_classic_confirm(const char *p, api_reply_fn r, void *c, long id) { (void)p; (void)r; (void)c; (void)id; }
#endif

#if CONFIG_BT_CLASSIC_NAP
static bool g_nap_listen = true;
static int g_nap_set_calls;
void nap_init(void) { g_nap_listen = true; }
bool nap_discoverable_get(void) { return g_nap_listen; }
void nap_discoverable_set(bool on) { g_nap_listen = on; g_nap_set_calls++; }
void op_classic_nap(const char *p, api_reply_fn r, void *c, long id) { (void)p; (void)r; (void)c; (void)id; }
#endif

extern const op_module_t op_module_bt;

static op_fn find_op(const char *name) {
    for (int i = 0; op_module_bt.ops[i].name; i++) {
        if (strcmp(op_module_bt.ops[i].name, name) == 0) {
            return op_module_bt.ops[i].fn;
        }
    }
    return NULL;
}

static void call_op(const char *name, const char *params) {
    op_fn fn = find_op(name);
    CHECK(fn != NULL, "op registered");
    g_reply_ok = false;
    g_reply_buf[0] = 0;
    g_reply_err_code[0] = 0;
    g_reply_err_msg[0] = 0;
    if (fn) { fn(params, NULL, NULL, 1); }
}

static bool json_eq_bool(const char *json, const char *key, bool expect) {
    bool v = !expect;
    return api_json_bool(json, key, &v) && v == expect;
}

int main(void) {
    g_bt_cfg_exists = false;
    g_bt_cfg[0] = 0;
    g_cfg_write_calls = 0;

    bt_init();
    bt_power_on_tick();
    emit_hci_state(HCI_STATE_WORKING);

    /* 1. Default query state (new boards default to recent_boot 300s when BT_PERIPHERAL=1) */
    call_op("bt.discoverable", "{}");
    CHECK(g_reply_ok, "query bt.discoverable ok");
    CHECK(json_eq_bool(g_reply_buf, "ble_supported", CONFIG_BT_PERIPHERAL ? true : false), "ble_supported matches config");
#if CONFIG_BT_PERIPHERAL
    CHECK(json_eq_bool(g_reply_buf, "ble", true), "ble defaults to true (recent_boot 300s)");
    CHECK(json_eq_bool(g_reply_buf, "ble_active", true), "ble_active starts true in recent_boot window");
    CHECK(strstr(g_reply_buf, "\"ble_mode\":\"recent_boot\"") != NULL, "ble_mode defaults to recent_boot");
    CHECK(strstr(g_reply_buf, "\"ble_boot_timeout_s\":300") != NULL, "ble_boot_timeout_s defaults to 300");
    CHECK(g_adv_enabled == 1 && g_adv_enable_calls == 1, "recent_boot starts BLE adv on boot");
#else
    CHECK(json_eq_bool(g_reply_buf, "ble", false), "ble defaults to false when !BT_PERIPHERAL");
    CHECK(json_eq_bool(g_reply_buf, "ble_active", false), "ble_active defaults to false");
    CHECK(g_adv_enabled == 0 && g_adv_enable_calls == 0, "no BLE adv started when !BT_PERIPHERAL");
#endif
    CHECK(json_eq_bool(g_reply_buf, "classic_supported", CONFIG_BT_CLASSIC ? true : false), "classic_supported matches config");
#if CONFIG_BT_CLASSIC_NAP
    CHECK(json_eq_bool(g_reply_buf, "classic", true), "classic reflects NAP default listen=true");
#else
    CHECK(json_eq_bool(g_reply_buf, "classic", false), "classic defaults to false without NAP");
#endif

    /* 2. bt.state includes compact flags */
    call_op("bt.state", "{}");
    CHECK(g_reply_ok, "bt.state ok");
    CHECK(json_eq_bool(g_reply_buf, "ble_peripheral", CONFIG_BT_PERIPHERAL ? true : false), "bt.state ble_peripheral");
#if CONFIG_BT_PERIPHERAL
    CHECK(json_eq_bool(g_reply_buf, "ble_discoverable", true), "bt.state ble_discoverable reflects recent_boot");
#endif
#if CONFIG_BT_CLASSIC
    CHECK(json_eq_bool(g_reply_buf, "classic_discoverable", CONFIG_BT_CLASSIC_NAP ? true : false), "bt.state classic_discoverable");
#endif

    /* 3. BLE set / unsupported / persistence / PEX coexistence */
#if !CONFIG_BT_PERIPHERAL
    call_op("bt.discoverable", "{\"ble\":true}");
    CHECK(!g_reply_ok && strcmp(g_reply_err_code, "unsupported") == 0, "ble set unsupported when !BT_PERIPHERAL");
#else
    int writes_before = g_cfg_write_calls;
    call_op("bt.discoverable", "{\"ble\":true}");
    CHECK(g_reply_ok, "ble=true ok");
    CHECK(json_eq_bool(g_reply_buf, "ble", true), "ble is true");
    CHECK(json_eq_bool(g_reply_buf, "ble_active", true), "ble_active is true immediately");
    CHECK(g_adv_enabled == 1, "controller advertising enabled");
    CHECK(g_cfg_write_calls == writes_before, "no synchronous flash write inside WS callback");

    bt_power_on_tick();
    CHECK(g_cfg_write_calls == writes_before + 1, "deferred write flushed in bt_power_on_tick");
    CHECK(g_bt_cfg_exists && json_eq_bool(g_bt_cfg, "ble_discoverable", true), "cfg/bt.json persisted ble_discoverable=true");

    /* Disable BLE discoverable */
    writes_before = g_cfg_write_calls;
    call_op("bt.discoverable", "{\"ble\":false}");
    CHECK(g_reply_ok, "ble=false ok");
    CHECK(json_eq_bool(g_reply_buf, "ble", false), "ble is false");
    CHECK(json_eq_bool(g_reply_buf, "ble_active", false), "ble_active is false immediately");
    CHECK(g_adv_enabled == 0, "controller advertising disabled");
    CHECK(g_cfg_write_calls == writes_before, "deferred write on ble=false");
    bt_power_on_tick();
    CHECK(g_cfg_write_calls == writes_before + 1, "flushed ble=false");
    CHECK(json_eq_bool(g_bt_cfg, "ble_discoverable", false), "cfg/bt.json persisted ble_discoverable=false");

    /* Custom PEX advertising works while ble_discoverable is false, and is not clobbered by ble=true */
    const uint8_t custom_adv[] = { 0x02, 0x01, 0x06, 0x04, 0x09, 'P', 'E', 'X' };
    CHECK(bt_adv_data(custom_adv, sizeof custom_adv, NULL, 0) == 0, "bt_adv_data ok");
    CHECK(bt_adv_start(0, 0) == 0, "bt_adv_start ok");
    CHECK(bt_adv_is_active() && !bt_adv_is_discoverable(), "custom PEX adv active while discoverable=false");
    CHECK(g_last_adv_len == sizeof custom_adv && memcmp(g_last_adv, custom_adv, sizeof custom_adv) == 0, "custom adv payload sent");

    call_op("bt.discoverable", "{\"ble\":true}");
    CHECK(g_reply_ok && json_eq_bool(g_reply_buf, "ble", true) && json_eq_bool(g_reply_buf, "ble_active", true), "ble=true while PEX active");
    CHECK(g_last_adv_len == sizeof custom_adv && memcmp(g_last_adv, custom_adv, sizeof custom_adv) == 0, "custom PEX adv not clobbered");

    bt_adv_stop();
    CHECK(!bt_adv_is_active() && g_adv_enabled == 0, "bt_adv_stop stops advertising");

    /* Re-enabling discoverable after bt_adv_stop resumes default advertising */
    call_op("bt.discoverable", "{\"ble\":true}");
    CHECK(g_reply_ok && bt_adv_is_active() && g_adv_enabled == 1, "ble=true after bt_adv_stop starts default adv");
    CHECK(g_last_adv_len >= 3 && g_last_adv[0] == 2 && g_last_adv[1] == BLUETOOTH_DATA_TYPE_FLAGS, "default adv payload restored");

    /* Separate bt.smp toggle persists independently of ble_discoverable */
    call_op("bt.smp", "{\"enabled\":true}");
    CHECK(g_reply_ok && json_eq_bool(g_reply_buf, "enabled", true) && g_smp_on, "bt.smp enabled ok");
    bt_power_on_tick();
    CHECK(json_eq_bool(g_bt_cfg, "ble_smp", true), "cfg/bt.json persisted ble_smp=true");
    call_op("bt.smp", "{\"enabled\":false}");
    CHECK(g_reply_ok && json_eq_bool(g_reply_buf, "enabled", false) && !g_smp_on, "bt.smp disabled ok");

    /* Reboot simulation: persisted ble_discoverable=true starts adv on HCI_STATE_WORKING */
    bt_power_on_tick();
    CHECK(json_eq_bool(g_bt_cfg, "ble_discoverable", true), "saved ble_discoverable=true");
    emit_hci_state(HCI_STATE_OFF);
    CHECK(!bt_adv_is_active(), "adv cleared on HCI off");
    g_hci_cb_n = 0;
    bt_adv_set_discoverable(false); /* reset RAM state before simulated reboot */
    bt_init();
    CHECK(bt_adv_is_discoverable() && !bt_adv_is_active(), "loaded ble_discoverable=true before HCI working");
    emit_hci_state(HCI_STATE_WORKING);
    CHECK(bt_adv_is_active() && g_adv_enabled == 1, "persisted ble_discoverable=true starts adv on HCI_STATE_WORKING");

    /* 3b. Primary ADV packs Shortened Local Name (0x08) alongside 128-bit UUID
     *     while ScanRsp carries Complete Local Name (0x09). */
    g_ws_on = true;
    g_smp_on = false;
    g_gatt_name = "btgw-fruitjam";
    bt_adv_refresh();
    {
        const uint8_t *v = NULL;
        uint8_t vl = 0;
        CHECK(g_last_adv_len == 31, "primary ADV uses full 31 bytes with Flags + UUID128 + Short Name");
        CHECK(ad_find(g_last_adv, g_last_adv_len, 0x07, &v, &vl) && vl == 16 && v[0] == 0x9e && v[15] == 0x6e,
              "primary ADV includes NUS 128-bit UUID");
        CHECK(ad_find(g_last_adv, g_last_adv_len, BLUETOOTH_DATA_TYPE_SHORTENED_LOCAL_NAME, &v, &vl) &&
              vl == 8 && memcmp(v, "btgw-fru", 8) == 0,
              "primary ADV includes 8-byte Shortened Local Name (0x08)");
        CHECK(ad_find(g_last_scan, g_last_scan_len, BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME, &v, &vl) &&
              vl == 13 && memcmp(v, "btgw-fruitjam", 13) == 0,
              "ScanRsp carries full Complete Local Name (0x09)");
    }
    /* Short name (<= 8 bytes) uses Complete Local Name (0x09) in primary ADV too */
    g_gatt_name = "fruit";
    bt_adv_refresh();
    {
        const uint8_t *v = NULL;
        uint8_t vl = 0;
        CHECK(ad_find(g_last_adv, g_last_adv_len, BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME, &v, &vl) &&
              vl == 5 && memcmp(v, "fruit", 5) == 0,
              "primary ADV uses Complete Local Name (0x09) when name fits in <= 8 bytes");
        CHECK(ad_find(g_last_scan, g_last_scan_len, BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME, &v, &vl) &&
              vl == 5 && memcmp(v, "fruit", 5) == 0,
              "ScanRsp also carries Complete Local Name (0x09)");
    }
    g_gatt_name = CONFIG_NET_HOSTNAME;
    bt_adv_refresh();

    /* 3c. HCI LE_Set_Advertising_Enable (0x200A) failure clears bt_adv_is_active()
     *     and automatically retries/recovers after backoff in bt_peripheral_tick(). */
    CHECK(bt_adv_is_active(), "adv active before HCI enable failure test");
    {
        int en0 = g_adv_enable_calls;
        int dis0 = g_adv_disable_calls;
        int prm0 = g_adv_params_calls;
        emit_hci_cmd_complete(0x200Au, 0x0Cu /* Command Disallowed */);
        CHECK(!bt_adv_is_active(), "0x200A failure clears bt_adv_is_active()");

        /* Before 250ms backoff expires, tick must NOT re-enable yet */
        g_now_ms += 100u;
        bt_peripheral_tick();
        CHECK(!bt_adv_is_active() && g_adv_enable_calls == en0, "backoff holds off retry before 250ms");

        /* Once backoff elapses, tick automatically restarts via set_params + enable(1)
         * without synchronous enable(0) before enable(1). */
        g_now_ms += 200u;
        bt_peripheral_tick();
        CHECK(bt_adv_is_active() && g_adv_enabled == 1, "adv automatically recovered after 250ms backoff");
        CHECK(g_adv_enable_calls == en0 + 1 && g_adv_params_calls == prm0 + 1,
              "recovery re-issued set_params and enable(1)");
        CHECK(g_adv_disable_calls == dis0, "recovery did not emit synchronous enable(0) before enable(1)");

        /* Second consecutive failure doubles backoff to 500ms */
        int en1 = g_adv_enable_calls;
        emit_hci_cmd_complete(0x200Au, 0x07u /* Memory Capacity Exceeded */);
        CHECK(!bt_adv_is_active(), "second 0x200A failure clears active flag");
        g_now_ms += 300u;
        bt_peripheral_tick();
        CHECK(!bt_adv_is_active() && g_adv_enable_calls == en1, "second failure waits 500ms backoff");
        g_now_ms += 250u;
        bt_peripheral_tick();
        CHECK(bt_adv_is_active() && g_adv_enable_calls == en1 + 1, "second failure recovered after 500ms backoff");

        /* Command Complete success resets backoff */
        emit_hci_cmd_complete(0x200Au, 0x00u);
        CHECK(bt_adv_is_active(), "0x200A success keeps adv active");

        /* LE Advertising Set Terminated (0x12) triggers clean restart */
        int en2 = g_adv_enable_calls;
        int prm2 = g_adv_params_calls;
        emit_hci_le_adv_set_terminated();
        CHECK(bt_adv_is_active() && g_adv_enable_calls == en2 + 1 && g_adv_params_calls == prm2 + 1,
              "ADV_SET_TERMINATED (0x12) restarts advertising cleanly");
    }

    /* 3d. Total link count (central + peripheral >= CONFIG_BT_MAX_LINKS) pauses
     *     connectable ADV cleanly and resumes immediately on disconnect. */
    g_central_links = 0;
    bt_adv_set_disc_mode(BT_DISC_ALWAYS);
    CHECK(bt_adv_is_active(), "adv active at 0 links");
    g_central_links = 2;
    bt_adv_refresh();
    CHECK(bt_adv_is_active(), "adv stays active with 2 central links (< CONFIG_BT_MAX_LINKS)");
    int periph_slots = CONFIG_BT_MAX_LINKS - g_central_links;
    for (int i = 0; i < periph_slots - 1; i++) {
        bt_adv_on_periph_connect();
        CHECK(bt_adv_is_active(), "adv restarts while total links < CONFIG_BT_MAX_LINKS");
    }
    /* Last slot fills CONFIG_BT_MAX_LINKS -> connectable ADV pauses cleanly */
    bt_adv_on_periph_connect();
    CHECK(!bt_adv_is_active() && g_adv_enabled == 0,
          "connectable adv pauses when central + peripheral == CONFIG_BT_MAX_LINKS");
    /* Disconnecting one peripheral resumes connectable ADV immediately */
    bt_adv_on_periph_disconnect();
    CHECK(bt_adv_is_active() && g_adv_enabled == 1,
          "connectable adv resumes immediately when a link disconnects");
    for (int i = 0; i < periph_slots - 1; i++) {
        bt_adv_on_periph_disconnect();
    }
    g_central_links = 0;
    bt_adv_refresh();
    CHECK(bt_adv_is_active() && bt_adv_periph_link_count() == 0, "all test links cleaned up");
#endif

    /* 4. Classic set / unsupported / NAP sync */
#if !CONFIG_BT_CLASSIC
    call_op("bt.discoverable", "{\"classic\":true}");
    CHECK(!g_reply_ok && strcmp(g_reply_err_code, "unsupported") == 0, "classic set unsupported when !BT_CLASSIC");
#elif CONFIG_BT_CLASSIC_NAP
    call_op("bt.discoverable", "{\"classic\":false}");
    CHECK(g_reply_ok && json_eq_bool(g_reply_buf, "classic", false), "classic=false via NAP");
    CHECK(g_nap_listen == false && g_nap_set_calls == 1, "NAP discoverable updated");
    /* Simulate classic.nap turning listen back on */
    g_nap_listen = true;
    call_op("bt.discoverable", "{}");
    CHECK(g_reply_ok && json_eq_bool(g_reply_buf, "classic", true), "bt.discoverable reflects classic.nap update");
#else
    int cl_writes = g_cfg_write_calls;
    call_op("bt.discoverable", "{\"classic\":true}");
    CHECK(g_reply_ok && json_eq_bool(g_reply_buf, "classic", true), "classic=true without NAP");
    CHECK(g_classic_disc_ctrl == 1, "gap_discoverable_control(1) called");
    CHECK(g_cfg_write_calls == cl_writes, "classic without NAP defers flash write");
    bt_power_on_tick();
    CHECK(g_cfg_write_calls == cl_writes + 1, "classic without NAP flushed in bt_power_on_tick");
    CHECK(json_eq_bool(g_bt_cfg, "classic_discoverable", true), "cfg/bt.json persisted classic_discoverable=true");
    call_op("bt.discoverable", "{\"classic\":false}");
    CHECK(g_reply_ok && json_eq_bool(g_reply_buf, "classic", false) && g_classic_disc_ctrl == 0, "classic=false calls gap_discoverable_control(0)");
#endif

    /* 5. Atomic validation: if both ble and classic passed and one is unsupported, neither changes */
#if CONFIG_BT_PERIPHERAL && !CONFIG_BT_CLASSIC
    call_op("bt.discoverable", "{\"ble\":false}");
    CHECK(g_reply_ok && !bt_adv_is_discoverable(), "reset ble to false");
    call_op("bt.discoverable", "{\"ble\":true,\"classic\":true}");
    CHECK(!g_reply_ok && strcmp(g_reply_err_code, "unsupported") == 0, "combined request with unsupported classic fails");
    CHECK(!bt_adv_is_discoverable(), "failed combined request did not mutate ble");
#endif

    printf("bt_discoverable_test (PERIPH=%d CLASSIC=%d NAP=%d): %d checks, %d failed\n",
           CONFIG_BT_PERIPHERAL, CONFIG_BT_CLASSIC, CONFIG_BT_CLASSIC_NAP, g_checks, g_failed);
    return g_failed ? 1 : 0;
}

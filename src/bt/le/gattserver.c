/*
 * Composable multi-owner LOCAL GATT database (BTstack att_db_util).
 *
 * When CONFIG_BT_PERIPHERAL is off, keeps only the minimal GAP service (zero
 * extra RAM on tight RP2040 images).
 *
 * When CONFIG_BT_PERIPHERAL is on, maintains a structured multi-owner service
 * table so System services (GAP, GATT Service Changed, optional MCUmgr SMP OTA)
 * and runtime PEX module services coexist without overwriting each other.
 * Rebuilding att_db_util refreshes BTstack ATT handles while preserving each
 * characteristic's stable logical chr_id, and notifies subscribed peers via
 * GATT Service Changed (0x2A05).
 */
#include <stdio.h>
#include <string.h>

#include "btstack.h"
#include "bt/le/gattserver.h"
#include "bt/registry.h"
#include "autoconf.h"

#if CONFIG_BT_PERIPHERAL && (CONFIG_OTA || CONFIG_OTA_RP2040)
#include "ota/smp.h"
#define GATTS_HAS_SMP 1
#else
#define GATTS_HAS_SMP 0
#endif

static char s_default_name[32];
static char s_device_name[32];

static gatts_read_trampoline_t s_read_tramp;
static gatts_event_fn_t        s_ev_fn;

void gatt_server_set_hooks(gatts_read_trampoline_t read_tramp, gatts_event_fn_t ev_fn) {
    s_read_tramp = read_tramp;
    s_ev_fn      = ev_fn;
}

const char *gatt_server_get_name(void) { return s_device_name; }

/* "180f" or canonical dashed 128-bit UUID -> u16 (if 16-bit) or u128 (LE wire order). */
static bool parse_uuid(const char *s, uint16_t *u16, uint8_t *u128) {
    if (!s) { return false; }
    size_t n = strlen(s);
    if (n == 4) {
        unsigned v = 0;
        if (sscanf(s, "%4x", &v) != 1) { return false; }
        *u16 = (uint16_t)v;
        return true;
    }
    if (n == 36) {
        unsigned b[16];
        int got = sscanf(s, "%2x%2x%2x%2x-%2x%2x-%2x%2x-%2x%2x-%2x%2x%2x%2x%2x%2x",
                         &b[0],&b[1],&b[2],&b[3],&b[4],&b[5],&b[6],&b[7],
                         &b[8],&b[9],&b[10],&b[11],&b[12],&b[13],&b[14],&b[15]);
        if (got != 16) { return false; }
        /* att_db_util expects little-endian wire order for 128-bit UUIDs. */
        for (int i = 0; i < 16; i++) { u128[i] = (uint8_t)b[15 - i]; }
        *u16 = 0;
        return true;
    }
    return false;
}

#if !CONFIG_BT_PERIPHERAL

static uint16_t att_read_cb(hci_con_handle_t c, uint16_t handle, uint16_t off,
                            uint8_t *buf, uint16_t sz) {
    (void)c; (void)handle; (void)off; (void)buf; (void)sz;
    return 0;
}

static int att_write_cb(hci_con_handle_t c, uint16_t handle, uint16_t mode,
                        uint16_t off, uint8_t *buf, uint16_t sz) {
    (void)c; (void)handle; (void)mode; (void)off; (void)buf; (void)sz;
    return 0;
}

static void build_minimal_db(void) {
    static uint8_t appearance[2] = { 0x00, 0x00 };
    att_db_util_init();
    att_db_util_add_service_uuid16(ORG_BLUETOOTH_SERVICE_GENERIC_ACCESS);
    att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GAP_DEVICE_NAME,
        ATT_PROPERTY_READ, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
        (uint8_t *)s_device_name, (uint16_t)strlen(s_device_name));
    att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GAP_APPEARANCE,
        ATT_PROPERTY_READ, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
        appearance, sizeof appearance);
    att_server_init(att_db_util_get_address(), att_read_cb, att_write_cb);
}

void gatt_server_init(const char *name) {
    snprintf(s_default_name, sizeof s_default_name, "%s", name && *name ? name : "btgw");
    snprintf(s_device_name, sizeof s_device_name, "%s", s_default_name);
    build_minimal_db();
    printf("bt: local GATT database %u bytes (name \"%s\")\n",
           att_db_util_get_size(), s_device_name);
}

bool gatt_server_set_name(const char *name) {
    snprintf(s_device_name, sizeof s_device_name, "%s",
             (name && *name) ? name : s_default_name);
    build_minimal_db();
    return true;
}

bool gatt_server_set_smp(bool enabled, const char **err) {
    (void)enabled;
    if (err) { *err = "BLE peripheral disabled"; }
    return false;
}
bool gatt_server_smp_enabled(void) { return false; }
bool gatt_server_set_ws(bool enabled, const char **err) {
    (void)enabled;
    if (err) { *err = "BLE peripheral disabled"; }
    return false;
}
bool gatt_server_ws_enabled(void) { return false; }
void gatt_server_set_ws_handler(gatts_ws_rx_fn_t fn) { (void)fn; }
void gatt_server_ws_poll(void) {}
void gatt_server_ws_send_line(uint16_t con_handle, const char *line) { (void)con_handle; (void)line; }
void gatt_server_ws_emit(const char *line) { (void)line; }

bool gatt_server_begin_owner(void *owner, const char **err) {
    (void)owner; if (err) { *err = "BLE peripheral disabled"; } return false;
}
bool gatt_server_add_service_owner(void *owner, const char *uuid, const char **err) {
    (void)owner; (void)uuid; if (err) { *err = "BLE peripheral disabled"; } return false;
}
int gatt_server_add_chr_owner(void *owner, const char *uuid, uint16_t properties,
                              const uint8_t *value, uint16_t len,
                              uint16_t *out_handle, const char **err) {
    (void)owner; (void)uuid; (void)properties; (void)value; (void)len; (void)out_handle;
    if (err) { *err = "BLE peripheral disabled"; }
    return -19;
}
bool gatt_server_commit_owner(void *owner, const char **err) {
    (void)owner; if (err) { *err = "BLE peripheral disabled"; } return false;
}
bool gatt_server_remove_owner(void *owner) { (void)owner; return false; }
int gatt_server_update(void *owner, int chr_id, const void *data, uint16_t len) {
    (void)owner; (void)chr_id; (void)data; (void)len; return -19;
}
int gatt_server_on_read(void *owner, int chr_id, void *fn, void *arg) {
    (void)owner; (void)chr_id; (void)fn; (void)arg; return -19;
}
int gatt_server_notify(void *owner, const uint8_t *addr, int chr_id, const void *data, uint16_t len) {
    (void)owner; (void)addr; (void)chr_id; (void)data; (void)len; return -19;
}
int gatt_server_indicate(void *owner, const uint8_t *addr, int chr_id, const void *data, uint16_t len) {
    (void)owner; (void)addr; (void)chr_id; (void)data; (void)len; return -19;
}
int gatt_server_subs(void *owner, const uint8_t *addr, int chr_id) {
    (void)owner; (void)addr; (void)chr_id; return -19;
}
void gatt_server_set_require_bond(bool required) { (void)required; }
bool gatt_server_require_bond(void) { return false; }
void gatt_server_on_disconnect(uint16_t con_handle, const uint8_t *addr) {
    (void)con_handle; (void)addr;
}
void gatt_server_begin(void) {}
bool gatt_server_add_service(const char *uuid, const char **err) {
    (void)uuid; if (err) { *err = "BLE peripheral disabled"; } return false;
}
bool gatt_server_add_characteristic(const char *uuid, uint16_t properties,
                                    const uint8_t *value, uint16_t len,
                                    uint16_t *out_handle, const char **err) {
    (void)uuid; (void)properties; (void)value; (void)len; (void)out_handle;
    if (err) { *err = "BLE peripheral disabled"; }
    return false;
}
bool gatt_server_commit(const char **err) {
    if (err) { *err = "BLE peripheral disabled"; } return false;
}
size_t gatt_server_json(char *dst, size_t cap) {
    return (size_t)snprintf(dst, cap, "{\"bytes\":%u,\"max_bytes\":%u,\"smp\":false,\"entries\":[]}",
                            att_db_util_get_size(), MAX_ATT_DB_SIZE);
}
uint16_t gatt_server_db_size(void) { return att_db_util_get_size(); }

#else /* CONFIG_BT_PERIPHERAL */

#ifndef CONFIG_BT_GATTS_MAX_SVCS
#define CONFIG_BT_GATTS_MAX_SVCS 6
#endif
#ifndef CONFIG_BT_GATTS_MAX_CHARS
#define CONFIG_BT_GATTS_MAX_CHARS 12
#endif
#ifndef CONFIG_BT_MAX_LINKS
#define CONFIG_BT_MAX_LINKS 4
#endif

#define GATTS_MAX_SVCS   CONFIG_BT_GATTS_MAX_SVCS
#define GATTS_MAX_CHARS  CONFIG_BT_GATTS_MAX_CHARS
#define GATTS_MAX_LINKS  CONFIG_BT_MAX_LINKS

#define SMP_SVC_UUID "8d53dc1d-1db7-4cd3-868b-8a527460aa84"
#define SMP_CHR_UUID "da2e7828-fbce-4e01-ae9e-261174997c48"
#define NUS_SVC_UUID "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define NUS_RX_UUID  "6e400002-b5a3-f393-e0a9-e50e24dcca9e"
#define NUS_TX_UUID  "6e400003-b5a3-f393-e0a9-e50e24dcca9e"

typedef struct {
    bool     used;
    void    *owner;
    char     uuid_str[37];
    uint16_t uuid16;
    uint8_t  uuid128[16];
} gatts_svc_t;

typedef struct {
    bool     used;
    void    *owner;
    int8_t   svc_slot;
    char     uuid_str[37];
    uint16_t uuid16;
    uint8_t  uuid128[16];
    uint16_t props;       /* low byte ATT props + high byte GATTS_PERM_* */
    uint16_t val_handle;
    uint16_t cccd_handle;
    uint16_t val_len;
    uint8_t  val[GATTS_VAL_MAX];
    void    *read_fn;
    void    *read_arg;
    uint16_t cccd_con[GATTS_MAX_LINKS];
    uint8_t  cccd_mode[GATTS_MAX_LINKS]; /* 0=off, 1=notify, 2=indicate */
} gatts_chr_t;

typedef struct {
    bool     active;
    void    *owner;
    uint8_t  nsvc;
    uint8_t  nchr;
    gatts_svc_t svc[GATTS_MAX_SVCS];
    struct {
        int8_t   stage_svc;
        int8_t   target_slot;
        char     uuid_str[37];
        uint16_t uuid16;
        uint8_t  uuid128[16];
        uint16_t props;
        uint16_t val_len;
        uint8_t  val[GATTS_VAL_MAX];
    } chr[GATTS_MAX_CHARS];
} gatts_stage_t;

static gatts_svc_t   s_svcs[GATTS_MAX_SVCS];
static gatts_chr_t   s_chrs[GATTS_MAX_CHARS];
static gatts_stage_t s_stage;

static uint16_t s_svc_changed_handle;
static uint16_t s_svc_changed_con[GATTS_MAX_LINKS];
static uint8_t  s_svc_changed_sub[GATTS_MAX_LINKS];

static bool     s_smp_enabled;
static uint16_t s_smp_val_handle;
static uint16_t s_smp_con[GATTS_MAX_LINKS];
static uint8_t  s_smp_sub[GATTS_MAX_LINKS];

static bool     s_ws_enabled;
static uint16_t s_ws_rx_handle;
static uint16_t s_ws_tx_handle;
static uint16_t s_ws_con[GATTS_MAX_LINKS];
static uint8_t  s_ws_sub[GATTS_MAX_LINKS];
static char     s_ws_rx[512];
static uint16_t s_ws_rx_len;
static bool     s_ws_rx_ready;
static hci_con_handle_t s_ws_rx_con;
static gatts_ws_rx_fn_t s_ws_rx_fn;

/* Shared chunked TX notify staging buffer for SMP and BLE-WS (saves 1.6 KB BSS). */
#define BLE_TX_BUF 2048u
static uint8_t  s_ble_tx[BLE_TX_BUF];
static uint16_t s_ble_tx_off;
static uint16_t s_ble_tx_len;
static uint16_t s_ble_tx_handle;
static hci_con_handle_t s_ble_tx_con;
static btstack_context_callback_registration_t s_ble_can_send_cb;

#if GATTS_HAS_SMP
static uint8_t  s_smp_rx[SMP_BUF];
static uint16_t s_smp_rx_len;
static uint16_t s_smp_rx_want;
static hci_con_handle_t s_smp_rx_con;
#endif

/* Cache for on-demand read callbacks across BTstack's two-call read sequence
 * (1st call buf==NULL probes length; 2nd call buf!=NULL copies payload). */
static hci_con_handle_t s_rd_con;
static uint16_t         s_rd_handle;
static uint16_t         s_rd_len;
static bool             s_rd_valid;
static uint8_t          s_rd_tmp[GATTS_VAL_MAX];

static bool s_att_cb_registered;
static bool s_require_bond;

void gatt_server_set_require_bond(bool required) {
    s_require_bond = required;
}

bool gatt_server_require_bond(void) {
    return s_require_bond;
}

/* Enforce per-characteristic active-bond flags (GATTS_PERM_*_BOND) and global
 * bond.policy == "always". Returns 0 if permitted, ATT_ERROR_INSUFFICIENT_AUTHENTICATION
 * (0x05) when the peer has no active bond (telling the Central to initiate bonding), or
 * ATT_ERROR_INSUFFICIENT_ENCRYPTION (0x0F) when already bonded but not yet encrypted. */
static uint8_t gatts_bond_check(hci_con_handle_t con, uint16_t props, bool is_write) {
    bool need_bond = s_require_bond ||
                     (is_write ? ((props & GATTS_PERM_WRITE_BOND) != 0u)
                               : ((props & GATTS_PERM_READ_BOND) != 0u));
    if (!need_bond) { return ATT_ERROR_SUCCESS; }
    if (!gap_bonded(con)) {
        return ATT_ERROR_INSUFFICIENT_AUTHENTICATION;
    }
    if (gap_encryption_key_size(con) == 0u) {
        return ATT_ERROR_INSUFFICIENT_ENCRYPTION;
    }
    return ATT_ERROR_SUCCESS;
}

static uint8_t perm_read_sec(uint16_t props) {
    if (props & GATTS_PERM_READ_AUTH) { return ATT_SECURITY_AUTHENTICATED; }
    if (props & GATTS_PERM_READ_ENC)  { return ATT_SECURITY_ENCRYPTED; }
    return ATT_SECURITY_NONE;
}

static uint8_t perm_write_sec(uint16_t props) {
    if (props & GATTS_PERM_WRITE_AUTH) { return ATT_SECURITY_AUTHENTICATED; }
    if (props & GATTS_PERM_WRITE_ENC)  { return ATT_SECURITY_ENCRYPTED; }
    return ATT_SECURITY_NONE;
}

static bool uuid_eq_ci(const char *a, const char *b) {
    if (!a || !b) { return false; }
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a - 'A' + 'a') : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b - 'A' + 'a') : *b;
        if (ca != cb) { return false; }
        a++; b++;
    }
    return *a == '\0' && *b == '\0';
}

static uint8_t cccd_get(const uint16_t cons[GATTS_MAX_LINKS],
                        const uint8_t modes[GATTS_MAX_LINKS], uint16_t con) {
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (modes[i] && cons[i] == con) { return modes[i]; }
    }
    return 0;
}

static void cccd_set(uint16_t cons[GATTS_MAX_LINKS],
                     uint8_t modes[GATTS_MAX_LINKS], uint16_t con, uint8_t mode) {
    int free_i = -1;
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (modes[i] && cons[i] == con) {
            modes[i] = mode;
            if (!mode) { cons[i] = 0; }
            return;
        }
        if (!modes[i] && free_i < 0) { free_i = i; }
    }
    if (mode && free_i >= 0) {
        cons[free_i]  = con;
        modes[free_i] = mode;
    }
}

static void emit_ev(int kind, const uint8_t *addr, int chr, const uint8_t *data, uint16_t len, int status) {
    if (s_ev_fn) {
        s_ev_fn(kind, addr, chr, data, len, status);
    }
}

static const uint8_t *addr_for_con(hci_con_handle_t con, uint8_t zero_out[6]) {
    bt_device_t *d = bt_registry_by_handle(con);
    if (d) { return d->addr; }
    memset(zero_out, 0, 6);
    return zero_out;
}

static void ble_tx_pump(hci_con_handle_t con);
static void ble_can_send_now(void *ctx) {
    (void)ctx;
    if (s_ble_tx_off < s_ble_tx_len && s_ble_tx_handle) {
        ble_tx_pump(s_ble_tx_con);
    }
}

static void ble_tx_pump(hci_con_handle_t con) {
    if (!s_ble_tx_handle || s_ble_tx_off >= s_ble_tx_len) {
        s_ble_tx_off = 0;
        s_ble_tx_len = 0;
        s_ble_tx_handle = 0;
        return;
    }
    uint16_t mtu = att_server_get_mtu(con);
    uint16_t chunk = (mtu > 3u) ? (uint16_t)(mtu - 3u) : 20u;
    while (s_ble_tx_off < s_ble_tx_len) {
        if (!att_server_can_send_packet_now(con)) {
            s_ble_tx_con = con;
            s_ble_can_send_cb.callback = ble_can_send_now;
            s_ble_can_send_cb.context  = NULL;
            att_server_request_to_send_notification(&s_ble_can_send_cb, con);
            return;
        }
        uint16_t rem = (uint16_t)(s_ble_tx_len - s_ble_tx_off);
        uint16_t n = (rem > chunk) ? chunk : rem;
        uint8_t st = att_server_notify(con, s_ble_tx_handle, s_ble_tx + s_ble_tx_off, n);
        if (st) {
            s_ble_tx_off = 0;
            s_ble_tx_len = 0;
            s_ble_tx_handle = 0;
            return;
        }
        s_ble_tx_off = (uint16_t)(s_ble_tx_off + n);
    }
    s_ble_tx_off = 0;
    s_ble_tx_len = 0;
    s_ble_tx_handle = 0;
}

static uint16_t att_read_cb(hci_con_handle_t con, uint16_t handle, uint16_t off,
                            uint8_t *buf, uint16_t sz) {
    if (s_svc_changed_handle && handle == (uint16_t)(s_svc_changed_handle + 1u)) {
        uint8_t m = cccd_get(s_svc_changed_con, s_svc_changed_sub, con);
        uint8_t raw[2] = { m, 0 };
        if (!buf) { return 2; }
        if (off >= 2) { return 0; }
        uint16_t n = (uint16_t)(2u - off);
        if (n > sz) { n = sz; }
        memcpy(buf, raw + off, n);
        return n;
    }
    if (s_smp_val_handle && handle == (uint16_t)(s_smp_val_handle + 1u)) {
        uint8_t m = cccd_get(s_smp_con, s_smp_sub, con);
        uint8_t raw[2] = { m, 0 };
        if (!buf) { return 2; }
        if (off >= 2) { return 0; }
        uint16_t n = (uint16_t)(2u - off);
        if (n > sz) { n = sz; }
        memcpy(buf, raw + off, n);
        return n;
    }
    if (s_ws_tx_handle && handle == (uint16_t)(s_ws_tx_handle + 1u)) {
        uint8_t m = cccd_get(s_ws_con, s_ws_sub, con);
        uint8_t raw[2] = { m, 0 };
        if (!buf) { return 2; }
        if (off >= 2) { return 0; }
        uint16_t n = (uint16_t)(2u - off);
        if (n > sz) { n = sz; }
        memcpy(buf, raw + off, n);
        return n;
    }

    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        gatts_chr_t *c = &s_chrs[i];
        if (!c->used) { continue; }
        if (c->cccd_handle && handle == c->cccd_handle) {
            uint8_t m = cccd_get(c->cccd_con, c->cccd_mode, con);
            uint8_t raw[2] = { m, 0 };
            if (!buf) { return 2; }
            if (off >= 2) { return 0; }
            uint16_t n = (uint16_t)(2u - off);
            if (n > sz) { n = sz; }
            memcpy(buf, raw + off, n);
            return n;
        }
        if (c->val_handle && handle == c->val_handle) {
            if (!buf) {
                uint8_t berr = gatts_bond_check(con, c->props, false);
                if (berr != ATT_ERROR_SUCCESS) {
                    return (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + berr);
                }
            }
            if (c->read_fn && s_read_tramp) {
                uint8_t zero[6];
                const uint8_t *addr = addr_for_con(con, zero);
                if (!buf) {
                    int rc = s_read_tramp(c->owner, c->read_fn, c->read_arg,
                                          addr, i, off, s_rd_tmp, GATTS_VAL_MAX);
                    if (rc < 0) {
                        s_rd_valid = false;
                        return 0;
                    }
                    if (rc > (int)GATTS_VAL_MAX) { rc = (int)GATTS_VAL_MAX; }
                    s_rd_con    = con;
                    s_rd_handle = handle;
                    s_rd_len    = (uint16_t)rc;
                    s_rd_valid  = true;
                    return s_rd_len;
                }
                if (s_rd_valid && s_rd_con == con && s_rd_handle == handle) {
                    if (off >= s_rd_len) {
                        s_rd_valid = false;
                        return 0;
                    }
                    uint16_t n = (uint16_t)(s_rd_len - off);
                    if (n > sz) { n = sz; }
                    memcpy(buf, s_rd_tmp + off, n);
                    if (off + n >= s_rd_len) { s_rd_valid = false; }
                    return n;
                }
                int rc = s_read_tramp(c->owner, c->read_fn, c->read_arg,
                                      addr, i, off, buf, sz);
                return (rc > 0) ? (uint16_t)rc : 0;
            }
            if (!buf) { return c->val_len; }
            if (off >= c->val_len) { return 0; }
            uint16_t n = (uint16_t)(c->val_len - off);
            if (n > sz) { n = sz; }
            memcpy(buf, c->val + off, n);
            return n;
        }
    }
    return 0;
}

static int att_write_cb(hci_con_handle_t con, uint16_t handle, uint16_t mode,
                        uint16_t off, uint8_t *buf, uint16_t sz) {
    (void)mode;
    if (s_svc_changed_handle && handle == (uint16_t)(s_svc_changed_handle + 1u)) {
        if (off != 0 || sz < 2) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
        cccd_set(s_svc_changed_con, s_svc_changed_sub, con, (uint8_t)(buf[0] & 0x02u));
        return 0;
    }
    if (s_smp_val_handle && handle == (uint16_t)(s_smp_val_handle + 1u)) {
        if (off != 0 || sz < 2) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
        cccd_set(s_smp_con, s_smp_sub, con, (uint8_t)(buf[0] & 0x03u));
        return 0;
    }
    if (s_ws_tx_handle && handle == (uint16_t)(s_ws_tx_handle + 1u)) {
        if (off != 0 || sz < 2) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
        cccd_set(s_ws_con, s_ws_sub, con, (uint8_t)(buf[0] & 0x03u));
        return 0;
    }
    if (s_ws_rx_handle && handle == s_ws_rx_handle) {
        uint8_t berr = gatts_bond_check(con, 0, true);
        if (berr != ATT_ERROR_SUCCESS) { return berr; }
        if (off != 0) { return ATT_ERROR_INVALID_OFFSET; }
        if (s_ws_rx_ready) { return ATT_ERROR_UNLIKELY_ERROR; }
        if (s_ws_rx_len > 0 && s_ws_rx_con != con) { s_ws_rx_len = 0; }
        s_ws_rx_con = con;
        for (uint16_t k = 0; k < sz; k++) {
            char ch = (char)buf[k];
            if (ch == '\r') { continue; }
            if (ch == '\n') {
                if (s_ws_rx_len > 0) {
                    s_ws_rx[s_ws_rx_len] = '\0';
                    s_ws_rx_ready = true;
                    break;
                }
                continue;
            }
            if ((size_t)s_ws_rx_len + 1u >= sizeof s_ws_rx) {
                s_ws_rx_len = 0;
                return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH;
            }
            s_ws_rx[s_ws_rx_len++] = ch;
        }
        return 0;
    }
    if (s_smp_val_handle && handle == s_smp_val_handle) {
#if GATTS_HAS_SMP
        if (off != 0) { return ATT_ERROR_INVALID_OFFSET; }
        if (s_smp_rx_len > 0 && s_smp_rx_con != con) {
            s_smp_rx_len = 0;
            s_smp_rx_want = 0;
        }
        if (s_smp_rx_len == 0) {
            if (sz < 8) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
            uint32_t body = ((uint32_t)buf[2] << 8) | (uint32_t)buf[3];
            uint32_t total = 8u + body;
            if (total > sizeof s_smp_rx) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
            s_smp_rx_want = (uint16_t)total;
            s_smp_rx_con = con;
        }
        if ((uint32_t)s_smp_rx_len + (uint32_t)sz > (uint32_t)s_smp_rx_want) {
            s_smp_rx_len = 0;
            s_smp_rx_want = 0;
            return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH;
        }
        if (sz) { memcpy(s_smp_rx + s_smp_rx_len, buf, sz); }
        s_smp_rx_len = (uint16_t)(s_smp_rx_len + sz);
        if (s_smp_rx_len == s_smp_rx_want) {
            uint16_t flen = s_smp_rx_want;
            s_smp_rx_len = 0;
            s_smp_rx_want = 0;
            size_t n = smp_process(s_smp_rx, flen, s_ble_tx, sizeof s_ble_tx);
            if (n > 0 && n <= sizeof s_ble_tx) {
                s_ble_tx_con = con;
                s_ble_tx_handle = s_smp_val_handle;
                s_ble_tx_off = 0;
                s_ble_tx_len = (uint16_t)n;
                ble_tx_pump(con);
            }
        }
#endif
        return 0;
    }

    uint8_t zero[6];
    const uint8_t *addr = addr_for_con(con, zero);

    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        gatts_chr_t *c = &s_chrs[i];
        if (!c->used) { continue; }
        if (c->cccd_handle && handle == c->cccd_handle) {
            if (off != 0 || sz < 2) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
            uint8_t sub = (uint8_t)(buf[0] & 0x03u);
            cccd_set(c->cccd_con, c->cccd_mode, con, sub);
            emit_ev(27 /* PEX_BT_LOCAL_SUB */, addr, i, NULL, 0, (int)sub);
            return 0;
        }
        if (c->val_handle && handle == c->val_handle) {
            uint8_t berr = gatts_bond_check(con, c->props, true);
            if (berr != ATT_ERROR_SUCCESS) { return berr; }
            if (off != 0) { return ATT_ERROR_INVALID_OFFSET; }
            if (sz > GATTS_VAL_MAX) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
            if (sz) { memcpy(c->val, buf, sz); }
            c->val_len = sz;
            /* Legacy compatibility: if a module manually added the SMP UUID, also handle SMP */
#if GATTS_HAS_SMP
            if (uuid_eq_ci(c->uuid_str, SMP_CHR_UUID)) {
                size_t n = smp_process(buf, sz, s_ble_tx, sizeof s_ble_tx);
                if (n > 0 && n <= 0xFFFFu) {
                    (void)att_server_notify(con, handle, s_ble_tx, (uint16_t)n);
                }
            }
#endif
            emit_ev(26 /* PEX_BT_LOCAL_WRITE */, addr, i, buf, sz, 0);
            return 0;
        }
    }
    return 0;
}

static void att_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (packet_type != HCI_EVENT_PACKET) { return; }
    if (hci_event_packet_get_type(packet) != ATT_EVENT_HANDLE_VALUE_INDICATION_COMPLETE) { return; }
    uint8_t st = att_event_handle_value_indication_complete_get_status(packet);
    hci_con_handle_t con = att_event_handle_value_indication_complete_get_conn_handle(packet);
    uint16_t h = att_event_handle_value_indication_complete_get_attribute_handle(packet);
    uint8_t zero[6];
    const uint8_t *addr = addr_for_con(con, zero);
    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        if (s_chrs[i].used && s_chrs[i].val_handle == h) {
            emit_ev(28 /* PEX_BT_LOCAL_IND_DONE */, addr, i, NULL, 0, (int)st);
            return;
        }
    }
}

static void send_service_changed(void) {
    if (!s_svc_changed_handle) { return; }
    static const uint8_t range[4] = { 0x01, 0x00, 0xFF, 0xFF };
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_svc_changed_sub[i] && s_svc_changed_con[i]) {
            if (att_server_can_send_packet_now(s_svc_changed_con[i])) {
                (void)att_server_indicate(s_svc_changed_con[i], s_svc_changed_handle,
                                          range, sizeof range);
            }
        }
    }
}

static bool rebuild_att_db(bool notify_changed, const char **err) {
    static uint8_t appearance[2] = { 0x00, 0x00 };
    s_rd_valid = false;
    att_db_util_init();

    /* 1. GAP Service (0x1800) */
    att_db_util_add_service_uuid16(ORG_BLUETOOTH_SERVICE_GENERIC_ACCESS);
    att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GAP_DEVICE_NAME,
        ATT_PROPERTY_READ, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
        (uint8_t *)s_device_name, (uint16_t)strlen(s_device_name));
    att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GAP_APPEARANCE,
        ATT_PROPERTY_READ, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
        appearance, sizeof appearance);

    /* 2. GATT Service (0x1801) with Service Changed (0x2A05) */
    att_db_util_add_service_uuid16(ORG_BLUETOOTH_SERVICE_GENERIC_ATTRIBUTE);
    s_svc_changed_handle = att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GATT_SERVICE_CHANGED,
        ATT_PROPERTY_INDICATE | ATT_PROPERTY_DYNAMIC,
        ATT_SECURITY_NONE, ATT_SECURITY_NONE, NULL, 0);

    /* 3. Optional System MCUmgr SMP OTA Service */
    s_smp_val_handle = 0;
#if GATTS_HAS_SMP
    if (s_smp_enabled) {
        uint16_t u16 = 0; uint8_t u128[16];
        if (parse_uuid(SMP_SVC_UUID, &u16, u128)) {
            att_db_util_add_service_uuid128(u128);
            if (parse_uuid(SMP_CHR_UUID, &u16, u128)) {
                uint16_t props = ATT_PROPERTY_DYNAMIC | ATT_PROPERTY_WRITE
                               | ATT_PROPERTY_WRITE_WITHOUT_RESPONSE | ATT_PROPERTY_NOTIFY;
                s_smp_val_handle = att_db_util_add_characteristic_uuid128(
                    u128, props, ATT_SECURITY_NONE, ATT_SECURITY_NONE, NULL, 0);
            }
        }
    }
#endif

    /* 3b. Optional System Nordic UART (NUS) BLE-WS Service */
    s_ws_rx_handle = 0;
    s_ws_tx_handle = 0;
    if (s_ws_enabled) {
        uint16_t u16 = 0; uint8_t u128[16];
        if (parse_uuid(NUS_SVC_UUID, &u16, u128)) {
            att_db_util_add_service_uuid128(u128);
            if (parse_uuid(NUS_RX_UUID, &u16, u128)) {
                uint16_t props = ATT_PROPERTY_DYNAMIC | ATT_PROPERTY_WRITE
                               | ATT_PROPERTY_WRITE_WITHOUT_RESPONSE;
                s_ws_rx_handle = att_db_util_add_characteristic_uuid128(
                    u128, props, ATT_SECURITY_NONE, ATT_SECURITY_NONE, NULL, 0);
            }
            if (parse_uuid(NUS_TX_UUID, &u16, u128)) {
                uint16_t props = ATT_PROPERTY_DYNAMIC | ATT_PROPERTY_NOTIFY;
                s_ws_tx_handle = att_db_util_add_characteristic_uuid128(
                    u128, props, ATT_SECURITY_NONE, ATT_SECURITY_NONE, NULL, 0);
            }
        }
    }

    /* 4. All active composable services (Host & PEX modules) */
    for (int si = 0; si < GATTS_MAX_SVCS; si++) {
        if (!s_svcs[si].used) { continue; }
        if (s_svcs[si].uuid16) {
            att_db_util_add_service_uuid16(s_svcs[si].uuid16);
        } else {
            att_db_util_add_service_uuid128(s_svcs[si].uuid128);
        }
        for (int ci = 0; ci < GATTS_MAX_CHARS; ci++) {
            gatts_chr_t *c = &s_chrs[ci];
            if (!c->used || c->svc_slot != si) { continue; }
            uint16_t att_props = (uint16_t)((c->props & 0xFFu) | ATT_PROPERTY_DYNAMIC);
            uint8_t rsec = perm_read_sec(c->props);
            uint8_t wsec = perm_write_sec(c->props);
            uint16_t vh = c->uuid16
                ? att_db_util_add_characteristic_uuid16(c->uuid16, att_props, rsec, wsec, NULL, 0)
                : att_db_util_add_characteristic_uuid128(c->uuid128, att_props, rsec, wsec, NULL, 0);
            c->val_handle  = vh;
            c->cccd_handle = (att_props & (ATT_PROPERTY_NOTIFY | ATT_PROPERTY_INDICATE))
                             ? (uint16_t)(vh + 1u) : 0u;
        }
    }

    if (att_db_util_get_size() > MAX_ATT_DB_SIZE) {
        if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
        return false;
    }

    att_server_init(att_db_util_get_address(), att_read_cb, att_write_cb);
    if (!s_att_cb_registered) {
        att_server_register_packet_handler(att_packet_handler);
        s_att_cb_registered = true;
    }
    if (notify_changed) {
        send_service_changed();
    }
    return true;
}

void gatt_server_init(const char *name) {
    memset(s_svcs, 0, sizeof s_svcs);
    memset(s_chrs, 0, sizeof s_chrs);
    memset(&s_stage, 0, sizeof s_stage);
    memset(s_svc_changed_con, 0, sizeof s_svc_changed_con);
    memset(s_svc_changed_sub, 0, sizeof s_svc_changed_sub);
    memset(s_smp_con, 0, sizeof s_smp_con);
    memset(s_smp_sub, 0, sizeof s_smp_sub);
    memset(s_ws_con, 0, sizeof s_ws_con);
    memset(s_ws_sub, 0, sizeof s_ws_sub);
    s_smp_enabled = false;
    s_ws_enabled = false;
    s_ws_rx_len = 0;
    s_ws_rx_ready = false;
    s_ble_tx_off = 0;
    s_ble_tx_len = 0;
    s_ble_tx_handle = 0;
    s_att_cb_registered = false;
    snprintf(s_default_name, sizeof s_default_name, "%s", name && *name ? name : "btgw");
    snprintf(s_device_name, sizeof s_device_name, "%s", s_default_name);
    (void)rebuild_att_db(false, NULL);
    printf("bt: local GATT database %u bytes (name \"%s\")\n",
           att_db_util_get_size(), s_device_name);
}

bool gatt_server_set_name(const char *name) {
    snprintf(s_device_name, sizeof s_device_name, "%s",
             (name && *name) ? name : s_default_name);
    return rebuild_att_db(false, NULL);
}

bool gatt_server_set_smp(bool enabled, const char **err) {
#if !GATTS_HAS_SMP
    if (enabled) {
        if (err) { *err = "OTA SMP not built in this image"; }
        return false;
    }
    return true;
#else
    if (s_smp_enabled == enabled) { return true; }
    bool prev = s_smp_enabled;
    s_smp_enabled = enabled;
    if (!rebuild_att_db(true, err)) {
        s_smp_enabled = prev;
        (void)rebuild_att_db(false, NULL);
        return false;
    }
    printf("bt: system MCUmgr BLE SMP %s (%u bytes)\n",
           enabled ? "enabled" : "disabled", att_db_util_get_size());
    return true;
#endif
}

bool gatt_server_smp_enabled(void) {
#if GATTS_HAS_SMP
    return s_smp_enabled;
#else
    return false;
#endif
}

bool gatt_server_set_ws(bool enabled, const char **err) {
    if (s_ws_enabled == enabled) { return true; }
    bool prev = s_ws_enabled;
    s_ws_enabled = enabled;
    if (!rebuild_att_db(true, err)) {
        s_ws_enabled = prev;
        (void)rebuild_att_db(false, NULL);
        return false;
    }
    printf("bt: system NUS BLE-WS %s (%u bytes)\n",
           enabled ? "enabled" : "disabled", att_db_util_get_size());
    return true;
}

bool gatt_server_ws_enabled(void) { return s_ws_enabled; }

void gatt_server_set_ws_handler(gatts_ws_rx_fn_t fn) { s_ws_rx_fn = fn; }

void gatt_server_ws_poll(void) {
    if (!s_ws_rx_ready) { return; }
    hci_con_handle_t con = s_ws_rx_con;
    s_ws_rx_ready = false;
    s_ws_rx_len = 0;
    if (s_ws_rx_fn) {
        s_ws_rx_fn(con, s_ws_rx);
    }
}

void gatt_server_ws_send_line(uint16_t con_handle, const char *line) {
    if (!s_ws_tx_handle || !line || !line[0]) { return; }
    if (!cccd_get(s_ws_con, s_ws_sub, con_handle)) { return; }
    if (s_ble_tx_len != 0) { return; }
    size_t len = strlen(line);
    if (len + 1u > sizeof s_ble_tx) { return; }
    memcpy(s_ble_tx, line, len);
    s_ble_tx[len] = '\n';
    s_ble_tx_con = con_handle;
    s_ble_tx_handle = s_ws_tx_handle;
    s_ble_tx_off = 0;
    s_ble_tx_len = (uint16_t)(len + 1u);
    ble_tx_pump(con_handle);
}

void gatt_server_ws_emit(const char *line) {
    if (!s_ws_tx_handle || !line || !line[0] || s_ble_tx_len != 0) { return; }
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_ws_sub[i] && s_ws_con[i]) {
            gatt_server_ws_send_line(s_ws_con[i], line);
            return;
        }
    }
}

static int s_last_rej;
static const char *s_last_rej_msg;

static void set_rej(int rej, const char *msg, const char **err) {
    s_last_rej = rej;
    s_last_rej_msg = msg;
    if (err) { *err = msg; }
}

int gatt_server_last_rej(const char **msg_out) {
    if (msg_out) { *msg_out = s_last_rej_msg ? s_last_rej_msg : ""; }
    return s_last_rej;
}

static bool uuid_eq(uint16_t a16, const uint8_t a128[16], uint16_t b16, const uint8_t b128[16]) {
    if (a16 || b16) { return a16 == b16; }
    return memcmp(a128, b128, 16) == 0;
}

bool gatt_server_begin_owner(void *owner, const char **err) {
    if (!owner) { owner = GATTS_OWNER_HOST; }
    if (s_stage.active && s_stage.owner != owner) {
        set_rej(GATTS_REJ_BUSY, "another module is currently building GATT services", err);
        return false;
    }
    memset(&s_stage, 0, sizeof s_stage);
    s_stage.active = true;
    s_stage.owner  = owner;
    set_rej(GATTS_REJ_NONE, NULL, NULL);
    return true;
}

bool gatt_server_add_service_owner(void *owner, const char *uuid, const char **err) {
    if (!owner) { owner = GATTS_OWNER_HOST; }
    if (!s_stage.active || s_stage.owner != owner) {
        set_rej(GATTS_REJ_INVALID, "call pex_gatt_begin first", err);
        return false;
    }
    /* Count services held by OTHER owners to enforce total capacity. */
    int other_svcs = 0;
    for (int i = 0; i < GATTS_MAX_SVCS; i++) {
        if (s_svcs[i].used && s_svcs[i].owner != owner) { other_svcs++; }
    }
    if (other_svcs + s_stage.nsvc >= GATTS_MAX_SVCS) {
        set_rej(GATTS_REJ_FULL, "too many local GATT services", err);
        return false;
    }
    uint16_t u16 = 0; uint8_t u128[16];
    if (!parse_uuid(uuid, &u16, u128)) {
        set_rej(GATTS_REJ_INVALID, "uuid must be 4 hex chars or dashed 128-bit", err);
        return false;
    }
    /* Reject reserved GAP (0x1800) and GATT (0x1801) system services. */
    if (u16 == ORG_BLUETOOTH_SERVICE_GENERIC_ACCESS || u16 == ORG_BLUETOOTH_SERVICE_GENERIC_ATTRIBUTE) {
        set_rej(GATTS_REJ_SVC_EXISTS, "service UUID reserved by system", err);
        return false;
    }
#if GATTS_HAS_SMP
    if (s_smp_enabled) {
        uint16_t su16 = 0; uint8_t su128[16];
        if (parse_uuid(SMP_SVC_UUID, &su16, su128) && uuid_eq(u16, u128, su16, su128)) {
            set_rej(GATTS_REJ_SVC_EXISTS, "service UUID already registered by system MCUmgr SMP", err);
            return false;
        }
    }
#endif
    if (s_ws_enabled) {
        uint16_t wu16 = 0; uint8_t wu128[16];
        if (parse_uuid(NUS_SVC_UUID, &wu16, wu128) && uuid_eq(u16, u128, wu16, wu128)) {
            set_rej(GATTS_REJ_SVC_EXISTS, "service UUID already registered by system BLE-WS (NUS)", err);
            return false;
        }
    }
    /* Reject service UUID already registered by another owner or earlier in this batch. */
    for (int i = 0; i < GATTS_MAX_SVCS; i++) {
        if (s_svcs[i].used && s_svcs[i].owner != owner &&
            uuid_eq(u16, u128, s_svcs[i].uuid16, s_svcs[i].uuid128)) {
            set_rej(GATTS_REJ_SVC_EXISTS, "service UUID already registered by another owner", err);
            return false;
        }
    }
    for (int i = 0; i < s_stage.nsvc; i++) {
        if (uuid_eq(u16, u128, s_stage.svc[i].uuid16, s_stage.svc[i].uuid128)) {
            set_rej(GATTS_REJ_SVC_EXISTS, "duplicate service UUID in registration", err);
            return false;
        }
    }
    gatts_svc_t *sv = &s_stage.svc[s_stage.nsvc++];
    memset(sv, 0, sizeof *sv);
    sv->used   = true;
    sv->owner  = owner;
    sv->uuid16 = u16;
    memcpy(sv->uuid128, u128, 16);
    snprintf(sv->uuid_str, sizeof sv->uuid_str, "%s", uuid);
    set_rej(GATTS_REJ_NONE, NULL, NULL);
    return true;
}

static bool slot_taken_in_stage(int slot) {
    for (int i = 0; i < s_stage.nchr; i++) {
        if (s_stage.chr[i].target_slot == slot) { return true; }
    }
    return false;
}

int gatt_server_add_chr_owner(void *owner, const char *uuid, uint16_t properties,
                              const uint8_t *value, uint16_t len,
                              uint16_t *out_handle, const char **err) {
    if (!owner) { owner = GATTS_OWNER_HOST; }
    if (!s_stage.active || s_stage.owner != owner || s_stage.nsvc == 0) {
        set_rej(GATTS_REJ_INVALID, "call pex_gatt_begin and pex_gatt_service first", err);
        return -1;
    }
    if (len > GATTS_VAL_MAX || (len && !value)) {
        set_rej(GATTS_REJ_INVALID, "characteristic value exceeds 252 bytes", err);
        return -1;
    }
    uint16_t u16 = 0; uint8_t u128[16];
    if (!parse_uuid(uuid, &u16, u128)) {
        set_rej(GATTS_REJ_INVALID, "uuid must be 4 hex chars or dashed 128-bit", err);
        return -1;
    }
    /* Reject duplicate characteristic UUID within the current service. */
    int8_t cur_svc = (int8_t)(s_stage.nsvc - 1);
    for (int i = 0; i < s_stage.nchr; i++) {
        if (s_stage.chr[i].stage_svc == cur_svc &&
            uuid_eq(u16, u128, s_stage.chr[i].uuid16, s_stage.chr[i].uuid128)) {
            set_rej(GATTS_REJ_CHR_EXISTS, "characteristic UUID already registered in service", err);
            return -17; /* EEXIST */
        }
    }
    /* Pick a deterministic logical chr_id slot that is either free or owned by
     * this same owner (reclaimed on commit) and not yet taken in this staging batch. */
    int target = -1;
    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        if ((!s_chrs[i].used || s_chrs[i].owner == owner) && !slot_taken_in_stage(i)) {
            target = i;
            break;
        }
    }
    if (target < 0 || s_stage.nchr >= GATTS_MAX_CHARS) {
        set_rej(GATTS_REJ_FULL, "too many local GATT characteristics", err);
        return -2;
    }
    int idx = s_stage.nchr++;
    memset(&s_stage.chr[idx], 0, sizeof s_stage.chr[idx]);
    s_stage.chr[idx].stage_svc   = cur_svc;
    s_stage.chr[idx].target_slot = (int8_t)target;
    s_stage.chr[idx].uuid16      = u16;
    memcpy(s_stage.chr[idx].uuid128, u128, 16);
    snprintf(s_stage.chr[idx].uuid_str, sizeof s_stage.chr[idx].uuid_str, "%s", uuid);
    s_stage.chr[idx].props   = properties;
    s_stage.chr[idx].val_len = len;
    if (len) { memcpy(s_stage.chr[idx].val, value, len); }
    if (out_handle) { *out_handle = (uint16_t)target; }
    set_rej(GATTS_REJ_NONE, NULL, NULL);
    return target;
}

bool gatt_server_commit_owner(void *owner, const char **err) {
    if (!owner) { owner = GATTS_OWNER_HOST; }
    if (!s_stage.active || s_stage.owner != owner) {
        set_rej(GATTS_REJ_INVALID, "nothing being built", err);
        return false;
    }
    for (int si = 0; si < s_stage.nsvc; si++) {
        int nc = 0;
        for (int ci = 0; ci < s_stage.nchr; ci++) {
            if (s_stage.chr[ci].stage_svc == si) { nc++; }
        }
        if (nc == 0) {
            set_rej(GATTS_REJ_INVALID, "service must contain at least one characteristic", err);
            return false;
        }
    }

    int other_svcs = 0;
    for (int i = 0; i < GATTS_MAX_SVCS; i++) {
        if (s_svcs[i].used && s_svcs[i].owner != owner) { other_svcs++; }
    }
    if (other_svcs + s_stage.nsvc > GATTS_MAX_SVCS) {
        s_stage.active = false;
        set_rej(GATTS_REJ_FULL, "too many local GATT services", err);
        return false;
    }

    /* Remove old entries owned by this owner. */
    for (int i = 0; i < GATTS_MAX_SVCS; i++) {
        if (s_svcs[i].used && s_svcs[i].owner == owner) {
            memset(&s_svcs[i], 0, sizeof s_svcs[i]);
        }
    }
    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        if (s_chrs[i].used && s_chrs[i].owner == owner) {
            memset(&s_chrs[i], 0, sizeof s_chrs[i]);
        }
    }

    /* Install staged services into free slots and map stage_svc -> live svc slot. */
    int8_t svc_map[GATTS_MAX_SVCS];
    for (int i = 0; i < GATTS_MAX_SVCS; i++) { svc_map[i] = -1; }
    for (int i = 0; i < s_stage.nsvc; i++) {
        int slot = -1;
        for (int k = 0; k < GATTS_MAX_SVCS; k++) {
            if (!s_svcs[k].used) { slot = k; break; }
        }
        s_svcs[slot] = s_stage.svc[i];
        svc_map[i] = (int8_t)slot;
    }

    /* Install staged characteristics into their exact logical chr_id slots. */
    for (int i = 0; i < s_stage.nchr; i++) {
        int t = s_stage.chr[i].target_slot;
        gatts_chr_t *c = &s_chrs[t];
        memset(c, 0, sizeof *c);
        c->used     = true;
        c->owner    = owner;
        c->svc_slot = svc_map[s_stage.chr[i].stage_svc];
        c->uuid16   = s_stage.chr[i].uuid16;
        memcpy(c->uuid128, s_stage.chr[i].uuid128, 16);
        snprintf(c->uuid_str, sizeof c->uuid_str, "%s", s_stage.chr[i].uuid_str);
        c->props    = s_stage.chr[i].props;
        c->val_len  = s_stage.chr[i].val_len;
        if (c->val_len) { memcpy(c->val, s_stage.chr[i].val, c->val_len); }
    }

    s_stage.active = false;
    if (!rebuild_att_db(true, err)) {
        set_rej(GATTS_REJ_FULL, (err && *err) ? *err : "database exceeds MAX_ATT_DB_SIZE", err);
        gatt_server_remove_owner(owner);
        return false;
    }
    set_rej(GATTS_REJ_NONE, NULL, NULL);
    printf("bt: local GATT database rebuilt, %u bytes\n", att_db_util_get_size());
    return true;
}

bool gatt_server_remove_owner(void *owner) {
    if (!owner) { return false; }
    if (s_stage.active && s_stage.owner == owner) {
        s_stage.active = false;
    }
    bool changed = false;
    for (int i = 0; i < GATTS_MAX_SVCS; i++) {
        if (s_svcs[i].used && s_svcs[i].owner == owner) {
            memset(&s_svcs[i], 0, sizeof s_svcs[i]);
            changed = true;
        }
    }
    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        if (s_chrs[i].used && s_chrs[i].owner == owner) {
            memset(&s_chrs[i], 0, sizeof s_chrs[i]);
            changed = true;
        }
    }
    if (changed) {
        (void)rebuild_att_db(true, NULL);
    }
    return changed;
}

int gatt_server_update(void *owner, int chr_id, const void *data, uint16_t len) {
    if (!owner) { owner = GATTS_OWNER_HOST; }
    if (chr_id < 0 || chr_id >= GATTS_MAX_CHARS || len > GATTS_VAL_MAX || (len && !data)) {
        return -1;
    }
    gatts_chr_t *c = &s_chrs[chr_id];
    if (!c->used || c->owner != owner) { return -3; }
    if (len) { memcpy(c->val, data, len); }
    c->val_len = len;
    return 0;
}

int gatt_server_on_read(void *owner, int chr_id, void *fn, void *arg) {
    if (!owner) { owner = GATTS_OWNER_HOST; }
    if (chr_id < 0 || chr_id >= GATTS_MAX_CHARS) { return -1; }
    gatts_chr_t *c = &s_chrs[chr_id];
    if (!c->used || c->owner != owner) { return -3; }
    c->read_fn  = fn;
    c->read_arg = fn ? arg : NULL;
    s_rd_valid  = false;
    return 0;
}

int gatt_server_notify(void *owner, const uint8_t *addr, int chr_id, const void *data, uint16_t len) {
    if (!owner) { owner = GATTS_OWNER_HOST; }
    if (chr_id < 0 || chr_id >= GATTS_MAX_CHARS || len > GATTS_VAL_MAX) { return -1; }
    gatts_chr_t *c = &s_chrs[chr_id];
    if (!c->used || c->owner != owner) { return -3; }
    if (!(c->props & ATT_PROPERTY_NOTIFY) || !c->val_handle) { return -1; }
    if (data) {
        if (len) { memcpy(c->val, data, len); }
        c->val_len = len;
    }
    const uint8_t *payload = c->val;
    uint16_t plen = c->val_len;

    if (addr) {
        bt_device_t *d = bt_registry_find(addr, BT_TRANSPORT_LE);
        if (!d || !d->connected) { return -3; }
        if (!(cccd_get(c->cccd_con, c->cccd_mode, d->con_handle) & 0x01u)) { return 0; }
        if (!att_server_can_send_packet_now(d->con_handle)) { return -11; /* PEX_EAGAIN */ }
        uint8_t st = att_server_notify(d->con_handle, c->val_handle, payload, plen);
        return st == 0 ? 1 : -12;
    }

    int sent = 0, busy = 0;
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (!(c->cccd_mode[i] & 0x01u) || !c->cccd_con[i]) { continue; }
        hci_con_handle_t con = c->cccd_con[i];
        if (!att_server_can_send_packet_now(con)) { busy++; continue; }
        if (att_server_notify(con, c->val_handle, payload, plen) == 0) { sent++; }
    }
    if (sent == 0 && busy > 0) { return -11; /* PEX_EAGAIN */ }
    return sent;
}

int gatt_server_indicate(void *owner, const uint8_t *addr, int chr_id, const void *data, uint16_t len) {
    if (!owner) { owner = GATTS_OWNER_HOST; }
    if (!addr || chr_id < 0 || chr_id >= GATTS_MAX_CHARS || len > GATTS_VAL_MAX) { return -1; }
    gatts_chr_t *c = &s_chrs[chr_id];
    if (!c->used || c->owner != owner) { return -3; }
    if (!(c->props & ATT_PROPERTY_INDICATE) || !c->val_handle) { return -1; }
    if (data) {
        if (len) { memcpy(c->val, data, len); }
        c->val_len = len;
    }
    bt_device_t *d = bt_registry_find(addr, BT_TRANSPORT_LE);
    if (!d || !d->connected) { return -3; }
    if (!(cccd_get(c->cccd_con, c->cccd_mode, d->con_handle) & 0x02u)) { return 0; }
    if (!att_server_can_send_packet_now(d->con_handle)) { return -11; /* PEX_EAGAIN */ }
    uint8_t st = att_server_indicate(d->con_handle, c->val_handle, c->val, c->val_len);
    return st == 0 ? 1 : -12;
}

int gatt_server_subs(void *owner, const uint8_t *addr, int chr_id) {
    if (!owner) { owner = GATTS_OWNER_HOST; }
    if (chr_id < 0 || chr_id >= GATTS_MAX_CHARS) { return -1; }
    gatts_chr_t *c = &s_chrs[chr_id];
    if (!c->used || c->owner != owner) { return -3; }
    if (addr) {
        bt_device_t *d = bt_registry_find(addr, BT_TRANSPORT_LE);
        if (!d || !d->connected) { return 0; }
        return (int)cccd_get(c->cccd_con, c->cccd_mode, d->con_handle);
    }
    int count = 0;
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (c->cccd_mode[i]) { count++; }
    }
    return count;
}

void gatt_server_on_disconnect(uint16_t con_handle, const uint8_t *addr) {
    if (s_rd_valid && s_rd_con == con_handle) { s_rd_valid = false; }
#if GATTS_HAS_SMP
    if (s_smp_rx_con == con_handle) { s_smp_rx_len = 0; s_smp_rx_want = 0; }
#endif
    if (s_ws_rx_con == con_handle) { s_ws_rx_len = 0; s_ws_rx_ready = false; }
    if (s_ble_tx_con == con_handle) { s_ble_tx_off = 0; s_ble_tx_len = 0; s_ble_tx_handle = 0; }
    cccd_set(s_svc_changed_con, s_svc_changed_sub, con_handle, 0);
    cccd_set(s_smp_con, s_smp_sub, con_handle, 0);
    cccd_set(s_ws_con, s_ws_sub, con_handle, 0);
    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        gatts_chr_t *c = &s_chrs[i];
        if (!c->used) { continue; }
        if (cccd_get(c->cccd_con, c->cccd_mode, con_handle)) {
            cccd_set(c->cccd_con, c->cccd_mode, con_handle, 0);
            emit_ev(27 /* PEX_BT_LOCAL_SUB */, addr, i, NULL, 0, 0);
        }
    }
}

void gatt_server_begin(void) {
    (void)gatt_server_begin_owner(GATTS_OWNER_HOST, NULL);
}

bool gatt_server_add_service(const char *uuid, const char **err) {
    return gatt_server_add_service_owner(GATTS_OWNER_HOST, uuid, err);
}

bool gatt_server_add_characteristic(const char *uuid, uint16_t properties,
                                    const uint8_t *value, uint16_t len,
                                    uint16_t *out_handle, const char **err) {
    int id = gatt_server_add_chr_owner(GATTS_OWNER_HOST, uuid, properties, value, len, NULL, err);
    if (id < 0) { return false; }
    if (out_handle) { *out_handle = (uint16_t)id; }
    return true;
}

bool gatt_server_commit(const char **err) {
    return gatt_server_commit_owner(GATTS_OWNER_HOST, err);
}

size_t gatt_server_json(char *dst, size_t cap) {
    size_t n = (size_t)snprintf(dst, cap,
        "{\"bytes\":%u,\"max_bytes\":%u,\"smp\":%s,\"entries\":[",
        att_db_util_get_size(), MAX_ATT_DB_SIZE, s_smp_enabled ? "true" : "false");
    bool first = true;
    if (s_smp_enabled && n + 96 < cap) {
        n += (size_t)snprintf(dst + n, cap - n,
            "{\"kind\":\"service\",\"owner\":\"system\",\"uuid\":\"%s\",\"properties\":0},"
            "{\"kind\":\"characteristic\",\"owner\":\"system\",\"uuid\":\"%s\",\"properties\":28}",
            SMP_SVC_UUID, SMP_CHR_UUID);
        first = false;
    }
    for (int si = 0; si < GATTS_MAX_SVCS && n + 96 < cap; si++) {
        if (!s_svcs[si].used) { continue; }
        const char *own = (s_svcs[si].owner == GATTS_OWNER_HOST) ? "host" : "pex";
        n += (size_t)snprintf(dst + n, cap - n,
            "%s{\"kind\":\"service\",\"owner\":\"%s\",\"uuid\":\"%s\",\"properties\":0}",
            first ? "" : ",", own, s_svcs[si].uuid_str);
        first = false;
        for (int ci = 0; ci < GATTS_MAX_CHARS && n + 96 < cap; ci++) {
            if (!s_chrs[ci].used || s_chrs[ci].svc_slot != si) { continue; }
            n += (size_t)snprintf(dst + n, cap - n,
                ",{\"kind\":\"characteristic\",\"owner\":\"%s\",\"id\":%d,\"uuid\":\"%s\",\"properties\":%u}",
                own, ci, s_chrs[ci].uuid_str, (unsigned)s_chrs[ci].props);
        }
    }
    return n + (size_t)snprintf(dst + n, cap - n, "]}");
}

uint16_t gatt_server_db_size(void) { return att_db_util_get_size(); }

#endif /* CONFIG_BT_PERIPHERAL */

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
#include <stdlib.h>
#include <string.h>

#include "btstack.h"
#ifndef BTGW_PERIPH_HOST_TEST
#include "pico/time.h"
#endif
#include "api/topic_mask.h"
#include "net/pipe_health.h"
#include "bt/le/gattserver.h"
#include "bt/registry.h"
#include "autoconf.h"

#if CONFIG_BT_PERIPHERAL && CONFIG_BT_PERIPHERAL_SMP && (CONFIG_OTA || CONFIG_OTA_RP2040)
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

/* "180f" or canonical dashed 128-bit UUID -> u16 (if 16-bit) or u128 (big-endian for BTstack att_db_util). */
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
        /* BTstack att_db_util_*_uuid128() calls reverse_128() internally and expects big-endian input. */
        for (int i = 0; i < 16; i++) { u128[i] = (uint8_t)b[i]; }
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
void gatt_server_ws_emit_masked(uint16_t topic_bit, const char *line) { (void)topic_bit; (void)line; }
void gatt_server_ws_emit_core(uint16_t core_bit, pipe_rate_t rate, const char *line) { (void)core_bit; (void)rate; (void)line; }
void gatt_server_ws_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate, const char *line) { (void)mod_slot; (void)ev_id; (void)rate; (void)line; }
uint16_t gatt_server_ws_any_sub_mask(void) { return 0; }
bool gatt_server_ws_any_wants_pex(int mod_slot, int ev_id) { (void)mod_slot; (void)ev_id; return false; }
void gatt_server_ws_rebind_all_subs(void) {}
bool gatt_server_ws_get_sub_mask(uint16_t con_handle, uint16_t *out) { (void)con_handle; (void)out; return false; }
bool gatt_server_ws_set_sub_mask(uint16_t con_handle, uint16_t mask) { (void)con_handle; (void)mask; return false; }
pipe_sub_t *gatt_server_ws_pipe_sub(uint16_t con_handle) { (void)con_handle; return NULL; }
pipe_ref_t gatt_server_ws_pipe_ref(uint16_t con_handle) { (void)con_handle; pipe_ref_t r = {0,0,0,0}; return r; }
bool gatt_server_ws_send_to_pipe(pipe_ref_t ref, const char *line) { (void)ref; (void)line; return false; }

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
void gatt_server_reset_all_links(void) {}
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

#ifndef ORG_BLUETOOTH_CHARACTERISTIC_GATT_DATABASE_HASH
#define ORG_BLUETOOTH_CHARACTERISTIC_GATT_DATABASE_HASH 0x2B2Au
#endif

#ifndef BTGW_PERIPH_HOST_TEST
static uint32_t gatts_now_ms(void) { return to_ms_since_boot(get_absolute_time()); }
#else
extern uint32_t periph_test_now_ms(void);
static uint32_t gatts_now_ms(void) { return periph_test_now_ms(); }
#endif

static uint16_t s_svc_changed_handle;
static uint16_t s_db_hash_handle;
static uint8_t  s_db_hash[16];
static uint16_t s_gatt_end_handle;
static uint16_t s_sys_end_handle;
static uint16_t s_svc_changed_con[GATTS_MAX_LINKS];
static uint8_t  s_svc_changed_sub[GATTS_MAX_LINKS];
static bool     s_svc_changed_pending[GATTS_MAX_LINKS];
static uint16_t s_svc_changed_start[GATTS_MAX_LINKS];
static btstack_context_callback_registration_t s_svc_changed_cb[GATTS_MAX_LINKS];

static void svc_changed_can_send_now(void *ctx);

static bool     s_smp_enabled;
static uint16_t s_smp_val_handle;
static uint16_t s_smp_con[GATTS_MAX_LINKS];
static uint8_t  s_smp_sub[GATTS_MAX_LINKS];

#define BLE_WS_RX_BUF 1600u
static bool     s_ws_enabled;
static uint16_t s_ws_rx_handle;
static uint16_t s_ws_tx_handle;
static uint16_t s_ws_con[GATTS_MAX_LINKS];
static uint8_t  s_ws_sub[GATTS_MAX_LINKS];
static uint32_t s_ws_epoch[GATTS_MAX_LINKS];
static pipe_sub_t s_ws_filter[GATTS_MAX_LINKS];
static pipe_health_t s_ws_health[GATTS_MAX_LINKS];
static uint8_t  s_ws_emit_rr;

static int ws_slot_find(uint16_t con) {
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_ws_sub[i] && s_ws_con[i] == con) { return i; }
    }
    return -1;
}
void ble_ws_on_disconnect_hook(uint16_t con_handle) __attribute__((weak));
static char     s_ws_rx[BLE_WS_RX_BUF];
static uint16_t s_ws_rx_len;
static uint16_t s_ws_rx_lines;
static hci_con_handle_t s_ws_rx_con;
static gatts_ws_rx_fn_t s_ws_rx_fn;
static bool     s_ws_in_rpc;

/* Shared reply-priority circular notify TX FIFO for SMP and BLE-WS.
 * Each frame in s_tx_q is [u16 con_handle, u16 att_handle, u16 len][len bytes]. */
#if defined(PICO_RP2040)
#define BLE_TX_Q_CAP    3072u
#else
#define BLE_TX_Q_CAP    6144u
#endif
#define BLE_TX_LINE_MAX 4096u
#define BLE_TX_HDR_SZ   6u
#define BLE_TX_STALL_MS 4000u

static uint8_t  s_tx_q[BLE_TX_Q_CAP];
static uint16_t s_tx_q_head;
static uint16_t s_tx_q_used;
static bool             s_tx_active;
static hci_con_handle_t s_tx_cur_con;
static uint16_t         s_tx_cur_handle;
static uint16_t         s_tx_cur_len;
static uint16_t         s_tx_cur_off;
static uint32_t         s_tx_last_progress_ms;
static btstack_context_callback_registration_t s_ble_can_send_cb;

#if GATTS_HAS_SMP
static uint8_t  s_smp_rx[SMP_BUF];
static uint16_t s_smp_rx_len;
static uint16_t s_smp_rx_want;
static hci_con_handle_t s_smp_rx_con;
#ifndef BTGW_PERIPH_HOST_TEST
static bool     s_smp_inflight_valid;
static hci_con_handle_t s_smp_inflight_con;
static bool     s_smp_rx_ready;
static uint16_t s_smp_rx_ready_len;
#endif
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

static bool uuid_is_reserved_chr(uint16_t u16) {
    return u16 == ORG_BLUETOOTH_CHARACTERISTIC_GAP_DEVICE_NAME ||
           u16 == ORG_BLUETOOTH_CHARACTERISTIC_GAP_APPEARANCE ||
           u16 == ORG_BLUETOOTH_CHARACTERISTIC_GATT_SERVICE_CHANGED ||
           u16 == 0x2B29u || u16 == 0x2B2Au || u16 == 0x2B3Au;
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

static void tx_q_write(uint16_t pos, const uint8_t *src, uint16_t len) {
    uint16_t first = (uint16_t)(BLE_TX_Q_CAP - pos);
    if (first > len) { first = len; }
    memcpy(s_tx_q + pos, src, first);
    if (len > first) {
        memcpy(s_tx_q, src + first, (size_t)(len - first));
    }
}

static void tx_q_read(uint16_t pos, uint8_t *dst, uint16_t len) {
    uint16_t first = (uint16_t)(BLE_TX_Q_CAP - pos);
    if (first > len) { first = len; }
    memcpy(dst, s_tx_q + pos, first);
    if (len > first) {
        memcpy(dst + first, s_tx_q, (size_t)(len - first));
    }
}

static void ble_tx_clear_all(void) {
    s_tx_q_head = 0;
    s_tx_q_used = 0;
    s_tx_active = false;
    s_tx_cur_con = 0;
    s_tx_cur_handle = 0;
    s_tx_cur_len = 0;
    s_tx_cur_off = 0;
    s_tx_last_progress_ms = 0;
}

static void ble_tx_pop_head(void) {
    uint16_t frame_sz = (uint16_t)(BLE_TX_HDR_SZ + s_tx_cur_len);
    if (frame_sz >= s_tx_q_used) {
        s_tx_q_head = 0;
        s_tx_q_used = 0;
    } else {
        s_tx_q_head = (uint16_t)((s_tx_q_head + frame_sz) % BLE_TX_Q_CAP);
        s_tx_q_used = (uint16_t)(s_tx_q_used - frame_sz);
    }
    s_tx_active = false;
    s_tx_cur_handle = 0;
    s_tx_cur_len = 0;
    s_tx_cur_off = 0;
}

static bool ble_tx_load_next(void) {
    while (s_tx_q_used >= BLE_TX_HDR_SZ) {
        uint8_t hdr[BLE_TX_HDR_SZ];
        tx_q_read(s_tx_q_head, hdr, BLE_TX_HDR_SZ);
        uint16_t fcon = (uint16_t)(hdr[0] | ((uint16_t)hdr[1] << 8));
        uint16_t fh   = (uint16_t)(hdr[2] | ((uint16_t)hdr[3] << 8));
        uint16_t flen = (uint16_t)(hdr[4] | ((uint16_t)hdr[5] << 8));
        if (flen == 0 || (uint32_t)BLE_TX_HDR_SZ + flen > s_tx_q_used) {
            ble_tx_clear_all();
            return false;
        }
        s_tx_cur_con    = fcon;
        s_tx_cur_handle = fh;
        s_tx_cur_len    = flen;
        s_tx_cur_off    = 0;
        if (fh == 0 || (fh == s_ws_tx_handle && !cccd_get(s_ws_con, s_ws_sub, fcon))) {
            ble_tx_pop_head();
            continue;
        }
        s_tx_active = true;
        s_tx_last_progress_ms = gatts_now_ms();
        return true;
    }
    s_tx_q_head = 0;
    s_tx_q_used = 0;
    s_tx_active = false;
    return false;
}

static void ble_tx_pump(void);
static void ble_tx_schedule(hci_con_handle_t con);

static void ble_can_send_now(void *ctx) {
    (void)ctx;
    if (s_tx_active && s_tx_cur_off < s_tx_cur_len && s_tx_cur_handle) {
        ble_tx_pump();
    } else if (!s_tx_active && ble_tx_load_next()) {
        ble_tx_schedule(s_tx_cur_con);
    }
}

/* Schedule chunked notify TX on BTstack's can-send-now callback so we NEVER
 * call att_server_notify() re-entrantly from gatt_client RX / api_emit(). */
static void ble_tx_schedule(hci_con_handle_t con) {
#ifdef BTGW_PERIPH_HOST_TEST
    (void)con;
    ble_tx_pump();
#else
    for (;;) {
        s_ble_can_send_cb.callback = ble_can_send_now;
        s_ble_can_send_cb.context  = NULL;
        if (att_server_request_to_send_notification(&s_ble_can_send_cb, con) == 0) {
            return;
        }
        ble_tx_pop_head();
        if (!ble_tx_load_next()) {
            return;
        }
        con = s_tx_cur_con;
    }
#endif
}

static void ble_tx_drop_con(hci_con_handle_t con) {
    uint16_t off = 0;
    while (off + BLE_TX_HDR_SZ <= s_tx_q_used) {
        uint16_t pos = (uint16_t)((s_tx_q_head + off) % BLE_TX_Q_CAP);
        uint8_t hdr[BLE_TX_HDR_SZ];
        tx_q_read(pos, hdr, BLE_TX_HDR_SZ);
        uint16_t fcon = (uint16_t)(hdr[0] | ((uint16_t)hdr[1] << 8));
        uint16_t flen = (uint16_t)(hdr[4] | ((uint16_t)hdr[5] << 8));
        if (fcon == con) {
            hdr[2] = 0;
            hdr[3] = 0;
            tx_q_write(pos, hdr, BLE_TX_HDR_SZ);
        }
        if (flen == 0 || (uint32_t)off + BLE_TX_HDR_SZ + flen > s_tx_q_used) { break; }
        off = (uint16_t)(off + BLE_TX_HDR_SZ + flen);
    }
    if (s_tx_active && s_tx_cur_con == con) {
        ble_tx_pop_head();
        if (ble_tx_load_next()) {
            ble_tx_schedule(s_tx_cur_con);
        }
    }
}

static void ble_tx_pump(void) {
#ifdef BTGW_PERIPH_HOST_TEST
    while (s_tx_active) {
        if (!s_tx_cur_handle || s_tx_cur_off >= s_tx_cur_len) {
            ble_tx_pop_head();
            if (!ble_tx_load_next()) { return; }
            continue;
        }
        hci_con_handle_t con = s_tx_cur_con;
        uint16_t mtu = att_server_get_mtu(con);
        uint16_t chunk = (mtu > 3u) ? (uint16_t)(mtu - 3u) : 20u;
        if (chunk > 256u) { chunk = 256u; }
        while (s_tx_cur_off < s_tx_cur_len) {
            if (!att_server_can_send_packet_now(con)) {
                s_ble_can_send_cb.callback = ble_can_send_now;
                s_ble_can_send_cb.context  = NULL;
                att_server_request_to_send_notification(&s_ble_can_send_cb, con);
                return;
            }
            uint16_t rem = (uint16_t)(s_tx_cur_len - s_tx_cur_off);
            uint16_t n = (rem > chunk) ? chunk : rem;
            uint8_t tmp[256];
            uint16_t data_pos = (uint16_t)((s_tx_q_head + BLE_TX_HDR_SZ + s_tx_cur_off) % BLE_TX_Q_CAP);
            tx_q_read(data_pos, tmp, n);
            uint8_t st = att_server_notify(con, s_tx_cur_handle, tmp, n);
            if (st == BTSTACK_ACL_BUFFERS_FULL) {
                s_ble_can_send_cb.callback = ble_can_send_now;
                s_ble_can_send_cb.context  = NULL;
                att_server_request_to_send_notification(&s_ble_can_send_cb, con);
                return;
            }
            if (st != 0) {
                ble_tx_pop_head();
                break;
            }
            s_tx_cur_off = (uint16_t)(s_tx_cur_off + n);
            s_tx_last_progress_ms = gatts_now_ms();
            if (s_tx_cur_handle == s_ws_tx_handle) {
                int slot = ws_slot_find(con);
                if (slot >= 0) { pipe_health_on_tx_ok(&s_ws_health[slot], s_tx_last_progress_ms); }
            }
        }
        if (s_tx_active && s_tx_cur_off >= s_tx_cur_len) {
            ble_tx_pop_head();
        }
        if (!s_tx_active) {
            if (!ble_tx_load_next()) { return; }
        }
    }
#else
    if (!s_tx_active || !s_tx_cur_handle || s_tx_cur_off >= s_tx_cur_len) {
        if (s_tx_active) { ble_tx_pop_head(); }
        if (ble_tx_load_next()) { ble_tx_schedule(s_tx_cur_con); }
        return;
    }
    hci_con_handle_t con = s_tx_cur_con;
    uint16_t mtu = att_server_get_mtu(con);
    uint16_t chunk = (mtu > 3u) ? (uint16_t)(mtu - 3u) : 20u;
    if (chunk > 256u) { chunk = 256u; }
    /* BTstack contract: send at most ONE notification per can_send_now callback,
     * then re-request if more chunks remain. */
    uint16_t rem = (uint16_t)(s_tx_cur_len - s_tx_cur_off);
    uint16_t n = (rem > chunk) ? chunk : rem;
    uint8_t tmp[256];
    uint16_t data_pos = (uint16_t)((s_tx_q_head + BLE_TX_HDR_SZ + s_tx_cur_off) % BLE_TX_Q_CAP);
    tx_q_read(data_pos, tmp, n);
    uint8_t st = att_server_notify(con, s_tx_cur_handle, tmp, n);
    if (st == BTSTACK_ACL_BUFFERS_FULL) {
        ble_tx_schedule(con);
        return;
    }
    if (st != 0) {
        ble_tx_pop_head();
        if (ble_tx_load_next()) { ble_tx_schedule(s_tx_cur_con); }
        return;
    }
    s_tx_cur_off = (uint16_t)(s_tx_cur_off + n);
    s_tx_last_progress_ms = gatts_now_ms();
    if (s_tx_cur_handle == s_ws_tx_handle) {
        int slot = ws_slot_find(con);
        if (slot >= 0) { pipe_health_on_tx_ok(&s_ws_health[slot], s_tx_last_progress_ms); }
    }
    if (s_tx_cur_off < s_tx_cur_len) {
        ble_tx_schedule(con);
    } else {
        ble_tx_pop_head();
        if (ble_tx_load_next()) { ble_tx_schedule(s_tx_cur_con); }
    }
#endif
}

static bool ble_tx_enqueue(hci_con_handle_t con, uint16_t handle,
                           const uint8_t *data, uint16_t len, bool add_nl) {
    if (!handle || !data || len == 0) { return false; }
    uint32_t total = (uint32_t)len + (add_nl ? 1u : 0u);
    if (total > BLE_TX_LINE_MAX) { return false; }
    uint32_t need = BLE_TX_HDR_SZ + total;
    if (need > BLE_TX_Q_CAP || (uint32_t)s_tx_q_used + need > BLE_TX_Q_CAP) {
        return false;
    }
    uint16_t tail = (uint16_t)((s_tx_q_head + s_tx_q_used) % BLE_TX_Q_CAP);
    uint8_t hdr[BLE_TX_HDR_SZ] = {
        (uint8_t)(con & 0xFFu), (uint8_t)(con >> 8),
        (uint8_t)(handle & 0xFFu), (uint8_t)(handle >> 8),
        (uint8_t)(total & 0xFFu), (uint8_t)(total >> 8),
    };
    tx_q_write(tail, hdr, BLE_TX_HDR_SZ);
    uint16_t dpos = (uint16_t)((tail + BLE_TX_HDR_SZ) % BLE_TX_Q_CAP);
    tx_q_write(dpos, data, len);
    if (add_nl) {
        uint8_t nl = '\n';
        uint16_t npos = (uint16_t)((dpos + len) % BLE_TX_Q_CAP);
        tx_q_write(npos, &nl, 1u);
    }
    s_tx_q_used = (uint16_t)(s_tx_q_used + need);
    if (!s_tx_active && ble_tx_load_next()) {
        ble_tx_schedule(s_tx_cur_con);
    }
    return true;
}

#if GATTS_HAS_SMP && !defined(BTGW_PERIPH_HOST_TEST)
static void smp_ble_done(void *ctx, const uint8_t *rsp, size_t n) {
    hci_con_handle_t con = (hci_con_handle_t)(uintptr_t)ctx;
    if (!s_smp_inflight_valid || s_smp_inflight_con != con) { return; }
    s_smp_inflight_valid = false;
    if (!s_smp_val_handle || n == 0 || n > BLE_TX_LINE_MAX) { return; }
    (void)ble_tx_enqueue(con, s_smp_val_handle, rsp, (uint16_t)n, false);
}
#endif

static uint16_t att_read_cb(hci_con_handle_t con, uint16_t handle, uint16_t off,
                            uint8_t *buf, uint16_t sz) {
    if (s_db_hash_handle && handle == s_db_hash_handle) {
        return att_read_callback_handle_blob(s_db_hash, sizeof s_db_hash, off, buf, sz);
    }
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
        uint8_t sc_mode = (uint8_t)(buf[0] & 0x02u);
        cccd_set(s_svc_changed_con, s_svc_changed_sub, con, sc_mode);
        /* Do NOT emit an unconditional on-connect Service Changed indication here:
         * BlueZ / Chrome read GATT Database Hash (0x2B2A) during connect to refresh
         * caches cleanly without a mid-connect GATT re-discovery race. Service Changed
         * (0x2A05) is sent strictly on real runtime GATT DB rebuilds. */
        return 0;
    }
    if (s_smp_val_handle && handle == (uint16_t)(s_smp_val_handle + 1u)) {
        if (off != 0 || sz < 2) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
        cccd_set(s_smp_con, s_smp_sub, con, (uint8_t)(buf[0] & 0x03u));
        return 0;
    }
    if (s_ws_tx_handle && handle == (uint16_t)(s_ws_tx_handle + 1u)) {
        if (off != 0 || sz < 2) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
        uint8_t prev = cccd_get(s_ws_con, s_ws_sub, con);
        uint8_t next = (uint8_t)(buf[0] & 0x03u);
        cccd_set(s_ws_con, s_ws_sub, con, next);
        if (!prev && next) {
            for (int i = 0; i < GATTS_MAX_LINKS; i++) {
                if (s_ws_sub[i] && s_ws_con[i] == con) {
                    s_ws_epoch[i]++;
                    if (s_ws_epoch[i] == 0u) { s_ws_epoch[i] = 1u; }
                    pipe_sub_reset(&s_ws_filter[i]);
                    pipe_health_on_rx(&s_ws_health[i], gatts_now_ms());
                    break;
                }
            }
        } else if (!next) {
            for (int i = 0; i < GATTS_MAX_LINKS; i++) {
                if (!s_ws_sub[i]) {
                    s_ws_epoch[i]++;
                    pipe_sub_reset(&s_ws_filter[i]);
                    pipe_health_reset(&s_ws_health[i]);
                }
            }
        }
        return 0;
    }
    if (s_ws_rx_handle && handle == s_ws_rx_handle) {
        uint8_t berr = gatts_bond_check(con, 0, true);
        if (berr != ATT_ERROR_SUCCESS) { return berr; }
        {
            int slot = ws_slot_find(con);
            if (slot >= 0) { pipe_health_on_rx(&s_ws_health[slot], gatts_now_ms()); }
        }
        if (off != 0) { return ATT_ERROR_INVALID_OFFSET; }
        if (s_ws_rx_lines > 0 && s_ws_rx_con != con) { return ATT_ERROR_UNLIKELY_ERROR; }
        if (s_ws_rx_len > 0 && s_ws_rx_lines == 0 && s_ws_rx_con != con) { s_ws_rx_len = 0; }
        if ((size_t)s_ws_rx_len + (size_t)sz >= sizeof s_ws_rx) {
            if (s_ws_rx_lines == 0) { s_ws_rx_len = 0; }
            return ATT_ERROR_UNLIKELY_ERROR;
        }
        s_ws_rx_con = con;
        for (uint16_t k = 0; k < sz; k++) {
            char ch = (char)buf[k];
            if (ch == '\r' || ch == '\0') { continue; }
            if (ch == '\n') {
                if (s_ws_rx_len == 0 || s_ws_rx[s_ws_rx_len - 1] == '\n') { continue; }
                s_ws_rx[s_ws_rx_len++] = '\n';
                s_ws_rx_lines++;
                continue;
            }
            s_ws_rx[s_ws_rx_len++] = ch;
        }
        return 0;
    }
    if (s_smp_val_handle && handle == s_smp_val_handle) {
#if GATTS_HAS_SMP
        if (off != 0) { return ATT_ERROR_INVALID_OFFSET; }
#ifndef BTGW_PERIPH_HOST_TEST
        if (s_smp_rx_ready || s_smp_inflight_valid) {
            return ATT_ERROR_UNLIKELY_ERROR;
        }
#endif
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
#ifdef BTGW_PERIPH_HOST_TEST
            static uint8_t smp_rsp[SMP_BUF];
            size_t n = smp_process(s_smp_rx, flen, smp_rsp, sizeof smp_rsp);
            if (n > 0 && n <= BLE_TX_LINE_MAX) {
                if (!ble_tx_enqueue(con, s_smp_val_handle, smp_rsp, (uint16_t)n, false)) {
                    return ATT_ERROR_UNLIKELY_ERROR;
                }
            }
#else
            if (!s_tx_active && s_tx_q_used == 0) {
                s_smp_inflight_con = con;
                s_smp_inflight_valid = true;
                if (!smp_submit(s_smp_rx, flen, smp_ble_done, (void *)(uintptr_t)con)) {
                    s_smp_inflight_valid = false;
                    return ATT_ERROR_UNLIKELY_ERROR;
                }
            } else {
                /* Wait for in-flight BLE notify (e.g. NUS telemetry) to drain in gatt_server_ws_poll(). */
                s_smp_rx_con = con;
                s_smp_rx_ready_len = flen;
                s_smp_rx_ready = true;
            }
#endif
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

static void svc_changed_can_send_now(void *ctx) {
    int idx = (int)(uintptr_t)ctx;
    if (idx < 0 || idx >= GATTS_MAX_LINKS) { return; }
    if (!s_svc_changed_handle || !s_svc_changed_pending[idx] ||
        !s_svc_changed_sub[idx]) {
        s_svc_changed_pending[idx] = false;
        s_svc_changed_start[idx] = 0;
        return;
    }
    uint16_t start_h = s_svc_changed_start[idx] ? s_svc_changed_start[idx] : 0x0001u;
    uint8_t range[4] = {
        (uint8_t)(start_h & 0xFFu), (uint8_t)(start_h >> 8), 0xFFu, 0xFFu
    };
    uint8_t st = att_server_indicate(s_svc_changed_con[idx], s_svc_changed_handle,
                                     range, sizeof range);
    if (st == 0) {
        s_svc_changed_pending[idx] = false;
        s_svc_changed_start[idx] = 0;
    } else if (st == ATT_HANDLE_VALUE_INDICATION_IN_PROGRESS || st == BTSTACK_ACL_BUFFERS_FULL) {
        att_server_request_to_send_indication(&s_svc_changed_cb[idx], s_svc_changed_con[idx]);
    } else {
        s_svc_changed_pending[idx] = false;
        s_svc_changed_start[idx] = 0;
    }
}

static void send_service_changed(uint16_t start_handle) {
    if (!s_svc_changed_handle || !start_handle) { return; }
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (!s_svc_changed_sub[i]) { continue; }
        if (!s_svc_changed_pending[i] || start_handle < s_svc_changed_start[i]) {
            s_svc_changed_start[i] = start_handle;
        }
#ifdef BTGW_PERIPH_HOST_TEST
        uint16_t sh = s_svc_changed_start[i];
        if (att_server_can_send_packet_now(s_svc_changed_con[i])) {
            uint8_t range[4] = {
                (uint8_t)(sh & 0xFFu), (uint8_t)(sh >> 8), 0xFFu, 0xFFu
            };
            if (att_server_indicate(s_svc_changed_con[i], s_svc_changed_handle,
                                    range, sizeof range) == 0) {
                s_svc_changed_pending[i] = false;
                s_svc_changed_start[i] = 0;
                continue;
            }
        }
#endif
        s_svc_changed_pending[i] = true;
        s_svc_changed_cb[i].callback = svc_changed_can_send_now;
        s_svc_changed_cb[i].context  = (void *)(uintptr_t)i;
        att_server_request_to_send_indication(&s_svc_changed_cb[i], s_svc_changed_con[i]);
    }
}

enum {
    REBUILD_NO_NOTIFY   = 0,
    REBUILD_NOTIFY_PEX  = 1, /* Only handles after system GAP/GATT/SMP/NUS changed */
    REBUILD_NOTIFY_SYS  = 2, /* System SMP/NUS toggled: handles after GAP/GATT changed */
};

static void db_hash_mix(uint64_t *h0, uint64_t *h1, const uint8_t *data, size_t len) {
    uint64_t a = *h0;
    uint64_t b = *h1;
    for (size_t i = 0; i < len; i++) {
        uint8_t v = data[i];
        a ^= v;
        a *= 1099511628211ULL;
        b ^= (uint64_t)(v ^ (uint8_t)(i & 0xFFu));
        b *= 14695981039346656037ULL;
        b = (b << 13) | (b >> 51);
    }
    *h0 = a;
    *h1 = b;
}

static void compute_db_hash(void) {
    uint64_t h0 = 0xcbf29ce484222325ULL;
    uint64_t h1 = 0x84222325cbf29ce4ULL;
    const uint8_t *db = att_db_util_get_address();
    uint16_t db_sz = att_db_util_get_size();
    if (db_sz > MAX_ATT_DB_SIZE) { db_sz = MAX_ATT_DB_SIZE; }
    uint8_t meta[4] = {
        (uint8_t)(db_sz & 0xFFu), (uint8_t)(db_sz >> 8),
        (uint8_t)(s_smp_enabled ? 1u : 0u), (uint8_t)(s_ws_enabled ? 1u : 0u)
    };
    db_hash_mix(&h0, &h1, meta, sizeof meta);
    if (db && db_sz) {
        db_hash_mix(&h0, &h1, db, db_sz);
    }
    for (int si = 0; si < GATTS_MAX_SVCS; si++) {
        if (!s_svcs[si].used) { continue; }
        uint8_t sinfo[18];
        sinfo[0] = (uint8_t)(s_svcs[si].uuid16 & 0xFFu);
        sinfo[1] = (uint8_t)(s_svcs[si].uuid16 >> 8);
        memcpy(sinfo + 2, s_svcs[si].uuid128, 16);
        db_hash_mix(&h0, &h1, sinfo, sizeof sinfo);
    }
    for (int ci = 0; ci < GATTS_MAX_CHARS; ci++) {
        if (!s_chrs[ci].used) { continue; }
        uint8_t cinfo[22];
        cinfo[0] = (uint8_t)(s_chrs[ci].uuid16 & 0xFFu);
        cinfo[1] = (uint8_t)(s_chrs[ci].uuid16 >> 8);
        memcpy(cinfo + 2, s_chrs[ci].uuid128, 16);
        cinfo[18] = (uint8_t)(s_chrs[ci].props & 0xFFu);
        cinfo[19] = (uint8_t)(s_chrs[ci].props >> 8);
        cinfo[20] = (uint8_t)(s_chrs[ci].val_handle & 0xFFu);
        cinfo[21] = (uint8_t)(s_chrs[ci].val_handle >> 8);
        db_hash_mix(&h0, &h1, cinfo, sizeof cinfo);
    }
    for (int i = 0; i < 8; i++) {
        s_db_hash[i]     = (uint8_t)((h0 >> (i * 8)) & 0xFFu);
        s_db_hash[8 + i] = (uint8_t)((h1 >> (i * 8)) & 0xFFu);
    }
}

static bool rebuild_att_db(uint8_t notify_scope, const char **err) {
    static uint8_t appearance[2] = { 0x00, 0x00 };
    uint16_t prev_sys_end  = s_sys_end_handle;
    uint16_t prev_gatt_end = s_gatt_end_handle;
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

    /* 2. GATT Service (0x1801) with Service Changed (0x2A05) + Database Hash (0x2B2A) */
    att_db_util_add_service_uuid16(ORG_BLUETOOTH_SERVICE_GENERIC_ATTRIBUTE);
    s_svc_changed_handle = att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GATT_SERVICE_CHANGED,
        ATT_PROPERTY_INDICATE | ATT_PROPERTY_DYNAMIC,
        ATT_SECURITY_NONE, ATT_SECURITY_NONE, NULL, 0);
    s_db_hash_handle = att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GATT_DATABASE_HASH,
        ATT_PROPERTY_READ | ATT_PROPERTY_DYNAMIC,
        ATT_SECURITY_NONE, ATT_SECURITY_NONE, NULL, 0);
    s_gatt_end_handle = s_db_hash_handle ? s_db_hash_handle : (uint16_t)(s_svc_changed_handle + 1u);
    s_sys_end_handle  = s_gatt_end_handle;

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
                if (s_smp_val_handle && (uint16_t)(s_smp_val_handle + 1u) > s_sys_end_handle) {
                    s_sys_end_handle = (uint16_t)(s_smp_val_handle + 1u);
                }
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
                if (s_ws_rx_handle > s_sys_end_handle) {
                    s_sys_end_handle = s_ws_rx_handle;
                }
            }
            if (parse_uuid(NUS_TX_UUID, &u16, u128)) {
                uint16_t props = ATT_PROPERTY_DYNAMIC | ATT_PROPERTY_NOTIFY;
                s_ws_tx_handle = att_db_util_add_characteristic_uuid128(
                    u128, props, ATT_SECURITY_NONE, ATT_SECURITY_NONE, NULL, 0);
                if (s_ws_tx_handle && (uint16_t)(s_ws_tx_handle + 1u) > s_sys_end_handle) {
                    s_sys_end_handle = (uint16_t)(s_ws_tx_handle + 1u);
                }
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

    compute_db_hash();

    att_server_init(att_db_util_get_address(), att_read_cb, att_write_cb);
    if (!s_att_cb_registered) {
        att_server_register_packet_handler(att_packet_handler);
        s_att_cb_registered = true;
    }
    if (notify_scope == REBUILD_NOTIFY_PEX) {
        uint16_t base = (prev_sys_end && prev_sys_end < s_sys_end_handle) ? prev_sys_end : s_sys_end_handle;
        send_service_changed((uint16_t)(base + 1u));
    } else if (notify_scope == REBUILD_NOTIFY_SYS) {
        uint16_t base = (prev_gatt_end && prev_gatt_end < s_gatt_end_handle) ? prev_gatt_end : s_gatt_end_handle;
        send_service_changed((uint16_t)(base + 1u));
    }
    return true;
}

void gatt_server_init(const char *name) {
    memset(s_svcs, 0, sizeof s_svcs);
    memset(s_chrs, 0, sizeof s_chrs);
    memset(&s_stage, 0, sizeof s_stage);
    memset(s_svc_changed_con, 0, sizeof s_svc_changed_con);
    memset(s_svc_changed_sub, 0, sizeof s_svc_changed_sub);
    memset(s_svc_changed_pending, 0, sizeof s_svc_changed_pending);
    memset(s_svc_changed_start, 0, sizeof s_svc_changed_start);
    memset(s_smp_con, 0, sizeof s_smp_con);
    memset(s_smp_sub, 0, sizeof s_smp_sub);
    memset(s_ws_con, 0, sizeof s_ws_con);
    memset(s_ws_sub, 0, sizeof s_ws_sub);
    memset(s_ws_epoch, 0, sizeof s_ws_epoch);
    memset(s_ws_filter, 0, sizeof s_ws_filter);
    memset(s_ws_health, 0, sizeof s_ws_health);
    s_db_hash_handle = 0;
    memset(s_db_hash, 0, sizeof s_db_hash);
    s_gatt_end_handle = 0;
    s_sys_end_handle = 0;
    s_smp_enabled = false;
    s_ws_enabled = false;
    s_ws_rx_len = 0;
    s_ws_rx_lines = 0;
    s_ws_in_rpc = false;
    ble_tx_clear_all();
#if GATTS_HAS_SMP && !defined(BTGW_PERIPH_HOST_TEST)
    s_smp_inflight_valid = false;
#endif
    s_att_cb_registered = false;
    snprintf(s_default_name, sizeof s_default_name, "%s", name && *name ? name : "btgw");
    snprintf(s_device_name, sizeof s_device_name, "%s", s_default_name);
    (void)rebuild_att_db(REBUILD_NO_NOTIFY, NULL);
    printf("bt: local GATT database %u bytes (name \"%s\")\n",
           att_db_util_get_size(), s_device_name);
}

bool gatt_server_set_name(const char *name) {
    snprintf(s_device_name, sizeof s_device_name, "%s",
             (name && *name) ? name : s_default_name);
    return rebuild_att_db(REBUILD_NO_NOTIFY, NULL);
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

static bool any_user_svc_matches(const char *uuid_str) {
    uint16_t u16 = 0; uint8_t u128[16];
    if (!parse_uuid(uuid_str, &u16, u128)) { return false; }
    for (int i = 0; i < GATTS_MAX_SVCS; i++) {
        if (s_svcs[i].used && uuid_eq(u16, u128, s_svcs[i].uuid16, s_svcs[i].uuid128)) {
            return true;
        }
    }
    return false;
}

static bool any_user_chr_matches(const char *uuid_str) {
    uint16_t u16 = 0; uint8_t u128[16];
    if (!parse_uuid(uuid_str, &u16, u128)) { return false; }
    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        if (s_chrs[i].used && uuid_eq(u16, u128, s_chrs[i].uuid16, s_chrs[i].uuid128)) {
            return true;
        }
    }
    return false;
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
    if (enabled) {
        if (any_user_svc_matches(SMP_SVC_UUID)) {
            set_rej(GATTS_REJ_SVC_EXISTS,
                    "cannot enable system MCUmgr SMP: service UUID in use by another owner", err);
            return false;
        }
        if (any_user_chr_matches(SMP_CHR_UUID)) {
            set_rej(GATTS_REJ_CHR_EXISTS,
                    "cannot enable system MCUmgr SMP: characteristic UUID in use by another owner", err);
            return false;
        }
    }
    bool prev = s_smp_enabled;
    s_smp_enabled = enabled;
    if (!rebuild_att_db(REBUILD_NOTIFY_SYS, err)) {
        s_smp_enabled = prev;
        (void)rebuild_att_db(REBUILD_NO_NOTIFY, NULL);
        return false;
    }
    set_rej(GATTS_REJ_NONE, NULL, NULL);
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
    if (enabled) {
        if (any_user_svc_matches(NUS_SVC_UUID)) {
            set_rej(GATTS_REJ_SVC_EXISTS,
                    "cannot enable system BLE-WS (NUS): service UUID in use by another owner", err);
            return false;
        }
        if (any_user_chr_matches(NUS_RX_UUID) || any_user_chr_matches(NUS_TX_UUID)) {
            set_rej(GATTS_REJ_CHR_EXISTS,
                    "cannot enable system BLE-WS (NUS): characteristic UUID in use by another owner", err);
            return false;
        }
    }
    bool prev = s_ws_enabled;
    s_ws_enabled = enabled;
    if (!rebuild_att_db(REBUILD_NOTIFY_SYS, err)) {
        s_ws_enabled = prev;
        (void)rebuild_att_db(REBUILD_NO_NOTIFY, NULL);
        return false;
    }
    set_rej(GATTS_REJ_NONE, NULL, NULL);
    printf("bt: system NUS BLE-WS %s (%u bytes)\n",
           enabled ? "enabled" : "disabled", att_db_util_get_size());
    return true;
}

bool gatt_server_ws_enabled(void) { return s_ws_enabled; }

void gatt_server_set_ws_handler(gatts_ws_rx_fn_t fn) { s_ws_rx_fn = fn; }

void gatt_server_ws_poll(void) {
    uint32_t now = gatts_now_ms();
    /* TX stall recovery watchdog (~4 s): never let a stuck link wedge the shared
     * BLE TX FIFO. Mark the stalled NUS link inactive and purge its queued frames
     * so other BLE links and WS peers keep streaming unimpeded; fresh RX revives it. */
    if (s_tx_active && (uint32_t)(now - s_tx_last_progress_ms) >= BLE_TX_STALL_MS) {
        hci_con_handle_t stalled_con = s_tx_cur_con;
        uint16_t stalled_handle = s_tx_cur_handle;
        printf("bt: BLE TX stalled >%ums on con 0x%04x, marking pipe inactive\n",
               (unsigned)BLE_TX_STALL_MS, (unsigned)stalled_con);
        if (stalled_handle == s_ws_tx_handle) {
            int slot = ws_slot_find(stalled_con);
            if (slot >= 0) {
                (void)pipe_health_on_tx_stall_strike(&s_ws_health[slot], now, PIPE_BLE_STALL_STRIKES);
            }
            ble_tx_drop_con(stalled_con);
        } else {
            ble_tx_pop_head();
            if (ble_tx_load_next()) {
                ble_tx_schedule(s_tx_cur_con);
            }
        }
    }
    /* RX inactivity watchdog (45 s): mark silently vanished BLE NUS peers
     * inactive even before HCI supervision timeout fires. */
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_ws_sub[i] &&
            pipe_health_poll(&s_ws_health[i], now, PIPE_RX_IDLE_TIMEOUT_MS, 0u)) {
            ble_tx_drop_con(s_ws_con[i]);
        }
    }
#if GATTS_HAS_SMP && !defined(BTGW_PERIPH_HOST_TEST)
    if (s_smp_rx_ready && !s_smp_inflight_valid && !s_tx_active && s_tx_q_used == 0) {
        hci_con_handle_t con = s_smp_rx_con;
        uint16_t flen = s_smp_rx_ready_len;
        s_smp_rx_ready = false;
        s_smp_rx_ready_len = 0;
        s_smp_inflight_con = con;
        s_smp_inflight_valid = true;
        if (!smp_submit(s_smp_rx, flen, smp_ble_done, (void *)(uintptr_t)con)) {
            s_smp_inflight_valid = false;
        }
    }
#endif
    for (int i = 0; i < 8 && s_ws_rx_lines > 0 && s_ws_rx_len > 0; i++) {
        /* Pause dispatch only when TX queue has less than 1536 B free headroom. */
        if (s_tx_q_used > BLE_TX_Q_CAP - 1536u) { break; }
#if GATTS_HAS_SMP && !defined(BTGW_PERIPH_HOST_TEST)
        if (s_smp_inflight_valid || s_smp_rx_ready) { break; }
#endif
        char *nl = (char *)memchr(s_ws_rx, '\n', s_ws_rx_len);
        if (!nl) { s_ws_rx_lines = 0; break; }
        size_t line_len = (size_t)(nl - s_ws_rx);
        size_t consume = line_len + 1u;
        static char line[BLE_WS_RX_BUF];
        if (line_len >= sizeof line) { line_len = sizeof line - 1u; }
        if (line_len) { memcpy(line, s_ws_rx, line_len); }
        line[line_len] = '\0';
        hci_con_handle_t con = s_ws_rx_con;
        size_t rem = (size_t)s_ws_rx_len - consume;
        if (rem) { memmove(s_ws_rx, s_ws_rx + consume, rem); }
        s_ws_rx_len = (uint16_t)rem;
        s_ws_rx_lines--;
        if (s_ws_rx_fn) {
            s_ws_in_rpc = true;
            s_ws_rx_fn(con, line);
            s_ws_in_rpc = false;
        }
    }
}

static bool extract_json_id(const char *line, long *out_id) {
    const char *p = strstr(line, "\"id\"");
    if (!p) { return false; }
    p += 4;
    while (*p == ' ' || *p == '\t') { p++; }
    if (*p != ':') { return false; }
    p++;
    while (*p == ' ' || *p == '\t') { p++; }
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) { return false; }
    *out_id = v;
    return true;
}

void gatt_server_ws_send_line(uint16_t con_handle, const char *line) {
    if (!s_ws_tx_handle || !line || !line[0]) { return; }
    if (!cccd_get(s_ws_con, s_ws_sub, con_handle)) { return; }
    size_t len = strlen(line);
    if (len + 1u > BLE_TX_LINE_MAX || len + 1u + BLE_TX_HDR_SZ > BLE_TX_Q_CAP) {
        char err_line[128];
        long id = 0;
        if (extract_json_id(line, &id)) {
            snprintf(err_line, sizeof err_line,
                     "{\"id\":%ld,\"ok\":false,\"error\":{\"code\":\"too_large\",\"message\":\"ble reply too large\"}}",
                     id);
        } else {
            snprintf(err_line, sizeof err_line,
                     "{\"ok\":false,\"error\":{\"code\":\"too_large\",\"message\":\"ble reply too large\"}}");
        }
        (void)ble_tx_enqueue(con_handle, s_ws_tx_handle,
                             (const uint8_t *)err_line, (uint16_t)strlen(err_line), true);
        return;
    }
    (void)ble_tx_enqueue(con_handle, s_ws_tx_handle, (const uint8_t *)line, (uint16_t)len, true);
}

static bool ble_ws_emit_busy(void) {
    if (!s_ws_tx_handle) { return true; }
    if (s_tx_active || s_tx_q_used != 0 || s_ws_rx_lines > 0 || s_ws_in_rpc) { return true; }
#if GATTS_HAS_SMP && !defined(BTGW_PERIPH_HOST_TEST)
    if (s_smp_inflight_valid || s_smp_rx_ready || s_smp_rx_len > 0) { return true; }
#endif
    return false;
}

void gatt_server_ws_emit_core(uint16_t core_bit, pipe_rate_t rate, const char *line) {
    if (!core_bit || !line || !line[0] || ble_ws_emit_busy()) { return; }
    uint32_t now = gatts_now_ms();
    for (int step = 0; step < GATTS_MAX_LINKS; step++) {
        int i = (int)((s_ws_emit_rr + (uint8_t)step) % GATTS_MAX_LINKS);
        if (s_ws_sub[i] && pipe_health_is_active(&s_ws_health[i]) &&
            pipe_sub_allows_core(&s_ws_filter[i], core_bit, rate, now)) {
            s_ws_emit_rr = (uint8_t)((i + 1) % GATTS_MAX_LINKS);
            gatt_server_ws_send_line(s_ws_con[i], line);
            return;
        }
    }
}

void gatt_server_ws_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate, const char *line) {
    if (mod_slot < 0 || !line || !line[0] || ble_ws_emit_busy()) { return; }
    uint32_t now = gatts_now_ms();
    for (int step = 0; step < GATTS_MAX_LINKS; step++) {
        int i = (int)((s_ws_emit_rr + (uint8_t)step) % GATTS_MAX_LINKS);
        if (s_ws_sub[i] && pipe_health_is_active(&s_ws_health[i]) &&
            pipe_sub_allows_pex(&s_ws_filter[i], mod_slot, ev_id, rate, now)) {
            s_ws_emit_rr = (uint8_t)((i + 1) % GATTS_MAX_LINKS);
            gatt_server_ws_send_line(s_ws_con[i], line);
            return;
        }
    }
}

void gatt_server_ws_emit_masked(uint16_t topic_bit, const char *line) {
    gatt_server_ws_emit_core(topic_bit, PIPE_RATE_STATE, line);
}

uint16_t gatt_server_ws_any_sub_mask(void) {
    if (!s_ws_tx_handle) { return 0; }
    uint16_t m = 0;
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_ws_sub[i] && pipe_health_is_active(&s_ws_health[i])) {
            m |= s_ws_filter[i].core_mask;
        }
    }
    return m;
}

bool gatt_server_ws_any_wants_pex(int mod_slot, int ev_id) {
    if (!s_ws_tx_handle) { return false; }
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_ws_sub[i] && pipe_health_is_active(&s_ws_health[i]) &&
            pipe_sub_wants_pex(&s_ws_filter[i], mod_slot, ev_id)) {
            return true;
        }
    }
    return false;
}

void gatt_server_ws_rebind_all_subs(void) {
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_ws_sub[i]) {
            pipe_sub_rebind(&s_ws_filter[i]);
        }
    }
}

pipe_sub_t *gatt_server_ws_pipe_sub(uint16_t con_handle) {
    int slot = ws_slot_find(con_handle);
    return (slot >= 0) ? &s_ws_filter[slot] : NULL;
}

pipe_ref_t gatt_server_ws_pipe_ref(uint16_t con_handle) {
    pipe_ref_t r = {0, 0, 0, 0};
    int slot = ws_slot_find(con_handle);
    if (slot < 0) { return r; }
    r.kind   = PIPE_KIND_BLE;
    r.slot   = (uint8_t)slot;
    r.handle = con_handle;
    r.epoch  = s_ws_epoch[slot];
    return r;
}

bool gatt_server_ws_send_to_pipe(pipe_ref_t ref, const char *line) {
    if (ref.kind != PIPE_KIND_BLE || ref.slot >= GATTS_MAX_LINKS || !line || !line[0]) {
        return false;
    }
    int i = (int)ref.slot;
    if (!s_ws_sub[i] || s_ws_con[i] != ref.handle || s_ws_epoch[i] != ref.epoch ||
        !pipe_health_is_active(&s_ws_health[i])) {
        return false;
    }
    gatt_server_ws_send_line(ref.handle, line);
    return true;
}

bool gatt_server_ws_get_sub_mask(uint16_t con_handle, uint16_t *out) {
    pipe_sub_t *s = gatt_server_ws_pipe_sub(con_handle);
    if (!s || !out) { return false; }
    *out = s->core_mask;
    return true;
}

bool gatt_server_ws_set_sub_mask(uint16_t con_handle, uint16_t mask) {
    pipe_sub_t *s = gatt_server_ws_pipe_sub(con_handle);
    if (!s) { return false; }
    s->core_mask = (uint16_t)(mask & TOPIC_MASK_ALL);
    return true;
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
    /* Reject reserved always-active GAP/GATT characteristic UUIDs. */
    if (u16 && uuid_is_reserved_chr(u16)) {
        set_rej(GATTS_REJ_CHR_EXISTS, "characteristic UUID reserved by system", err);
        return -17; /* EEXIST */
    }
    /* Reject active System MCUmgr SMP and NUS BLE-WS characteristic UUIDs. */
#if GATTS_HAS_SMP
    if (s_smp_enabled) {
        uint16_t su16 = 0; uint8_t su128[16];
        if (parse_uuid(SMP_CHR_UUID, &su16, su128) && uuid_eq(u16, u128, su16, su128)) {
            set_rej(GATTS_REJ_CHR_EXISTS, "characteristic UUID already registered by system MCUmgr SMP", err);
            return -17; /* EEXIST */
        }
    }
#endif
    if (s_ws_enabled) {
        uint16_t wu16 = 0; uint8_t wu128[16];
        if ((parse_uuid(NUS_RX_UUID, &wu16, wu128) && uuid_eq(u16, u128, wu16, wu128)) ||
            (parse_uuid(NUS_TX_UUID, &wu16, wu128) && uuid_eq(u16, u128, wu16, wu128))) {
            set_rej(GATTS_REJ_CHR_EXISTS, "characteristic UUID already registered by system BLE-WS (NUS)", err);
            return -17; /* EEXIST */
        }
    }
    /* Reject characteristic UUID already registered by another active owner. */
    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        if (s_chrs[i].used && s_chrs[i].owner != owner &&
            uuid_eq(u16, u128, s_chrs[i].uuid16, s_chrs[i].uuid128)) {
            set_rej(GATTS_REJ_CHR_EXISTS, "characteristic UUID already registered by another owner", err);
            return -17; /* EEXIST */
        }
    }
    /* Reject duplicate characteristic UUID anywhere in the staged registration. */
    int8_t cur_svc = (int8_t)(s_stage.nsvc - 1);
    for (int i = 0; i < s_stage.nchr; i++) {
        if (uuid_eq(u16, u128, s_stage.chr[i].uuid16, s_stage.chr[i].uuid128)) {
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
    if (!rebuild_att_db(REBUILD_NOTIFY_PEX, err)) {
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
        (void)rebuild_att_db(REBUILD_NOTIFY_PEX, NULL);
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
        if (!(c->cccd_mode[i] & 0x01u)) { continue; }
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
    if (s_smp_rx_con == con_handle) {
        s_smp_rx_len = 0;
        s_smp_rx_want = 0;
#ifndef BTGW_PERIPH_HOST_TEST
        s_smp_rx_ready = false;
        s_smp_rx_ready_len = 0;
#endif
    }
#ifndef BTGW_PERIPH_HOST_TEST
    if (s_smp_inflight_valid && s_smp_inflight_con == con_handle) { s_smp_inflight_valid = false; }
#endif
#endif
    if (s_ws_rx_con == con_handle) { s_ws_rx_len = 0; s_ws_rx_lines = 0; }
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_svc_changed_sub[i] && s_svc_changed_con[i] == con_handle) {
            s_svc_changed_pending[i] = false;
            s_svc_changed_start[i] = 0;
        }
    }
    cccd_set(s_svc_changed_con, s_svc_changed_sub, con_handle, 0);
    cccd_set(s_smp_con, s_smp_sub, con_handle, 0);
    if (cccd_get(s_ws_con, s_ws_sub, con_handle)) {
        cccd_set(s_ws_con, s_ws_sub, con_handle, 0);
        for (int i = 0; i < GATTS_MAX_LINKS; i++) {
            if (!s_ws_sub[i]) {
                s_ws_epoch[i]++;
                pipe_sub_reset(&s_ws_filter[i]);
                pipe_health_reset(&s_ws_health[i]);
            }
        }
        if (ble_ws_on_disconnect_hook) { ble_ws_on_disconnect_hook(con_handle); }
    }
    ble_tx_drop_con(con_handle);
    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        gatts_chr_t *c = &s_chrs[i];
        if (!c->used) { continue; }
        if (cccd_get(c->cccd_con, c->cccd_mode, con_handle)) {
            cccd_set(c->cccd_con, c->cccd_mode, con_handle, 0);
            emit_ev(27 /* PEX_BT_LOCAL_SUB */, addr, i, NULL, 0, 0);
        }
    }
}

void gatt_server_reset_all_links(void) {
    s_rd_valid = false;
    ble_tx_clear_all();
    s_ws_rx_len = 0;
    s_ws_rx_lines = 0;
    s_ws_rx_con = 0;
    s_ws_in_rpc = false;
#if GATTS_HAS_SMP
    s_smp_rx_len = 0;
    s_smp_rx_want = 0;
    s_smp_rx_con = 0;
#ifndef BTGW_PERIPH_HOST_TEST
    s_smp_rx_ready = false;
    s_smp_rx_ready_len = 0;
    s_smp_inflight_valid = false;
#endif
#endif
    memset(s_svc_changed_con, 0, sizeof s_svc_changed_con);
    memset(s_svc_changed_sub, 0, sizeof s_svc_changed_sub);
    memset(s_svc_changed_pending, 0, sizeof s_svc_changed_pending);
    memset(s_svc_changed_start, 0, sizeof s_svc_changed_start);
    memset(s_smp_con, 0, sizeof s_smp_con);
    memset(s_smp_sub, 0, sizeof s_smp_sub);
    uint16_t ws_drop[GATTS_MAX_LINKS];
    int n_ws_drop = 0;
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_ws_sub[i]) {
            ws_drop[n_ws_drop++] = s_ws_con[i];
        }
    }
    memset(s_ws_con, 0, sizeof s_ws_con);
    memset(s_ws_sub, 0, sizeof s_ws_sub);
    memset(s_ws_epoch, 0, sizeof s_ws_epoch);
    memset(s_ws_filter, 0, sizeof s_ws_filter);
    memset(s_ws_health, 0, sizeof s_ws_health);
    for (int i = 0; i < GATTS_MAX_CHARS; i++) {
        if (!s_chrs[i].used) { continue; }
        memset(s_chrs[i].cccd_con, 0, sizeof s_chrs[i].cccd_con);
        memset(s_chrs[i].cccd_mode, 0, sizeof s_chrs[i].cccd_mode);
    }
    if (ble_ws_on_disconnect_hook) {
        for (int i = 0; i < n_ws_drop; i++) {
            ble_ws_on_disconnect_hook(ws_drop[i]);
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
        "{\"bytes\":%u,\"max_bytes\":%u,\"smp\":%s,\"ws\":%s,\"entries\":[",
        att_db_util_get_size(), MAX_ATT_DB_SIZE,
        s_smp_enabled ? "true" : "false", s_ws_enabled ? "true" : "false");
    bool first = true;
    if (s_smp_enabled && n + 160 < cap) {
        n += (size_t)snprintf(dst + n, cap - n,
            "{\"kind\":\"service\",\"owner\":\"system\",\"uuid\":\"%s\",\"properties\":0},"
            "{\"kind\":\"characteristic\",\"owner\":\"system\",\"uuid\":\"%s\",\"properties\":28}",
            SMP_SVC_UUID, SMP_CHR_UUID);
        first = false;
    }
    if (s_ws_enabled && n + 240 < cap) {
        n += (size_t)snprintf(dst + n, cap - n,
            "%s{\"kind\":\"service\",\"owner\":\"system\",\"uuid\":\"%s\",\"properties\":0},"
            "{\"kind\":\"characteristic\",\"owner\":\"system\",\"uuid\":\"%s\",\"properties\":12},"
            "{\"kind\":\"characteristic\",\"owner\":\"system\",\"uuid\":\"%s\",\"properties\":16}",
            first ? "" : ",", NUS_SVC_UUID, NUS_RX_UUID, NUS_TX_UUID);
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

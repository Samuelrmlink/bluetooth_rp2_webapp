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

#ifdef BTGW_PERIPH_HOST_TEST
/* Declarations for BTstack symbols not yet present in test/host/bt_stub/btstack.h. */
void att_db_util_set_next_handle(uint16_t handle);
void att_set_db(uint8_t const *db);
#endif

#ifndef ORG_BLUETOOTH_CHARACTERISTIC_GATT_DATABASE_HASH
#define ORG_BLUETOOTH_CHARACTERISTIC_GATT_DATABASE_HASH 0x2B2Au
#endif
#ifndef GATT_CLIENT_SUPPORTED_FEATURES
#define GATT_CLIENT_SUPPORTED_FEATURES 0x2B29u
#endif
#ifndef ATT_ERROR_DATABASE_OUT_OF_SYNC
#define ATT_ERROR_DATABASE_OUT_OF_SYNC 0x12u
#endif
#ifndef ATT_ERROR_VALUE_NOT_ALLOWED
#define ATT_ERROR_VALUE_NOT_ALLOWED 0x13u
#endif
#ifndef HCI_CON_HANDLE_INVALID
#define HCI_CON_HANDLE_INVALID 0xFFFFu
#endif
#ifndef ATT_PROPERTY_UUID128
#define ATT_PROPERTY_UUID128 0x200u
#endif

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

#if CONFIG_BT_PERIPHERAL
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
#endif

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

static bool s_min_att_inited;

static void build_minimal_db(void) {
    static uint8_t appearance[2] = { 0x00, 0x00 };
    att_db_util_init();
    att_db_util_set_next_handle(GATTS_HANDLE_GAP_BASE);
    att_db_util_add_service_uuid16(ORG_BLUETOOTH_SERVICE_GENERIC_ACCESS);
    att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GAP_DEVICE_NAME,
        ATT_PROPERTY_READ, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
        (uint8_t *)s_device_name, (uint16_t)strlen(s_device_name));
    att_db_util_add_characteristic_uuid16(
        ORG_BLUETOOTH_CHARACTERISTIC_GAP_APPEARANCE,
        ATT_PROPERTY_READ, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
        appearance, sizeof appearance);
    if (!s_min_att_inited) {
        att_server_init(att_db_util_get_address(), att_read_cb, att_write_cb);
        s_min_att_inited = true;
    } else {
        att_set_db(att_db_util_get_address());
    }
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

#ifndef BTGW_PERIPH_HOST_TEST
static uint32_t gatts_now_ms(void) { return to_ms_since_boot(get_absolute_time()); }
#else
extern uint32_t periph_test_now_ms(void);
static uint32_t gatts_now_ms(void) { return periph_test_now_ms(); }
#endif

/* Double-buffered ATT DB: rebuilds build into att_db_util, copy + patch 0x2B2A
 * into s_att_db[next], and atomically flip s_att_active + att_set_db(). */
static uint8_t  s_att_db[2][MAX_ATT_DB_SIZE];
static uint8_t  s_att_active;
static uint16_t s_att_db_len;
static bool     s_att_server_inited;

static uint16_t s_svc_changed_handle;
static uint16_t s_db_hash_handle;
static uint16_t s_csf_handle;
static uint8_t  s_db_hash[16];
static uint16_t s_svc_changed_con[GATTS_MAX_LINKS];
static uint8_t  s_svc_changed_sub[GATTS_MAX_LINKS];
static bool     s_svc_changed_pending[GATTS_MAX_LINKS];
static uint16_t s_svc_changed_start[GATTS_MAX_LINKS];
static btstack_context_callback_registration_t s_svc_changed_cb[GATTS_MAX_LINKS];

/* Per-connection Robust Caching (0x2B29) & in-flight indication state.
 * Tracked with explicit used flags because con_handle == 0x0000 is valid (ESP32-C6). */
static bool     s_link_used[GATTS_MAX_LINKS];
static uint16_t s_link_con[GATTS_MAX_LINKS];
static bool     s_rob_cache[GATTS_MAX_LINKS];
static bool     s_change_aware[GATTS_MAX_LINKS];
static uint16_t s_change_min_handle[GATTS_MAX_LINKS];
static bool     s_ind_inflight[GATTS_MAX_LINKS];

static int link_slot_find(hci_con_handle_t con) {
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_link_used[i] && s_link_con[i] == con) { return i; }
    }
    return -1;
}

static int link_slot_alloc(hci_con_handle_t con) {
    int slot = link_slot_find(con);
    if (slot >= 0) { return slot; }
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (!s_link_used[i]) {
            s_link_used[i]         = true;
            s_link_con[i]          = con;
            s_rob_cache[i]         = false;
            s_change_aware[i]      = true;
            s_change_min_handle[i] = 0;
            s_ind_inflight[i]      = false;
            return i;
        }
    }
    return -1;
}

static void link_slot_clear(hci_con_handle_t con) {
    int slot = link_slot_find(con);
    if (slot >= 0) {
        s_link_used[slot]         = false;
        s_link_con[slot]          = 0;
        s_rob_cache[slot]         = false;
        s_change_aware[slot]      = false;
        s_change_min_handle[slot] = 0;
        s_ind_inflight[slot]      = false;
    }
}

static bool rob_cache_enabled(hci_con_handle_t con) {
    int slot = link_slot_find(con);
    return (slot >= 0) ? s_rob_cache[slot] : false;
}

static void rob_cache_mark_aware(hci_con_handle_t con) {
    int slot = link_slot_find(con);
    if (slot >= 0) {
        s_change_aware[slot]      = true;
        s_change_min_handle[slot] = 0;
    }
}

static void rob_cache_mark_all_unaware(uint16_t min_handle) {
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_link_used[i] && s_rob_cache[i]) {
            s_change_aware[i] = false;
            if (s_change_min_handle[i] == 0u || min_handle < s_change_min_handle[i]) {
                s_change_min_handle[i] = min_handle;
            }
        }
    }
}

/* Returns true once if a robust-caching client is change-unaware for this handle,
 * transitioning it to change-aware per Core Spec Vol 3 Part G Section 2.5.2.1. */
static bool rob_cache_check_out_of_sync(hci_con_handle_t con, uint16_t handle) {
    int slot = link_slot_find(con);
    if (slot < 0 || !s_rob_cache[slot] || s_change_aware[slot]) { return false; }
    if (handle < s_change_min_handle[slot]) { return false; }
    s_change_aware[slot]      = true;
    s_change_min_handle[slot] = 0;
    return true;
}

static bool ind_is_inflight(hci_con_handle_t con) {
    int slot = link_slot_find(con);
    return (slot >= 0) ? s_ind_inflight[slot] : false;
}

static void ind_set_inflight(hci_con_handle_t con, bool inflight) {
    int slot = inflight ? link_slot_alloc(con) : link_slot_find(con);
    if (slot >= 0) { s_ind_inflight[slot] = inflight; }
}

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
    /* GATT Database Hash (0x2B2A): always readable; reading makes peer change-aware. */
    if (s_db_hash_handle && handle == s_db_hash_handle) {
        if (con != (hci_con_handle_t)HCI_CON_HANDLE_INVALID) {
            rob_cache_mark_aware(con);
        }
        return att_read_callback_handle_blob(s_db_hash, sizeof s_db_hash, off, buf, sz);
    }
    /* Client Supported Features (0x2B29): always readable (1 byte, bit 0 = Robust Caching). */
    if (s_csf_handle && handle == s_csf_handle) {
        uint8_t feat = rob_cache_enabled(con) ? 0x01u : 0x00u;
        return att_read_callback_handle_blob(&feat, 1u, off, buf, sz);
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
        if (!buf && rob_cache_check_out_of_sync(con, handle)) {
            return (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + ATT_ERROR_DATABASE_OUT_OF_SYNC);
        }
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
        if (!buf && rob_cache_check_out_of_sync(con, handle)) {
            return (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + ATT_ERROR_DATABASE_OUT_OF_SYNC);
        }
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
            if (!buf && rob_cache_check_out_of_sync(con, handle)) {
                return (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + ATT_ERROR_DATABASE_OUT_OF_SYNC);
            }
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
                if (rob_cache_check_out_of_sync(con, handle)) {
                    return (uint16_t)(ATT_READ_ERROR_CODE_OFFSET + ATT_ERROR_DATABASE_OUT_OF_SYNC);
                }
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
    /* Client Supported Features (0x2B29): 1 byte, bit 0 = Robust Caching (0->1 only). */
    if (s_csf_handle && handle == s_csf_handle) {
        if (off != 0) { return ATT_ERROR_INVALID_OFFSET; }
        if (sz == 0) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
        bool was_rob = rob_cache_enabled(con);
        bool want_rob = (buf[0] & 0x01u) != 0u;
        if (was_rob && !want_rob) {
            return ATT_ERROR_VALUE_NOT_ALLOWED;
        }
        if (want_rob && !was_rob) {
            int slot = link_slot_alloc(con);
            if (slot >= 0) {
                s_rob_cache[slot]         = true;
                s_change_aware[slot]      = true;
                s_change_min_handle[slot] = 0;
            }
        }
        return 0;
    }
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
        if (rob_cache_check_out_of_sync(con, handle)) { return ATT_ERROR_DATABASE_OUT_OF_SYNC; }
        if (off != 0 || sz < 2) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
        cccd_set(s_smp_con, s_smp_sub, con, (uint8_t)(buf[0] & 0x03u));
        return 0;
    }
    if (s_ws_tx_handle && handle == (uint16_t)(s_ws_tx_handle + 1u)) {
        if (rob_cache_check_out_of_sync(con, handle)) { return ATT_ERROR_DATABASE_OUT_OF_SYNC; }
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
            if (rob_cache_check_out_of_sync(con, handle)) { return ATT_ERROR_DATABASE_OUT_OF_SYNC; }
            if (off != 0 || sz < 2) { return ATT_ERROR_INVALID_ATTRIBUTE_VALUE_LENGTH; }
            uint8_t sub = (uint8_t)(buf[0] & 0x03u);
            cccd_set(c->cccd_con, c->cccd_mode, con, sub);
            emit_ev(27 /* PEX_BT_LOCAL_SUB */, addr, i, NULL, 0, (int)sub);
            return 0;
        }
        if (c->val_handle && handle == c->val_handle) {
            if (rob_cache_check_out_of_sync(con, handle)) { return ATT_ERROR_DATABASE_OUT_OF_SYNC; }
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

    /* Clear per-connection in-flight indication gate before any retry or event. */
    ind_set_inflight(con, false);

    if (s_svc_changed_handle && h == s_svc_changed_handle && st == 0) {
        rob_cache_mark_aware(con);
    }

    /* If a Service Changed indication was deferred while another indication was
     * in flight on this connection, schedule it now that the bearer is idle. */
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (s_svc_changed_sub[i] && s_svc_changed_con[i] == con && s_svc_changed_pending[i]) {
            s_svc_changed_cb[i].callback = svc_changed_can_send_now;
            s_svc_changed_cb[i].context  = (void *)(uintptr_t)i;
            att_server_request_to_send_indication(&s_svc_changed_cb[i], con);
            break;
        }
    }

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
    hci_con_handle_t con = s_svc_changed_con[idx];
    /* Never call att_server_indicate() while ANY indication is already in flight
     * on this connection (prevents BTstack att_server.c:1526 L2CAP buffer leak). */
    if (ind_is_inflight(con)) {
        att_server_request_to_send_indication(&s_svc_changed_cb[idx], con);
        return;
    }
    uint16_t start_h = s_svc_changed_start[idx] ? s_svc_changed_start[idx] : GATTS_HANDLE_PEX_BASE;
    uint8_t range[4] = {
        (uint8_t)(start_h & 0xFFu), (uint8_t)(start_h >> 8), 0xFFu, 0xFFu
    };
    uint8_t st = att_server_indicate(con, s_svc_changed_handle, range, sizeof range);
    if (st == 0) {
        ind_set_inflight(con, true);
        s_svc_changed_pending[idx] = false;
        s_svc_changed_start[idx] = 0;
    } else if (st == ATT_HANDLE_VALUE_INDICATION_IN_PROGRESS || st == BTSTACK_ACL_BUFFERS_FULL) {
        att_server_request_to_send_indication(&s_svc_changed_cb[idx], con);
    } else {
        s_svc_changed_pending[idx] = false;
        s_svc_changed_start[idx] = 0;
    }
}

static void send_service_changed(uint16_t start_handle) {
    if (!s_svc_changed_handle || !start_handle) { return; }
    for (int i = 0; i < GATTS_MAX_LINKS; i++) {
        if (!s_svc_changed_sub[i]) { continue; }
        hci_con_handle_t con = s_svc_changed_con[i];
        if (!s_svc_changed_pending[i] || start_handle < s_svc_changed_start[i]) {
            s_svc_changed_start[i] = start_handle;
        }
#ifdef BTGW_PERIPH_HOST_TEST
        if (!ind_is_inflight(con) && att_server_can_send_packet_now(con)) {
            uint16_t sh = s_svc_changed_start[i];
            uint8_t range[4] = {
                (uint8_t)(sh & 0xFFu), (uint8_t)(sh >> 8), 0xFFu, 0xFFu
            };
            if (att_server_indicate(con, s_svc_changed_handle, range, sizeof range) == 0) {
                ind_set_inflight(con, true);
                s_svc_changed_pending[i] = false;
                s_svc_changed_start[i] = 0;
                continue;
            }
        }
#endif
        s_svc_changed_pending[i] = true;
        s_svc_changed_cb[i].callback = svc_changed_can_send_now;
        s_svc_changed_cb[i].context  = (void *)(uintptr_t)i;
        att_server_request_to_send_indication(&s_svc_changed_cb[i], con);
    }
}

enum {
    REBUILD_NO_NOTIFY   = 0,
    REBUILD_NOTIFY_PEX  = 1, /* Only handles >= 0x0040 changed (GAP/GATT/SMP/NUS invariant) */
    REBUILD_NOTIFY_SYS  = 2, /* System SMP/NUS toggled: handles >= 0x0020 changed */
};

/* Self-contained SHA-256 (FIPS 180-4) for synchronous 16-byte GATT Database Hash
 * computation without external link dependencies in host tests. */
typedef struct {
    uint32_t h[8];
    uint8_t  buf[64];
    uint32_t buf_len;
    uint64_t total_bits;
} gatts_sha256_t;

static const uint32_t s_sha256_k[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static inline uint32_t sha_rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32u - n)); }

static void gatts_sha256_block(gatts_sha256_t *c, const uint8_t b[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
               ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = sha_rotr(w[i - 15], 7) ^ sha_rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = sha_rotr(w[i - 2], 17) ^ sha_rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b0 = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], hh = c->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = sha_rotr(e, 6) ^ sha_rotr(e, 11) ^ sha_rotr(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = hh + S1 + ch + s_sha256_k[i] + w[i];
        uint32_t S0 = sha_rotr(a, 2) ^ sha_rotr(a, 13) ^ sha_rotr(a, 22);
        uint32_t maj = (a & b0) ^ (a & cc) ^ (b0 & cc);
        uint32_t t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1;
        d = cc; cc = b0; b0 = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b0; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f;  c->h[6] += g;  c->h[7] += hh;
}

static void gatts_sha256_init(gatts_sha256_t *c) {
    c->h[0] = 0x6a09e667u; c->h[1] = 0xbb67ae85u; c->h[2] = 0x3c6ef372u; c->h[3] = 0xa54ff53au;
    c->h[4] = 0x510e527fu; c->h[5] = 0x9b05688cu; c->h[6] = 0x1f83d9abu; c->h[7] = 0x5be0cd19u;
    c->buf_len = 0;
    c->total_bits = 0;
}

static void gatts_sha256_update(gatts_sha256_t *c, const uint8_t *data, size_t len) {
    c->total_bits += (uint64_t)len * 8u;
    while (len > 0) {
        size_t take = 64u - c->buf_len;
        if (take > len) { take = len; }
        memcpy(c->buf + c->buf_len, data, take);
        c->buf_len += (uint32_t)take;
        data += take;
        len -= take;
        if (c->buf_len == 64u) {
            gatts_sha256_block(c, c->buf);
            c->buf_len = 0;
        }
    }
}

static void gatts_sha256_final16(gatts_sha256_t *c, uint8_t out[16]) {
    uint64_t bits = c->total_bits;
    uint8_t pad = 0x80u;
    gatts_sha256_update(c, &pad, 1u);
    uint8_t zero = 0u;
    while (c->buf_len != 56u) { gatts_sha256_update(c, &zero, 1u); }
    uint8_t lenbe[8];
    for (int i = 0; i < 8; i++) { lenbe[7 - i] = (uint8_t)((bits >> (i * 8)) & 0xFFu); }
    gatts_sha256_update(c, lenbe, 8u);
    for (int i = 0; i < 4; i++) {
        out[i * 4 + 0] = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(c->h[i] & 0xFFu);
    }
}

/* Compute 16-byte GATT Database Hash over Core Spec hashable attributes in db. */
static void compute_db_hash_from_buf(const uint8_t *db, uint16_t db_sz, uint8_t out[16]) {
    gatts_sha256_t sha;
    gatts_sha256_init(&sha);
    if (db && db_sz >= 3u) {
        uint16_t pos = 1u;
        while (pos + 8u <= db_sz) {
            uint16_t rec_sz = little_endian_read_16(db, (int)pos);
            if (rec_sz == 0u || rec_sz < 8u || (uint32_t)pos + rec_sz > db_sz) { break; }
            uint16_t flags = little_endian_read_16(db, (int)(pos + 2u));
            if ((flags & (uint16_t)ATT_PROPERTY_UUID128) == 0u) {
                uint16_t uuid16 = little_endian_read_16(db, (int)(pos + 6u));
                if (uuid16 == 0x2800u || uuid16 == 0x2801u || uuid16 == 0x2802u ||
                    uuid16 == 0x2803u || uuid16 == 0x2900u) {
                    /* Primary/Secondary/Include Service, Characteristic Decl, Ext Props:
                     * hash handle + uuid16 + value (Core Spec Vol 3 Part G 7.3.1). */
                    gatts_sha256_update(&sha, db + pos + 4u, (size_t)(rec_sz - 4u));
                } else if (uuid16 == 0x2901u || uuid16 == 0x2902u || uuid16 == 0x2903u ||
                           uuid16 == 0x2904u || uuid16 == 0x2905u) {
                    /* Descriptors (CCCD, User Desc, etc.): hash handle + uuid16 only. */
                    gatts_sha256_update(&sha, db + pos + 4u, 4u);
                }
            }
            pos = (uint16_t)(pos + rec_sz);
        }
    }
    gatts_sha256_final16(&sha, out);
}

/* Patch the 16-byte static 0x2B2A Database Hash value directly inside db. */
static bool patch_db_hash_in_buf(uint8_t *db, uint16_t db_sz,
                                 uint16_t db_hash_handle, const uint8_t hash[16]) {
    if (!db || db_sz < 3u || !db_hash_handle) { return false; }
    uint16_t pos = 1u;
    while (pos + 8u <= db_sz) {
        uint16_t rec_sz = little_endian_read_16(db, (int)pos);
        if (rec_sz == 0u || rec_sz < 8u || (uint32_t)pos + rec_sz > db_sz) { break; }
        uint16_t flags  = little_endian_read_16(db, (int)(pos + 2u));
        uint16_t handle = little_endian_read_16(db, (int)(pos + 4u));
        if (handle == db_hash_handle &&
            (flags & (uint16_t)ATT_PROPERTY_UUID128) == 0u &&
            rec_sz == (uint16_t)(8u + 16u)) {
            memcpy(db + pos + 8u, hash, 16u);
            return true;
        }
        pos = (uint16_t)(pos + rec_sz);
    }
    return false;
}

/* Check after every att_db_util_add_* call that BTstack did not silently drop
 * any attribute due to att_db_util_assert_space() hitting MAX_ATT_DB_SIZE. */
static bool db_add_ok(uint16_t prev_sz, uint16_t expect_bytes) {
    uint16_t cur_sz = att_db_util_get_size();
    return cur_sz > prev_sz &&
           (uint32_t)(cur_sz - prev_sz) >= (uint32_t)expect_bytes &&
           cur_sz <= MAX_ATT_DB_SIZE;
}

static bool db_add_svc16(uint16_t uuid16) {
    uint16_t prev = att_db_util_get_size();
    (void)att_db_util_add_service_uuid16(uuid16);
    return db_add_ok(prev, 10u);
}

static bool db_add_svc128(const uint8_t u128[16]) {
    uint16_t prev = att_db_util_get_size();
    (void)att_db_util_add_service_uuid128(u128);
    return db_add_ok(prev, 24u);
}

static bool db_add_chr16(uint16_t uuid16, uint16_t props, uint8_t rsec, uint8_t wsec,
                         uint8_t *data, uint16_t data_len, uint16_t *out_vh) {
    uint16_t prev = att_db_util_get_size();
    uint16_t expect = (uint16_t)(21u + data_len +
                                 ((props & (ATT_PROPERTY_NOTIFY | ATT_PROPERTY_INDICATE)) ? 10u : 0u));
    uint16_t vh = att_db_util_add_characteristic_uuid16(uuid16, props, rsec, wsec, data, data_len);
    if (!db_add_ok(prev, expect)) { return false; }
    if (out_vh) { *out_vh = vh; }
    return true;
}

static bool db_add_chr128(const uint8_t u128[16], uint16_t props, uint8_t rsec, uint8_t wsec,
                          uint8_t *data, uint16_t data_len, uint16_t *out_vh) {
    uint16_t prev = att_db_util_get_size();
    uint16_t expect = (uint16_t)(49u + data_len +
                                 ((props & (ATT_PROPERTY_NOTIFY | ATT_PROPERTY_INDICATE)) ? 10u : 0u));
    uint16_t vh = att_db_util_add_characteristic_uuid128(u128, props, rsec, wsec, data, data_len);
    if (!db_add_ok(prev, expect)) { return false; }
    if (out_vh) { *out_vh = vh; }
    return true;
}

/* Rebuild ATT DB atomically into the inactive double buffer.
 * If stage_owner != NULL, builds with s_stage substituted for stage_owner's
 * services/characteristics (using svc_map) and only commits s_stage into
 * s_svcs/s_chrs if the entire build fits and succeeds. On any overflow/error,
 * s_att_db[s_att_active], s_svcs, s_chrs, and all live handles remain untouched. */
static bool rebuild_att_db_impl(uint8_t notify_scope, void *stage_owner,
                                const int8_t *svc_map, const char **err) {
    static uint8_t appearance[2] = { 0x00, 0x00 };
    uint8_t zero_hash[16];
    memset(zero_hash, 0, sizeof zero_hash);

    uint16_t new_sc_h   = 0;
    uint16_t new_dh_h   = 0;
    uint16_t new_csf_h  = 0;
    uint16_t new_smp_h  = 0;
    uint16_t new_ws_rx  = 0;
    uint16_t new_ws_tx  = 0;
    uint16_t new_chr_vh[GATTS_MAX_CHARS];
    uint16_t new_chr_ch[GATTS_MAX_CHARS];
    memset(new_chr_vh, 0, sizeof new_chr_vh);
    memset(new_chr_ch, 0, sizeof new_chr_ch);

    att_db_util_init();
    uint16_t next_h_floor = GATTS_HANDLE_GAP_BASE;

    /* 1. GAP Service (0x1800) pinned at 0x0001..0x000F */
    att_db_util_set_next_handle(GATTS_HANDLE_GAP_BASE);
    if (!db_add_svc16(ORG_BLUETOOTH_SERVICE_GENERIC_ACCESS) ||
        !db_add_chr16(ORG_BLUETOOTH_CHARACTERISTIC_GAP_DEVICE_NAME,
                      ATT_PROPERTY_READ, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
                      (uint8_t *)s_device_name, (uint16_t)strlen(s_device_name), NULL) ||
        !db_add_chr16(ORG_BLUETOOTH_CHARACTERISTIC_GAP_APPEARANCE,
                      ATT_PROPERTY_READ, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
                      appearance, sizeof appearance, NULL)) {
        if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
        return false;
    }
    next_h_floor = 0x0006u;

    /* 2. GATT Service (0x1801) pinned at 0x0010..0x001F:
     *    0x2A05 Service Changed (+ CCCD), 0x2B2A Database Hash (16B static + dynamic read),
     *    0x2B29 Client Supported Features (Robust Caching). */
    att_db_util_set_next_handle(GATTS_HANDLE_GATT_BASE);
    if (!db_add_svc16(ORG_BLUETOOTH_SERVICE_GENERIC_ATTRIBUTE) ||
        !db_add_chr16(ORG_BLUETOOTH_CHARACTERISTIC_GATT_SERVICE_CHANGED,
                      ATT_PROPERTY_INDICATE | ATT_PROPERTY_DYNAMIC,
                      ATT_SECURITY_NONE, ATT_SECURITY_NONE, NULL, 0, &new_sc_h) ||
        !db_add_chr16(ORG_BLUETOOTH_CHARACTERISTIC_GATT_DATABASE_HASH,
                      ATT_PROPERTY_READ | ATT_PROPERTY_DYNAMIC,
                      ATT_SECURITY_NONE, ATT_SECURITY_NONE,
                      zero_hash, sizeof zero_hash, &new_dh_h) ||
        !db_add_chr16(GATT_CLIENT_SUPPORTED_FEATURES,
                      ATT_PROPERTY_READ | ATT_PROPERTY_WRITE | ATT_PROPERTY_DYNAMIC,
                      ATT_SECURITY_NONE, ATT_SECURITY_NONE, NULL, 0, &new_csf_h)) {
        if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
        return false;
    }
    next_h_floor = (uint16_t)(new_csf_h + 1u);

    /* 3. Optional System MCUmgr SMP OTA Service pinned at 0x0020..0x002F */
#if GATTS_HAS_SMP
    if (s_smp_enabled) {
        uint16_t u16 = 0; uint8_t u128[16];
        if (parse_uuid(SMP_SVC_UUID, &u16, u128)) {
            att_db_util_set_next_handle(GATTS_HANDLE_SMP_BASE);
            if (!db_add_svc128(u128)) {
                if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
                return false;
            }
            if (parse_uuid(SMP_CHR_UUID, &u16, u128)) {
                uint16_t props = ATT_PROPERTY_DYNAMIC | ATT_PROPERTY_WRITE
                               | ATT_PROPERTY_WRITE_WITHOUT_RESPONSE | ATT_PROPERTY_NOTIFY;
                if (!db_add_chr128(u128, props, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
                                   NULL, 0, &new_smp_h)) {
                    if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
                    return false;
                }
                next_h_floor = (uint16_t)(new_smp_h + 2u);
            }
        }
    }
#endif

    /* 3b. Optional System Nordic UART (NUS) BLE-WS Service pinned at 0x0030..0x003F */
    if (s_ws_enabled) {
        uint16_t u16 = 0; uint8_t u128[16];
        if (parse_uuid(NUS_SVC_UUID, &u16, u128)) {
            att_db_util_set_next_handle(GATTS_HANDLE_NUS_BASE);
            if (!db_add_svc128(u128)) {
                if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
                return false;
            }
            if (parse_uuid(NUS_RX_UUID, &u16, u128)) {
                uint16_t props = ATT_PROPERTY_DYNAMIC | ATT_PROPERTY_WRITE
                               | ATT_PROPERTY_WRITE_WITHOUT_RESPONSE;
                if (!db_add_chr128(u128, props, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
                                   NULL, 0, &new_ws_rx)) {
                    if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
                    return false;
                }
            }
            if (parse_uuid(NUS_TX_UUID, &u16, u128)) {
                uint16_t props = ATT_PROPERTY_DYNAMIC | ATT_PROPERTY_NOTIFY;
                if (!db_add_chr128(u128, props, ATT_SECURITY_NONE, ATT_SECURITY_NONE,
                                   NULL, 0, &new_ws_tx)) {
                    if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
                    return false;
                }
                next_h_floor = (uint16_t)(new_ws_tx + 2u);
            }
        }
    }

    /* 4. Active composable services (Host & PEX modules), each pinned to its own
     *    deterministic handle block: 0x0040 + si * 0x0040. */
    for (int si = 0; si < GATTS_MAX_SVCS; si++) {
        int stage_i = -1;
        if (stage_owner && svc_map) {
            for (int k = 0; k < s_stage.nsvc; k++) {
                if (svc_map[k] == si) { stage_i = k; break; }
            }
        }
        bool use_stage = (stage_i >= 0);
        bool use_live  = (!use_stage && s_svcs[si].used && s_svcs[si].owner != stage_owner);
        if (!use_stage && !use_live) { continue; }

        uint16_t slot_base = (uint16_t)(GATTS_HANDLE_PEX_BASE + (uint16_t)si * GATTS_HANDLE_PEX_STRIDE);
        if (slot_base < next_h_floor) {
            if (err) { *err = "service handle block overflow"; }
            return false;
        }
        att_db_util_set_next_handle(slot_base);

        const gatts_svc_t *sv = use_stage ? &s_stage.svc[stage_i] : &s_svcs[si];
        bool ok = sv->uuid16 ? db_add_svc16(sv->uuid16) : db_add_svc128(sv->uuid128);
        if (!ok) {
            if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
            return false;
        }
        next_h_floor = (uint16_t)(slot_base + 1u);

        for (int ci = 0; ci < GATTS_MAX_CHARS; ci++) {
            uint16_t cu16 = 0;
            const uint8_t *cu128 = NULL;
            uint16_t cprops = 0;

            if (use_stage) {
                int found = -1;
                for (int j = 0; j < s_stage.nchr; j++) {
                    if (s_stage.chr[j].target_slot == ci && s_stage.chr[j].stage_svc == stage_i) {
                        found = j;
                        break;
                    }
                }
                if (found < 0) { continue; }
                cu16   = s_stage.chr[found].uuid16;
                cu128  = s_stage.chr[found].uuid128;
                cprops = s_stage.chr[found].props;
            } else {
                const gatts_chr_t *c = &s_chrs[ci];
                if (!c->used || c->svc_slot != si) { continue; }
                cu16   = c->uuid16;
                cu128  = c->uuid128;
                cprops = c->props;
            }

            uint16_t att_props = (uint16_t)((cprops & 0xFFu) | ATT_PROPERTY_DYNAMIC);
            uint8_t rsec = perm_read_sec(cprops);
            uint8_t wsec = perm_write_sec(cprops);
            uint16_t vh = 0;
            bool cok = cu16
                ? db_add_chr16(cu16, att_props, rsec, wsec, NULL, 0, &vh)
                : db_add_chr128(cu128, att_props, rsec, wsec, NULL, 0, &vh);
            if (!cok) {
                if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
                return false;
            }
            new_chr_vh[ci] = vh;
            new_chr_ch[ci] = (att_props & (ATT_PROPERTY_NOTIFY | ATT_PROPERTY_INDICATE))
                             ? (uint16_t)(vh + 1u) : 0u;
            next_h_floor = new_chr_ch[ci] ? (uint16_t)(new_chr_ch[ci] + 1u) : (uint16_t)(vh + 1u);
        }
    }

    uint16_t db_sz = att_db_util_get_size();
    const uint8_t *src = att_db_util_get_address();
    if (!src || db_sz < 3u || db_sz > MAX_ATT_DB_SIZE) {
        if (err) { *err = "database exceeds MAX_ATT_DB_SIZE"; }
        return false;
    }

    /* Copy built DB into the INACTIVE double buffer, compute 16-byte SHA-256
     * Database Hash, and patch 0x2B2A statically inside the inactive buffer. */
    uint8_t next_buf = (uint8_t)(s_att_active ^ 1u);
    uint8_t *dst = s_att_db[next_buf];
    memcpy(dst, src, db_sz);

    uint8_t new_hash[16];
    compute_db_hash_from_buf(dst, db_sz, new_hash);
    if (!patch_db_hash_in_buf(dst, db_sz, new_dh_h, new_hash)) {
        if (err) { *err = "failed to patch database hash"; }
        return false;
    }

    /* All checks passed — commit staged owner entries & live metadata atomically. */
    if (stage_owner && svc_map) {
        for (int i = 0; i < GATTS_MAX_SVCS; i++) {
            if (s_svcs[i].used && s_svcs[i].owner == stage_owner) {
                memset(&s_svcs[i], 0, sizeof s_svcs[i]);
            }
        }
        for (int i = 0; i < GATTS_MAX_CHARS; i++) {
            if (s_chrs[i].used && s_chrs[i].owner == stage_owner) {
                memset(&s_chrs[i], 0, sizeof s_chrs[i]);
            }
        }
        for (int i = 0; i < s_stage.nsvc; i++) {
            s_svcs[svc_map[i]] = s_stage.svc[i];
        }
        for (int i = 0; i < s_stage.nchr; i++) {
            int t = s_stage.chr[i].target_slot;
            gatts_chr_t *c = &s_chrs[t];
            memset(c, 0, sizeof *c);
            c->used     = true;
            c->owner    = stage_owner;
            c->svc_slot = svc_map[s_stage.chr[i].stage_svc];
            c->uuid16   = s_stage.chr[i].uuid16;
            memcpy(c->uuid128, s_stage.chr[i].uuid128, 16);
            snprintf(c->uuid_str, sizeof c->uuid_str, "%s", s_stage.chr[i].uuid_str);
            c->props    = s_stage.chr[i].props;
            c->val_len  = s_stage.chr[i].val_len;
            if (c->val_len) { memcpy(c->val, s_stage.chr[i].val, c->val_len); }
        }
    }
    for (int ci = 0; ci < GATTS_MAX_CHARS; ci++) {
        if (s_chrs[ci].used) {
            s_chrs[ci].val_handle  = new_chr_vh[ci];
            s_chrs[ci].cccd_handle = new_chr_ch[ci];
        }
    }

    s_rd_valid           = false;
    s_svc_changed_handle = new_sc_h;
    s_db_hash_handle     = new_dh_h;
    s_csf_handle         = new_csf_h;
    s_smp_val_handle     = new_smp_h;
    s_ws_rx_handle       = new_ws_rx;
    s_ws_tx_handle       = new_ws_tx;
    memcpy(s_db_hash, new_hash, sizeof s_db_hash);
    s_att_db_len         = db_sz;
    s_att_active         = next_buf;

    /* Call att_server_init() ONLY ONCE on first build; all subsequent updates
     * swap atomically via att_set_db(). */
    if (!s_att_server_inited) {
        att_server_init(s_att_db[s_att_active], att_read_cb, att_write_cb);
        s_att_server_inited = true;
    } else {
        att_set_db(s_att_db[s_att_active]);
    }
    if (!s_att_cb_registered) {
        att_server_register_packet_handler(att_packet_handler);
        s_att_cb_registered = true;
    }

    if (notify_scope == REBUILD_NOTIFY_PEX) {
        rob_cache_mark_all_unaware(GATTS_HANDLE_PEX_BASE);
        send_service_changed(GATTS_HANDLE_PEX_BASE);
    } else if (notify_scope == REBUILD_NOTIFY_SYS) {
        rob_cache_mark_all_unaware(GATTS_HANDLE_SMP_BASE);
        send_service_changed(GATTS_HANDLE_SMP_BASE);
    }
    return true;
}

static bool rebuild_att_db(uint8_t notify_scope, const char **err) {
    return rebuild_att_db_impl(notify_scope, NULL, NULL, err);
}

void gatt_server_init(const char *name) {
    memset(s_svcs, 0, sizeof s_svcs);
    memset(s_chrs, 0, sizeof s_chrs);
    memset(&s_stage, 0, sizeof s_stage);
    memset(s_svc_changed_con, 0, sizeof s_svc_changed_con);
    memset(s_svc_changed_sub, 0, sizeof s_svc_changed_sub);
    memset(s_svc_changed_pending, 0, sizeof s_svc_changed_pending);
    memset(s_svc_changed_start, 0, sizeof s_svc_changed_start);
    memset(s_link_used, 0, sizeof s_link_used);
    memset(s_link_con, 0, sizeof s_link_con);
    memset(s_rob_cache, 0, sizeof s_rob_cache);
    memset(s_change_aware, 0, sizeof s_change_aware);
    memset(s_change_min_handle, 0, sizeof s_change_min_handle);
    memset(s_ind_inflight, 0, sizeof s_ind_inflight);
    memset(s_smp_con, 0, sizeof s_smp_con);
    memset(s_smp_sub, 0, sizeof s_smp_sub);
    memset(s_ws_con, 0, sizeof s_ws_con);
    memset(s_ws_sub, 0, sizeof s_ws_sub);
    memset(s_ws_epoch, 0, sizeof s_ws_epoch);
    memset(s_ws_filter, 0, sizeof s_ws_filter);
    memset(s_ws_health, 0, sizeof s_ws_health);
    memset(s_att_db, 0, sizeof s_att_db);
    s_att_active = 0;
    s_att_db_len = 0;
    s_svc_changed_handle = 0;
    s_db_hash_handle = 0;
    s_csf_handle = 0;
    memset(s_db_hash, 0, sizeof s_db_hash);
    s_smp_enabled = false;
    s_ws_enabled = false;
    s_ws_rx_len = 0;
    s_ws_rx_lines = 0;
    s_ws_in_rpc = false;
    ble_tx_clear_all();
#if GATTS_HAS_SMP && !defined(BTGW_PERIPH_HOST_TEST)
    s_smp_inflight_valid = false;
#endif
#ifdef BTGW_PERIPH_HOST_TEST
    s_att_server_inited = false;
    s_att_cb_registered = false;
#endif
    snprintf(s_default_name, sizeof s_default_name, "%s", name && *name ? name : "btgw");
    snprintf(s_device_name, sizeof s_device_name, "%s", s_default_name);
    (void)rebuild_att_db(REBUILD_NO_NOTIFY, NULL);
    printf("bt: local GATT database %u bytes (name \"%s\")\n",
           s_att_db_len, s_device_name);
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
        return false;
    }
    set_rej(GATTS_REJ_NONE, NULL, NULL);
    printf("bt: system MCUmgr BLE SMP %s (%u bytes)\n",
           enabled ? "enabled" : "disabled", s_att_db_len);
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
        return false;
    }
    set_rej(GATTS_REJ_NONE, NULL, NULL);
    printf("bt: system NUS BLE-WS %s (%u bytes)\n",
           enabled ? "enabled" : "disabled", s_att_db_len);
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

    /* Assign deterministic service slots: prefer reusing this owner's existing
     * slots first so re-committing keeps stable handles, then take free slots. */
    int8_t svc_map[GATTS_MAX_SVCS];
    bool   slot_used[GATTS_MAX_SVCS];
    for (int i = 0; i < GATTS_MAX_SVCS; i++) {
        svc_map[i]   = -1;
        slot_used[i] = (s_svcs[i].used && s_svcs[i].owner != owner);
    }
    for (int i = 0; i < s_stage.nsvc; i++) {
        int slot = -1;
        for (int k = 0; k < GATTS_MAX_SVCS; k++) {
            if (!slot_used[k] && s_svcs[k].used && s_svcs[k].owner == owner) {
                slot = k;
                break;
            }
        }
        if (slot < 0) {
            for (int k = 0; k < GATTS_MAX_SVCS; k++) {
                if (!slot_used[k]) {
                    slot = k;
                    break;
                }
            }
        }
        svc_map[i]      = (int8_t)slot;
        slot_used[slot] = true;
    }

    s_stage.active = false;
    if (!rebuild_att_db_impl(REBUILD_NOTIFY_PEX, owner, svc_map, err)) {
        set_rej(GATTS_REJ_FULL, (err && *err) ? *err : "database exceeds MAX_ATT_DB_SIZE", err);
        return false;
    }
    set_rej(GATTS_REJ_NONE, NULL, NULL);
    printf("bt: local GATT database rebuilt, %u bytes\n", s_att_db_len);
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
    /* Never call att_server_indicate() while another indication (e.g. 0x2A05 Service
     * Changed or an earlier PEX indication) is in flight on this connection: BTstack's
     * att_server.c:1526 only releases the L2CAP outgoing buffer on EATT bearers and
     * leaks it permanently on normal LE ATT bearers. */
    if (ind_is_inflight(d->con_handle)) { return -16; /* PEX_EBUSY */ }
    if (!att_server_can_send_packet_now(d->con_handle)) { return -11; /* PEX_EAGAIN */ }
    uint8_t st = att_server_indicate(d->con_handle, c->val_handle, c->val, c->val_len);
    if (st == 0) {
        ind_set_inflight(d->con_handle, true);
        return 1;
    }
    return (st == ATT_HANDLE_VALUE_INDICATION_IN_PROGRESS) ? -16 : -12;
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
    link_slot_clear(con_handle);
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
    memset(s_link_used, 0, sizeof s_link_used);
    memset(s_link_con, 0, sizeof s_link_con);
    memset(s_rob_cache, 0, sizeof s_rob_cache);
    memset(s_change_aware, 0, sizeof s_change_aware);
    memset(s_change_min_handle, 0, sizeof s_change_min_handle);
    memset(s_ind_inflight, 0, sizeof s_ind_inflight);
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
        s_att_db_len, MAX_ATT_DB_SIZE,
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

uint16_t gatt_server_db_size(void) { return s_att_db_len; }

#endif /* CONFIG_BT_PERIPHERAL */

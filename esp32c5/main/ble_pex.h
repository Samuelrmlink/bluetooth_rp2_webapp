#ifndef C5_BLE_PEX_H
#define C5_BLE_PEX_H

#include "pex_rt.h"

/* NimBLE when CONFIG_C5_BLE is on. The bt group still links when it is off. */
void ble_pex_start(void);
void ble_pex_poll(void);
void ble_pex_unload(pex_mod_t *m);

/* The scan table for the web scanner, one device as the RP2350's
 * bt_device_json shape (addr, rssi, name, mfg_data, service_uuids,
 * uuids128, adv, rsp). 0 devices when BLE is off. */
int ble_scan_count(void);
int ble_scan_json(int i, char *dst, size_t cap);            /* length, or -1 */
/* One device that changed since it was last returned here; 0 when none. */
int ble_scan_next_dirty(char *dst, size_t cap);
/* Scope scan.device emission to an explicit UI scan (scan.start/scan.stop). */
void ble_scan_set_ui_active(bool active);

/* For the web GATT front-end (ble_web.c), RP2350-shaped. Callers hold
 * pex_host_lock. A link the web opened answers PEX_EBUSY to a module, and a
 * module's link answers PEX_EBUSY here. */
typedef struct {
    int up, ready, discovering, web, module, mtu, role;
} ble_link_view_t;
int ble_link_view(const uint8_t *addr, ble_link_view_t *v);  /* PEX_ENOENT: no link */
int ble_link_max(void);
int ble_state(char *addr18);                                 /* 1 once synced */
int ble_link_at(int i, uint8_t addr[6]);                    /* PEX_ENOENT: slot not up */
int ble_web_connect(const uint8_t *addr);                   /* PEX_EPENDING, OK, EBUSY, ENOENT */
int ble_web_disconnect(const uint8_t *addr);
int ble_gatt_summary_json(const uint8_t *addr, char *dst, size_t cap);
int ble_gatt_service_json(const uint8_t *addr, int si, char *dst, size_t cap);
int ble_gatt_resolve(const uint8_t *addr, const char *path); /* "s.k" -> chr index */
int ble_gatt_where(const uint8_t *addr, int chr, int *si, int *k, char *uuid, size_t ucap);

/* BLE peripheral discoverability policy, default adv interval, and System MCUmgr SMP. */
typedef enum {
    BLE_DISC_NEVER       = 0,
    BLE_DISC_ALWAYS      = 1,
    BLE_DISC_WIFI        = 2,
    BLE_DISC_WIREGUARD   = 3,
    BLE_DISC_RECENT_BOOT = 4,
} ble_disc_mode_t;

#define BLE_BOOT_TIMEOUT_DEF_S   300u
#define BLE_BOOT_TIMEOUT_MIN_S    30u
#define BLE_BOOT_TIMEOUT_MAX_S 86400u
#define BLE_ADV_INT_DEF_MS       100u
#define BLE_ADV_INT_MIN_MS        20u
#define BLE_ADV_INT_MAX_MS     10240u

const char     *ble_pex_disc_mode_name(ble_disc_mode_t mode);
bool            ble_pex_disc_mode_parse(const char *str, ble_disc_mode_t *out);
void            ble_pex_set_disc_mode(ble_disc_mode_t mode);
ble_disc_mode_t ble_pex_get_disc_mode(void);
void            ble_pex_set_boot_timeout_s(uint32_t seconds);
uint32_t        ble_pex_get_boot_timeout_s(void);
uint32_t        ble_pex_boot_remaining_s(void);
void            ble_pex_set_default_adv_interval_ms(uint16_t ms);
uint16_t        ble_pex_get_default_adv_interval_ms(void);
void            ble_pex_set_discoverable(bool on);
bool            ble_pex_is_discoverable(void);
bool            ble_pex_is_adv_active(void);
bool            ble_pex_set_smp(bool enable);
bool            ble_pex_smp_enabled(void);
bool            ble_pex_set_ws(bool enable);
bool            ble_pex_ws_enabled(void);

/* Preferred ATT MTU (23..ceiling) and live per-link MTU request. */
uint16_t ble_pex_mtu_ceiling(void);
uint16_t ble_pex_mtu_get(void);
uint16_t ble_pex_mtu_saved(void);
int ble_pex_mtu_set(uint16_t mtu);
void ble_pex_mtu_restore(uint16_t pref, uint16_t saved);
int ble_pex_request_mtu(const uint8_t addr[6], uint16_t want_mtu, uint16_t *old_mtu_out);

/* System-wide BLE scan rate limits & connect retries (matches RP2350 le_scan_rate_t). */
typedef struct {
    uint16_t idle_interval_ms;  /* 30..2000 ms, default 100 */
    uint16_t idle_window_ms;    /* 10..idle_interval_ms, default 30 */
    uint16_t conn_interval_ms;  /* 30..2000 ms, default 150 */
    uint16_t conn_window_ms;    /* 10..conn_interval_ms, default 30 */
    uint8_t  connect_retries;   /* 0..5, default 2 */
} ble_scan_rate_t;
void ble_pex_scan_rate_get(ble_scan_rate_t *out);
bool ble_pex_scan_rate_set(const ble_scan_rate_t *in);

/* Persist cfg/bt.json (max_mtu, io_capability, mitm, ble_discoverable). */
int ble_pex_cfg_save(void);

/* Bonding/SM helpers for ble_web.c. */
const char *ble_pex_policy_name(void);
const char *ble_pex_io_name(void);
bool ble_pex_mitm(void);
int ble_pex_decline(const uint8_t addr[6]);
int ble_pex_bonds_json(char *dst, size_t cap);

/* Asynchronous completion callbacks invoked on the poll task with pex_host_lock held. */
typedef struct {
    uint8_t addr[6];
    uint16_t previous;
    uint16_t requested;
    uint16_t mtu;
    bool changed;
    char status[16];
    char message[96];
} ble_mtu_result_t;

enum {
    BLE_SEC_CB_DISP = 1,      /* value = 6-digit passkey to display */
    BLE_SEC_CB_REQUIRED = 2,  /* value = att_error, detail = policy name */
    BLE_SEC_CB_ANSWERED = 3,  /* detail = "script" | "api" */
};

typedef void (*ble_mtu_cb_t)(const ble_mtu_result_t *res);
typedef void (*ble_sec_cb_t)(const uint8_t addr[6], int kind, uint32_t value, const char *detail);
void ble_pex_set_mtu_cb(ble_mtu_cb_t fn);
void ble_pex_set_sec_cb(ble_sec_cb_t fn);
int ble_pex_last_conn_rc(void);
int ble_pex_last_adv_rc(void);
size_t ble_pex_smp_take(uint8_t *dst, size_t cap, uint16_t *conn_out, uint16_t *handle_out);
void ble_pex_smp_send_rsp(uint16_t conn, uint16_t handle, const uint8_t *rsp, size_t len);
size_t ble_pex_ws_take(char *dst, size_t cap, uint16_t *conn_out);
void ble_pex_ws_send_line(uint16_t conn, const char *line, size_t len);
void ble_pex_ws_broadcast_line(const char *line, size_t len);
bool ble_pex_ws_has_subs(void);
int ble_pex_ws_list_subs(uint16_t *conns, int max);

#endif

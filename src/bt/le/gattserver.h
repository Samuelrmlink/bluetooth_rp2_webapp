#ifndef BTGW_GATTSERVER_H
#define BTGW_GATTSERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "api/pipe_sub.h"

/* Reserved owner sentinels for the composable local GATT server.
 * PEX modules pass their pex_mod_t * pointer as owner. */
#define GATTS_OWNER_HOST     ((void *)(uintptr_t)2)

/* Optional high-byte security permission bits matching pex/host_api.json */
#define GATTS_PERM_READ_ENC   0x0100u
#define GATTS_PERM_WRITE_ENC  0x0200u
#define GATTS_PERM_READ_AUTH  0x0400u
#define GATTS_PERM_WRITE_AUTH 0x0800u
#define GATTS_PERM_READ_BOND  0x1000u
#define GATTS_PERM_WRITE_BOND 0x2000u

#define GATTS_VAL_MAX 252u

/* Permanently pinned ATT handle blocks so dynamic PEX service updates never
 * shift GAP, GATT, SMP, NUS, or other PEX modules' ATT handles. */
#define GATTS_HANDLE_GAP_BASE    0x0001u /* 0x0001..0x000F: GAP Service (0x1800) */
#define GATTS_HANDLE_GATT_BASE   0x0010u /* 0x0010..0x001F: GATT Service (0x1801) */
#define GATTS_HANDLE_SMP_BASE    0x0020u /* 0x0020..0x002F: System MCUmgr SMP */
#define GATTS_HANDLE_NUS_BASE    0x0030u /* 0x0030..0x003F: System BLE-WS NUS */
#define GATTS_HANDLE_PEX_BASE    0x0040u /* 0x0040+: Dynamic PEX/Host services */
#define GATTS_HANDLE_PEX_STRIDE  0x0040u /* Per-service-slot handle block stride */

/* Trampoline registered by pex_gw_bt.c so gattserver.c stays decoupled from
 * pex_call() and remains host-unit-testable. */
typedef int (*gatts_read_trampoline_t)(void *owner, void *fn, void *arg,
                                       const uint8_t addr[6], int chr,
                                       uint16_t offset, uint8_t *out, uint16_t max_len);

typedef void (*gatts_event_fn_t)(int kind, const uint8_t *addr, int chr,
                                 const uint8_t *data, uint16_t len, int status);

void gatt_server_set_hooks(gatts_read_trampoline_t read_tramp, gatts_event_fn_t ev_fn);

/* Build and install the default local ATT database. Call after l2cap_init()
 * and before hci_power_control(). */
void gatt_server_init(const char *name);

uint16_t gatt_server_db_size(void);

/* Set or reset GAP Device Name (0x2A00). NULL or empty restores the initial hostname. */
bool gatt_server_set_name(const char *name);
const char *gatt_server_get_name(void);

/* System MCUmgr SMP OTA GATT service toggle (independent of PEX services). */
bool gatt_server_set_smp(bool enabled, const char **err);
bool gatt_server_smp_enabled(void);

/* System Nordic UART (NUS) BLE-WS GATT service carrying newline-delimited /ws JSON. */
typedef void (*gatts_ws_rx_fn_t)(uint16_t con_handle, const char *line);
bool gatt_server_set_ws(bool enabled, const char **err);
bool gatt_server_ws_enabled(void);
void gatt_server_set_ws_handler(gatts_ws_rx_fn_t fn);
void gatt_server_ws_poll(void);
void gatt_server_ws_send_line(uint16_t con_handle, const char *line);
void gatt_server_ws_emit_masked(uint16_t topic_bit, const char *line);
void gatt_server_ws_emit_core(uint16_t core_bit, pipe_rate_t rate, const char *line);
void gatt_server_ws_emit_pex(int mod_slot, int ev_id, pipe_rate_t rate, const char *line);
uint16_t gatt_server_ws_any_sub_mask(void);
bool gatt_server_ws_any_wants_pex(int mod_slot, int ev_id);
void gatt_server_ws_rebind_all_subs(void);
bool gatt_server_ws_get_sub_mask(uint16_t con_handle, uint16_t *out);
bool gatt_server_ws_set_sub_mask(uint16_t con_handle, uint16_t mask);
pipe_sub_t *gatt_server_ws_pipe_sub(uint16_t con_handle);
pipe_ref_t gatt_server_ws_pipe_ref(uint16_t con_handle);
bool gatt_server_ws_send_to_pipe(pipe_ref_t ref, const char *line);

/* --- Composable multi-owner runtime service API ---------------------------
 * Each owner (GATTS_OWNER_HOST, or a pex_mod_t *) stages its own services via
 * begin_owner -> add_service_owner -> add_chr_owner -> commit_owner.
 * Committing replaces ONLY that owner's services, preserving System services
 * (GAP, GATT Service Changed, MCUmgr SMP) and all other owners' services. */
bool gatt_server_begin_owner(void *owner, const char **err);
bool gatt_server_add_service_owner(void *owner, const char *uuid, const char **err);
/* Returns stable logical chr_id >= 0 on success, or -1 on error. */
int  gatt_server_add_chr_owner(void *owner, const char *uuid, uint16_t properties,
                               const uint8_t *value, uint16_t len,
                               uint16_t *out_handle, const char **err);
bool gatt_server_commit_owner(void *owner, const char **err);
bool gatt_server_remove_owner(void *owner);

/* Live value updates, optional on-demand read callbacks, and notify/indicate.
 * Return codes: >= 0 ok (notify returns count sent), -1 invalid, -2 no mem/space,
 * -3 not found/perm, -11 EAGAIN (TX full), -12 EIO, -16 EBUSY, -19 ENOTSUP. */
int gatt_server_update(void *owner, int chr_id, const void *data, uint16_t len);
int gatt_server_on_read(void *owner, int chr_id, void *fn, void *arg);
int gatt_server_notify(void *owner, const uint8_t *addr, int chr_id, const void *data, uint16_t len);
int gatt_server_indicate(void *owner, const uint8_t *addr, int chr_id, const void *data, uint16_t len);
int gatt_server_subs(void *owner, const uint8_t *addr, int chr_id);

/* Global policy toggle: when true (bond.policy == "always"), all user/PEX
 * characteristics require an active bond regardless of per-characteristic flags. */
void gatt_server_set_require_bond(bool required);
bool gatt_server_require_bond(void);

/* Notify GATT server when any ACL link disconnects so per-link CCCDs clear. */
void gatt_server_on_disconnect(uint16_t con_handle, const uint8_t *addr);

/* Reset all per-link TX/RX/CCCD/SMP state when HCI goes down (e.g. C6 reboot). */
void gatt_server_reset_all_links(void);

/* Rejection reason codes matching PEX_GATT_REJ_* in pex/host_api.json. */
enum {
    GATTS_REJ_NONE        = 0,
    GATTS_REJ_UNSUPPORTED = 1,
    GATTS_REJ_DISABLED    = 2,
    GATTS_REJ_SVC_EXISTS  = 3,
    GATTS_REJ_CHR_EXISTS  = 4,
    GATTS_REJ_BUSY        = 5,
    GATTS_REJ_FULL        = 6,
    GATTS_REJ_INVALID     = 7,
    GATTS_REJ_NOT_READY   = 8,
};

int gatt_server_last_rej(const char **msg_out);

/* Backward-compatible wrappers (operate on GATTS_OWNER_HOST). */
void gatt_server_begin(void);
bool gatt_server_add_service(const char *uuid, const char **err);
bool gatt_server_add_characteristic(const char *uuid, uint16_t properties,
                                    const uint8_t *value, uint16_t len,
                                    uint16_t *out_handle, const char **err);
bool gatt_server_commit(const char **err);

/* Current database summary as JSON. */
size_t gatt_server_json(char *dst, size_t cap);

#endif

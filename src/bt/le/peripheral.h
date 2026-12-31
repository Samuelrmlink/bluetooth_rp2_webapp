#ifndef BTGW_BT_PERIPHERAL_H
#define BTGW_BT_PERIPHERAL_H

#include <stdbool.h>
#include <stdint.h>

#include "api/api.h"

/* Fine-grained BLE discovery policy modes (persisted in cfg/bt.json). */
typedef enum {
    BT_DISC_NEVER       = 0,
    BT_DISC_ALWAYS      = 1,
    BT_DISC_WIFI        = 2,
    BT_DISC_WIREGUARD   = 3,
    BT_DISC_RECENT_BOOT = 4,
} bt_disc_mode_t;

/* Flags for bt_adv_config_owner() matching pex/host_api.json */
#define BT_ADV_F_CONNECTABLE   (1u << 0)
#define BT_ADV_F_AUTO_RESTART  (1u << 1)
#define BT_ADV_F_INCLUDE_SMP   (1u << 2)

#define BT_BOOT_TIMEOUT_DEF_S   300u
#define BT_BOOT_TIMEOUT_MIN_S    30u
#define BT_BOOT_TIMEOUT_MAX_S 86400u

#define BT_ADV_INT_DEF_MS       100u
#define BT_ADV_INT_MIN_MS        20u
#define BT_ADV_INT_MAX_MS     10240u

const char    *bt_disc_mode_name(bt_disc_mode_t mode);
bool           bt_disc_mode_parse(const char *str, bt_disc_mode_t *out);

/* Arm the BLE peripheral handler. Default policy is BT_DISC_NEVER until
 * configured via cfg/bt.json, bt.discoverable, or a PEX module. */
void bt_peripheral_init(const char *name);

/* Periodic main-loop tick: evaluates discovery policy (wifi/wireguard/recent_boot),
 * Layer-1 beacon burst expiration, and Layer-3 multi-UUID rotation. */
void bt_peripheral_tick(void);

/* Discovery policy & default advertising interval controls. */
void           bt_adv_set_disc_mode(bt_disc_mode_t mode);
bt_disc_mode_t bt_adv_get_disc_mode(void);
void           bt_adv_set_boot_timeout_s(uint32_t seconds);
uint32_t       bt_adv_get_boot_timeout_s(void);
uint32_t       bt_adv_boot_remaining_s(void);
void           bt_adv_set_default_interval_ms(uint16_t ms);
uint16_t       bt_adv_get_default_interval_ms(void);

/* Backward-compatible boolean helpers (ALWAYS vs NEVER). */
void bt_adv_set_discoverable(bool on);
bool bt_adv_is_discoverable(void);
bool bt_adv_is_active(void);
bool bt_adv_policy_active(void);

/* Bitmask matching PEX_BT_PERIPH_* in pex/host_api.json. */
#define BT_PERIPH_ST_SUPPORTED (1u << 0)
#define BT_PERIPH_ST_ENABLED   (1u << 1)
#define BT_PERIPH_ST_ADV       (1u << 2)
#define BT_PERIPH_ST_SMP       (1u << 3)

int bt_periph_state_flags(void);
typedef void (*bt_periph_state_cb_t)(int state_flags, const char *mode_name);
void bt_periph_set_state_cb(bt_periph_state_cb_t cb);

/* Re-evaluate advertising after System SMP or GATT name changes. */
void bt_adv_refresh(void);

/* Dual-role lifecycle hooks from central.c / bt.c. */
void bt_adv_on_periph_connect(void);
void bt_adv_on_periph_disconnect(void);
int  bt_adv_periph_link_count(void);

/* Owner-tracked Layer-2 custom advertising, Layer-1 beacon bursts,
 * Layer-3 advertised service UUIDs, and PEX interval override.
 * Return codes: 0 ok, -1 invalid, -2 nomem, -16 busy (another owner holds Layer 2). */
int  bt_adv_data_owner(void *owner, const uint8_t *adv, uint16_t adv_len,
                       const uint8_t *scan_rsp, uint16_t scan_len);
int  bt_adv_config_owner(void *owner, uint32_t flags);
int  bt_adv_start_owner(void *owner, uint16_t interval_min, uint16_t interval_max);
int  bt_adv_stop_owner(void *owner);
int  bt_adv_set_interval_owner(void *owner, uint16_t min_ms, uint16_t max_ms);
int  bt_adv_service_set(void *owner, const char *uuid, bool enable);
int  bt_adv_beacon(const uint8_t *data, uint16_t len, uint32_t duration_ms, uint16_t interval_ms);
void bt_adv_unload(void *owner);

/* Legacy host wrappers (owner = NULL / host). */
int  bt_adv_data(const uint8_t *adv, uint16_t adv_len,
                 const uint8_t *scan_rsp, uint16_t scan_len);
int  bt_adv_start(uint16_t interval_min, uint16_t interval_max);
void bt_adv_stop(void);
int  bt_adv_set_addr_owner(void *owner, const uint8_t addr[6]);
int  bt_adv_set_public_addr_owner(void *owner, const uint8_t addr[6]);
int  bt_adv_set_addr(const uint8_t addr[6]);
int  bt_adv_set_public_addr(const uint8_t addr[6]);

/* bt.smp RPC: enable/disable System MCUmgr OTA over BLE (persisted in cfg/bt.json). */
void op_bt_smp(const char *params, api_reply_fn reply, void *ctx, long id);

#endif

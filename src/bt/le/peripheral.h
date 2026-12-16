#ifndef BTGW_BT_PERIPHERAL_H
#define BTGW_BT_PERIPHERAL_H

#include <stdbool.h>
#include <stdint.h>

#include "api/api.h"

/* Arm the BLE peripheral handler. Default advertising stays OFF until
 * bt_adv_set_discoverable(true) or bt_adv_start() enables it and the
 * controller reports HCI_STATE_WORKING. */
void bt_peripheral_init(const char *name);

/* Enable or disable default BLE peripheral discoverability (advertising).
 * Default is false (off). Enabling starts default advertising immediately
 * once HCI is working unless custom PEX advertising (bt_adv_start) is active.
 * Disabling stops advertising immediately. */
void bt_adv_set_discoverable(bool on);
bool bt_adv_is_discoverable(void);
/* Live controller advertising state. */
bool bt_adv_is_active(void);

/* 0..31 byte payload for the next bt_adv_start. 0 ok, -1 invalid.
 * Does not change an advertisement that is already on. */
int bt_adv_data(const uint8_t *adv, uint16_t adv_len,
                const uint8_t *scan_rsp, uint16_t scan_len);
/* A zero bound is 0x00A0 / 0x00F0 (0.625 ms units). 0 ok, -1 illegal. */
int bt_adv_start(uint16_t interval_min, uint16_t interval_max);
void bt_adv_stop(void);
/* Static random address BTstack sends before advertising. 0 ok, -1 if addr is NULL. */
int bt_adv_set_addr(const uint8_t addr[6]);

/* GAP plus the MCUmgr SMP service, then commit. Replaces the local list. */
void op_bt_smp(const char *params, api_reply_fn reply, void *ctx, long id);

#endif

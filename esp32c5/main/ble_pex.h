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

#endif

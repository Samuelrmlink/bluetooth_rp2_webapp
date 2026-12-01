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

/* For the web GATT front-end (ble_web.c), RP2350-shaped. Callers hold
 * pex_host_lock. A link the web opened answers PEX_EBUSY to a module, and a
 * module's link answers PEX_EBUSY here. */
typedef struct {
    int up, ready, discovering, web, module, mtu;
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

#endif

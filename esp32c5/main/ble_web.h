#ifndef BLE_WEB_H
#define BLE_WEB_H

#include <stdbool.h>
#include <stddef.h>

/* dev.*, gatt.*, bt.* and bond.* for the web app's Scanner, GATT, GATT Events
 * and Settings -> Bluetooth windows, RP2350-shaped (see ble_web.c). Without
 * BLE, only bt.discoverable is answered (with ble_supported:false). */
bool ble_web_owns(const char *op);
int ble_web_op(const char *op, const char *frame, char *dst, size_t cap, const char **err, const char **code);
/* Registers the event listener. Call once at boot, outside any module. */
void ble_web_start(void);

#endif

#ifndef BLE_WEB_H
#define BLE_WEB_H

#include <stdbool.h>
#include <stddef.h>

/* dev.*, gatt.* and bt.* for the web app's Scanner, GATT and GATT Events
 * windows, RP2350-shaped (see ble_web.c). False for every op without BLE. */
bool ble_web_owns(const char *op);
int ble_web_op(const char *op, const char *frame, char *dst, size_t cap, const char **err, const char **code);
/* Registers the event listener. Call once at boot, outside any module. */
void ble_web_start(void);

#endif

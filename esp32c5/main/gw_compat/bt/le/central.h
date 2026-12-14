#ifndef BTGW_ESP_COMPAT_CENTRAL_H
#define BTGW_ESP_COMPAT_CENTRAL_H
/* The part of the RP2350's src/bt/le/central.h that src/pex/pex_scan_sched.c
 * uses, for the ESP-IDF image. The scheduler compiles unchanged; these scan
 * calls are ble_pex.c on NimBLE. Reached through -iquote for that file only. */
#include <stdbool.h>
#include <stdint.h>

#define BT_UUIDS_MAX 4

typedef struct {
    bool     active;
    int8_t   rssi_min;
    char     name_prefix[16];
    uint8_t  mfg_prefix[8];
    uint8_t  mfg_prefix_len;
    uint16_t uuid16[BT_UUIDS_MAX];
    uint8_t  n_uuid16;
} le_scan_filter_t;

/* Start or restart the one scan. duration_ms 0 = until stopped. The ESP
 * image applies only f->active; the web page filters what it shows. */
bool le_scan_start(const le_scan_filter_t *f, uint32_t duration_ms);
void le_scan_stop(void);
bool le_scanning(void);
/* Changes on every le_scan_start. */
uint32_t le_scan_gen(void);
/* A connect is outstanding, or a live link is still walking GATT. */
bool le_bringup_busy(void);

#endif

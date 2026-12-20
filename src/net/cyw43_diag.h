#ifndef BTGW_CYW43_DIAG_H
#define BTGW_CYW43_DIAG_H

/*
 * Diagnostic link-time wrappers around cyw43_ll_ioctl / wifi_join / wifi_scan /
 * wifi_ap_init (enabled whenever CONFIG_RADIO_CYW43 is on; crashlog recording
 * is gated on CONFIG_SD_CRASHLOG). Tracks consecutive ioctl timeouts for
 * wedged-radio self-recovery and records errors/stalls into crashlog.
 */
#include <stdint.h>
#include "autoconf.h"

typedef struct {
    uint32_t ioctl_errs;
    uint32_t ioctl_timeouts;
    uint32_t ioctl_slow;
    uint32_t last_cmd;
    uint32_t last_iface;
    int32_t  last_rc;
    uint32_t last_us;
    char     last_op[16];
} cyw43_diag_snap_t;

#if CONFIG_RADIO_CYW43
void     cyw43_diag_snap(cyw43_diag_snap_t *out);
uint32_t cyw43_diag_consec_timeouts(void);
#else
static inline void cyw43_diag_snap(cyw43_diag_snap_t *out) {
    if (out) { *out = (cyw43_diag_snap_t){0}; }
}
static inline uint32_t cyw43_diag_consec_timeouts(void) { return 0; }
#endif

#endif /* BTGW_CYW43_DIAG_H */

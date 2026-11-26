#ifndef BTGW_PEX_SCAN_SCHED_H
#define BTGW_PEX_SCAN_SCHED_H
/* The scan scheduler (pex_scan_sched.c). The pex_bt_scan* and pex_bt_quiet*
 * calls themselves are declared in pex_api.h. */
#include <stddef.h>
#include "pex_rt.h"
#include "bt/le/central.h"

void pex_scan_sched_apply(void);               /* every poll, and inside each call */
void pex_scan_sched_unload(pex_mod_t *m);      /* a module unloads: its request and slot go */

/* The gateway's own high-priority request (the web Scanner and scan.start).
 * duration_ms 0 stays until pex_scan_sched_gateway_stop. The filter is used
 * while this request is what the radio is serving. Stopping it does not
 * cancel a module that still wants a burst. */
int pex_scan_sched_gateway(uint32_t duration_ms, int active, const le_scan_filter_t *filter);
void pex_scan_sched_gateway_stop(void);
int pex_gw_bt_sched_json(char *buf, size_t cap);
int pex_gw_bt_quiet_revoke(void);
#endif

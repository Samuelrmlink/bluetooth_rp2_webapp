/*
 * Incremental XIP compaction API (pex_xip.c).
 *
 * Moves at most one 4 KB sector (or commits one index sector) per step so
 * Core-0's cooperative main loop can service BLE/BTstack, Wi-Fi, and USB
 * between every single flash operation.
 */
#ifndef PEX_XIP_H
#define PEX_XIP_H

#include <stdbool.h>
#include <stdint.h>
#include "pex_rt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Begin an incremental compaction. Performs zero flash erases/programs.
 * Returns:
 *   PEX_EPENDING  compaction started; call pex_xip_compact_step() each tick
 *   0             already compact (nothing movable)
 *   PEX_E*        error (not mounted, busy, unreadable copy) */
int  pex_xip_compact_begin(void);

/* Advance an in-progress compaction by at most one flash operation
 * (<= 1 sector erase and <= 1 flash program call).
 * Returns:
 *   PEX_EPENDING  more steps remain
 *   >= 0          compaction finished; return value is files moved
 *   PEX_E*        error (compaction ended) */
int  pex_xip_compact_step(void);

/* Cancel an in-progress compaction if safe to drop (before an overlapping
 * move journal has been written). */
void pex_xip_compact_abort(void);

/* True while an incremental compaction is active. */
bool pex_xip_compact_busy(void);

/* True when the partition has >= need_bytes total free space, but its largest
 * contiguous free run is < need_bytes (so compaction can make room). */
bool pex_xip_needs_compact(uint32_t need_bytes);

#ifdef __cplusplus
}
#endif
#endif

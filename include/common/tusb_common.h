/* Wrapper over TinyUSB's common/tusb_common.h.
 *
 * On Cortex-M33, TinyUSB's TU_BREAKPOINT() checks CoreDebug->DHCSR.C_DEBUGEN
 * and is a no-op when no debugger is attached, so TU_ASSERT() cleanly returns
 * false on transient race conditions (e.g. hub_edpt_status_xfer busy).
 * On non-Espressif RISC-V (RP2350 Hazard3), upstream TinyUSB emits an
 * unconditional `ebreak` that traps with mcause=3 and resets the board.
 * Match ARM's non-halting runtime behavior on Hazard3 RISC-V.
 */
#ifndef _BTGW_TUSB_COMMON_WRAP_H_
#define _BTGW_TUSB_COMMON_WRAP_H_

#include_next "common/tusb_common.h"

#if defined(__riscv)
#undef TU_BREAKPOINT
#define TU_BREAKPOINT() do {} while (0)
#endif

#endif

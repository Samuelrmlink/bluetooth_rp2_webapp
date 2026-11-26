#ifndef BTGW_SCRATCH_LAYOUT_H
#define BTGW_SCRATCH_LAYOUT_H
/*
 * Core 1 is never started, so the 8 KiB of SCRATCH_X + SCRATCH_Y hold the
 * reset-surviving records and the stack paint. Offsets inside that window
 * are the same on both chips. The banks themselves are not:
 *   RP2350  0x20080000 .. 0x20082000
 *   RP2040  0x20040000 .. 0x20042000
 * PICO_RP2040 is a compiler define on an RP2040 build. On RP2350 it is
 * either 0 or unset, and both take the upper banks.
 */
#if PICO_RP2040
#define BTGW_SCRATCH_BASE 0x20040000u
#else
#define BTGW_SCRATCH_BASE 0x20080000u
#endif
#define BTGW_SCRATCH_END     (BTGW_SCRATCH_BASE + 0x2000u)
#define CRUMB_REC_ADDR       (BTGW_SCRATCH_BASE + 0x100u)
#define PEX_REC_ADDR         (BTGW_SCRATCH_BASE + 0x188u)
#define WATCH_PATH_ADDR      (BTGW_SCRATCH_BASE + 0x200u)
#define STACKMARK_PAINT_FROM (BTGW_SCRATCH_BASE + 0xE00u)
#endif

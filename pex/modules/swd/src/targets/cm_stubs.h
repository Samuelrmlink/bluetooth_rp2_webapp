#ifndef CM_STUBS_H
#define CM_STUBS_H

#include <stdint.h>

/* 2-instruction Cortex-M SRAM trampoline written at tramp_addr:
 *   blx r4   (0x47A0)
 *   bkpt #0  (0xBE00)
 *   nop      (0xBF00)
 *   b .      (0xE7FE)
 */
#define CM_TRAMP_W0 0xBE0047A0u
#define CM_TRAMP_W1 0xBF00E7FEu

/* Position-independent Thumb-1 (armv6m, Cortex-M0+/M33) IEEE 802.3 CRC-32 stub.
 * Prototype: uint32_t stub_crc32(uint32_t addr, uint32_t len, uint32_t *lut256, uint32_t init_crc);
 * Builds a 256-entry LUT (1024 bytes) at `lut256` and hashes 32-bit aligned words + tail bytes.
 * Compiled with: arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -ffreestanding -fno-builtin
 */
static const uint32_t k_cm_stub_crc32[38] = {
    0x2480b5f7u, 0x25000064u, 0x930146a4u, 0x2708002cu, 0x4b202601u, 0x42764026u,
    0x0864401eu, 0x40743f01u, 0xd1f52f00u, 0x350100aeu, 0x45655194u, 0x9b01d1eeu,
    0x43db2603u, 0x290325ffu, 0x25ffd805u, 0x42881841u, 0x43d8d11fu, 0x4230bdfeu,
    0xc810d1f7u, 0x40633904u, 0x402c001cu, 0x591400a4u, 0x405c0a1bu, 0x402b0023u,
    0x58d3009bu, 0x40630a24u, 0x402c001cu, 0x591400a4u, 0x405c0a1bu, 0x402b0023u,
    0x58d3009bu, 0x40630a24u, 0x7804e7d9u, 0x405c3001u, 0x00a4402cu, 0x0a1b5914u,
    0xe7d44063u, 0xedb88320u,
};

/* Position-independent Thumb-1 (armv6m / Cortex-M33) EFR32 Series 2 MSC flash burst writer.
 * Prototype: uint32_t stub_efr32_prog(uint32_t msc_base, uint32_t dst_addr, const uint32_t *src, uint32_t nwords);
 * Streams `nwords` from `src` into MSC_WDATA polling WDATAREADY, issues WRITEEND, waits !BUSY,
 * and returns final MSC_STATUS (nonzero bits 1..2 = LOCKED/INVADDR).
 * Compiled with: arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -ffreestanding -fno-builtin
 */
static const uint32_t k_cm_stub_efr32_prog[19] = {
    0x0006b5f0u, 0x25010004u, 0x6830361cu, 0xd1fc4228u, 0x00052706u, 0x4238403du,
    0x2018d10bu, 0x61614684u, 0x429d44a4u, 0x2304d106u, 0x3b036123u, 0x42186830u,
    0xbdf0d1fcu, 0x42386830u, 0x2108d1fbu, 0xd0f94208u, 0x00a84661u, 0x35015810u,
    0xe7ea6008u,
};

#endif

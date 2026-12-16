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

/* Position-independent Thumb-1 (armv6m / Cortex-M33) EFR32 Series 2 MSC multi-burst flash writer.
 * Prototype: uint32_t stub_efr32_prog(uint32_t msc_base, uint32_t dst_addr, const uint32_t *src, uint32_t nwords);
 * Automatically splits across 2048-byte MSC burst boundaries, streams words into MSC_WDATA
 * polling WDATAREADY, issues WRITEEND, waits !BUSY, and returns final MSC_STATUS
 * (nonzero bits 1..2 = LOCKED/INVADDR). Programs an entire 4 KiB buffer in one async call.
 * Compiled with: arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -ffreestanding -fno-builtin
 */
static const uint32_t k_cm_stub_efr32_prog[36] = {
    0x2410b5f0u, 0x000446a4u, 0x3414b085u, 0x94014484u, 0x3404301cu, 0x00049402u,
    0x2b002000u, 0xb005d101u, 0x2501bdf0u, 0x42286820u, 0x6820d1fbu, 0x42283505u,
    0x2580d1f5u, 0x0d400548u, 0x1a2d012du, 0x429d08adu, 0x001dd900u, 0x00ae9801u,
    0x19906001u, 0x90039200u, 0x9f009803u, 0xd10e4287u, 0x46672004u, 0x38036038u,
    0x42076827u, 0x2706d1fcu, 0x42386820u, 0x1989d1d7u, 0x1b5b1992u, 0x2706e7d1u,
    0x42386820u, 0x3702d1cfu, 0xd0f84238u, 0xcf019f00u, 0x9f029700u, 0xe7df6038u,
};

#endif

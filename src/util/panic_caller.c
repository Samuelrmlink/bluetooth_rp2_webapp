/* Who called panic, kept where a reboot or reverted trial can still read it.
 *
 * Earlier revisions assumed every panic came through __wrap_malloc with a
 * 2-word prologue (`push {r4, lr}`), storing [sp+4] in scratch[0] and live r4
 * in ring[0]. That broke whenever __wrap_malloc's prologue changed (e.g.
 * `push {r3, r4, r5, lr}` on RP2350) or when anything else called panic()
 * (lwIP LWIP_ASSERT, sdw_service stack guard, hw_claim_or_assert, ...).
 *
 * Instead, capture a prologue-independent snapshot directly from the caller's
 * registers and top of stack before branching to __real_panic:
 *   scratch[0] (last_crumb) = lr            (exact return address of panic() caller)
 *   ring[0]                 = lr            (same, preserved in crumb record)
 *   ring[1]                 = r0            (fmt string pointer in .rodata)
 *   ring[2]                 = r4            (requested size if from __wrap_malloc)
 *   ring[3]                 = [orig_sp + 4] (saved lr for 2-word prologue)
 *   ring[4]                 = [orig_sp + 12](saved lr for 4-word prologue, e.g. __wrap_malloc)
 *   n                       = 5
 *
 * All argument registers (r0..r3) and callee-saved registers are restored
 * untouched before tail-calling __real_panic.
 */
#include <stddef.h>
#include <stdint.h>
#include "util/crumb.h"

void __attribute__((noreturn)) __real_panic(const char *fmt, ...);

_Static_assert(offsetof(crumb_rec_t, n) == 4u, "crumb_rec_t.n offset drifted from panic_caller asm");
_Static_assert(offsetof(crumb_rec_t, ring) == 8u, "crumb_rec_t.ring offset drifted from panic_caller asm");
_Static_assert(CRUMB_RING >= 5u, "CRUMB_RING must hold at least 5 panic diagnostics words");

#if defined(__ARM_ARCH_6M__)
_Static_assert((uintptr_t)CRUMB_REC == 0x20040100u, "RP2040 crumb address drifted from this asm");
_Static_assert(WATCHDOG_BASE == 0x40058000u, "RP2040 watchdog base drifted from this asm");

void __attribute__((naked, noreturn)) __wrap_panic(const char *fmt, ...) {
    __asm volatile(
        ".syntax unified\n"
        ".thumb\n"
        "push  {r2, r3, r4}\n"            /* sp = orig_sp - 12; r4 stays live */
        "mov   r2,  lr\n"
        "ldr   r3,  .Lwdog\n"             /* WATCHDOG_BASE 0x40058000 */
        "str   r2,  [r3, #12]\n"          /* scratch[0] (last_crumb) = direct caller lr */
        "ldr   r3,  .Lcrumb\n"            /* CRUMB_REC 0x20040100 */
        "str   r2,  [r3, #8]\n"           /* ring[0] = direct caller lr */
        "str   r0,  [r3, #12]\n"          /* ring[1] = fmt pointer */
        "str   r4,  [r3, #16]\n"          /* ring[2] = live r4 */
        "ldr   r2,  [sp, #16]\n"
        "str   r2,  [r3, #20]\n"          /* ring[3] = [orig_sp + 4] */
        "ldr   r2,  [sp, #24]\n"
        "str   r2,  [r3, #24]\n"          /* ring[4] = [orig_sp + 12] */
        "movs  r2,  #5\n"
        "str   r2,  [r3, #4]\n"           /* n = 5 */
        "pop   {r2, r3, r4}\n"
        "push  {r2}\n"
        "ldr   r2,  .Lpanic_real\n"
        "mov   r12, r2\n"
        "pop   {r2}\n"
        "bx    r12\n"
        ".align 2\n"
        ".Lwdog:\n"
        ".word 0x40058000\n"
        ".Lcrumb:\n"
        ".word 0x20040100\n"
        ".Lpanic_real:\n"
        ".word __real_panic\n"
        ".syntax divided\n");
}
#elif defined(__riscv)
_Static_assert((uintptr_t)CRUMB_REC == 0x20080100u, "RP2350 crumb address drifted from this asm");
_Static_assert(WATCHDOG_BASE == 0x400d8000u, "RP2350 watchdog base drifted from this asm");

void __attribute__((naked, noreturn)) __wrap_panic(const char *fmt, ...) {
    __asm volatile(
        "li    t0, 0x400d8000\n"          /* WATCHDOG_BASE */
        "sw    ra, 12(t0)\n"              /* scratch[0] (last_crumb) = direct caller ra */
        "li    t0, 0x20080100\n"          /* CRUMB_REC */
        "sw    ra, 8(t0)\n"               /* ring[0] = direct caller ra */
        "sw    a0, 12(t0)\n"              /* ring[1] = fmt pointer */
        "sw    s0, 16(t0)\n"              /* ring[2] = frame pointer / s0 */
        "lw    t1, 0(sp)\n"
        "sw    t1, 20(t0)\n"              /* ring[3] = [sp + 0] */
        "lw    t1, 4(sp)\n"
        "sw    t1, 24(t0)\n"              /* ring[4] = [sp + 4] */
        "li    t1, 5\n"
        "sw    t1, 4(t0)\n"               /* n = 5 */
        "tail  __real_panic\n");
}
#else
_Static_assert((uintptr_t)CRUMB_REC == 0x20080100u, "RP2350 crumb address drifted from this asm");
_Static_assert(WATCHDOG_BASE == 0x400d8000u, "RP2350 watchdog base drifted from this asm");

void __attribute__((naked, noreturn)) __wrap_panic(const char *fmt, ...) {
    __asm volatile(
        "stmdb sp!, {r2, r3, r12}\n"      /* sp = orig_sp - 12 */
        "mov   r2,  lr\n"
        "movw  r12, #0x8000\n"
        "movt  r12, #0x400d\n"            /* WATCHDOG_BASE 0x400d8000 */
        "str   r2,  [r12, #12]\n"         /* scratch[0] (last_crumb) = direct caller lr */
        "movw  r12, #0x0100\n"
        "movt  r12, #0x2008\n"            /* CRUMB_REC 0x20080100 */
        "str   r2,  [r12, #8]\n"          /* ring[0] = direct caller lr */
        "str   r0,  [r12, #12]\n"         /* ring[1] = fmt pointer */
        "str   r4,  [r12, #16]\n"         /* ring[2] = live r4 */
        "ldr   r3,  [sp, #16]\n"
        "str   r3,  [r12, #20]\n"         /* ring[3] = [orig_sp + 4] */
        "ldr   r3,  [sp, #24]\n"
        "str   r3,  [r12, #24]\n"         /* ring[4] = [orig_sp + 12] */
        "movs  r2,  #5\n"
        "str   r2,  [r12, #4]\n"          /* n = 5 */
        "ldmia sp!, {r2, r3, r12}\n"
        "b.w   __real_panic\n");
}
#endif

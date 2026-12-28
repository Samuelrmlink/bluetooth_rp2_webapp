/* See crumb.h. */
#include "util/crumb.h"

#include <stdio.h>
#include <string.h>
#include "hardware/watchdog.h"
#include "pico/platform.h"

uint32_t crumb_last, crumb_last_fault_pc;
/* Weak: src/pex/pex_gw.c attributes a fault to a PEX module (pex/ is optional). */
void crumb_fault_hook(const uint32_t *frame) __attribute__((weak));
static crumb_rec_t prev;          /* the previous boot's record, if any */
static int have_prev;

bool crumb_prev_valid(void)     { return have_prev != 0; }
bool crumb_prev_was_fault(void) { return have_prev != 0 && prev.fault != 0; }

void crumb_boot(void) {
    crumb_last = watchdog_hw->scratch[0];
    crumb_last_fault_pc = watchdog_hw->scratch[1];
    watchdog_hw->scratch[0] = 0;
    watchdog_hw->scratch[1] = 0;
    volatile crumb_rec_t *r = CRUMB_REC;
    if (r->magic == CRUMB_MAGIC) {
        memcpy(&prev, (const void *)r, sizeof prev);
        have_prev = 1;
    }
    memset((void *)r, 0, sizeof *r);
    r->magic = CRUMB_MAGIC;
}

size_t crumb_report_json(char *dst, size_t cap) {
    if (!have_prev) {
        return (size_t)snprintf(dst, cap, "{\"present\":false,\"last_crumb\":%lu,\"last_fault_pc\":%lu}",
                                (unsigned long)crumb_last, (unsigned long)crumb_last_fault_pc);
    }
    size_t n = (size_t)snprintf(dst, cap,
        "{\"present\":true,\"last_crumb\":%lu,\"fault\":%lu,\"pc\":%lu,\"lr\":%lu,\"sp\":%lu,"
        "\"xpsr\":%lu,\"exc_lr\":%lu,\"r0\":%lu,\"r1\":%lu,\"r2\":%lu,\"r3\":%lu,\"r12\":%lu,"
        "\"cfsr\":%lu,\"hfsr\":%lu,\"mmfar\":%lu,\"bfar\":%lu,\"n\":%lu,\"ring\":[",
        (unsigned long)crumb_last, (unsigned long)prev.fault, (unsigned long)prev.pc,
        (unsigned long)prev.lr, (unsigned long)prev.sp, (unsigned long)prev.xpsr,
        (unsigned long)prev.exc_lr, (unsigned long)prev.r0, (unsigned long)prev.r1,
        (unsigned long)prev.r2, (unsigned long)prev.r3, (unsigned long)prev.r12,
        (unsigned long)prev.cfsr, (unsigned long)prev.hfsr, (unsigned long)prev.mmfar,
        (unsigned long)prev.bfar, (unsigned long)prev.n);
    uint32_t k = prev.n > CRUMB_RING ? prev.n - CRUMB_RING : 0;
    for (uint32_t i = k; i < prev.n && n + 16 < cap; i++) {
        n += (size_t)snprintf(dst + n, cap - n, "%s%lu", i == k ? "" : ",",
                              (unsigned long)prev.ring[i % CRUMB_RING]);
    }
    return n + (size_t)snprintf(dst + n, cap - n, "]}");
}

#if defined(__riscv)
/* RISC-V machine exception: keep in SRAM (.time_critical) so faults taken
 * while QMI XIP is disabled still record mcause/mepc/mtval cleanly. */
void __attribute__((noinline, section(".time_critical.crumb_riscv_exception_c")))
crumb_riscv_exception_c(uint32_t mcause, uint32_t mepc, uint32_t mtval, uint32_t ra, uint32_t sp) {
    volatile crumb_rec_t *r = CRUMB_REC;
    r->r0 = 0; r->r1 = 0; r->r2 = 0; r->r3 = 0; r->r12 = 0;
    r->lr = ra;
    r->pc = mepc;
    r->xpsr = 0;
    r->sp = sp;
    r->exc_lr = 0;
    r->cfsr = mcause;
    r->hfsr = 0;
    r->mmfar = 0;
    r->bfar = mtval;
    r->fault = 1;
    watchdog_hw->scratch[1] = mepc | 1u;
    if (crumb_fault_hook && get_core_num() == 0 && ((uintptr_t)mepc >= SRAM_BASE || (uintptr_t)mepc >= 0x10000000u)) {
        /* Only call flash-resident hook if XIP is active (mepc != flash fetch fault) */
        if (mcause != 1u) {
            uint32_t synth_frame[8] = { 0, 0, 0, 0, 0, ra, mepc, 0 };
            crumb_fault_hook(synth_frame);
        }
    }
    watchdog_enable(200, true);
    for (;;) { __asm volatile("nop"); }
}

__attribute__((naked, section(".time_critical.isr_riscv_machine_exception")))
void isr_riscv_machine_exception(void) {
    __asm volatile(
        "csrr a0, mcause\n"
        "csrr a1, mepc\n"
        "csrr a2, mtval\n"
        "mv   a3, ra\n"
        "mv   a4, sp\n"
        "la   t0, crumb_riscv_exception_c\n"
        "jr   t0\n");
}
#else
/* HardFault: record the stacked frame and the fault status, then spin until
 * the watchdog resets us (nothing feeds it from here). */
void crumb_hardfault_c(uint32_t *frame, uint32_t exc_lr) {
    volatile crumb_rec_t *r = CRUMB_REC;
    r->r0 = frame[0]; r->r1 = frame[1]; r->r2 = frame[2]; r->r3 = frame[3];
    r->r12 = frame[4]; r->lr = frame[5]; r->pc = frame[6]; r->xpsr = frame[7];
    r->sp = (uint32_t)frame;
    r->exc_lr = exc_lr;
    r->cfsr = *(volatile uint32_t *)0xE000ED28u;
    r->hfsr = *(volatile uint32_t *)0xE000ED2Cu;
    r->mmfar = *(volatile uint32_t *)0xE000ED34u;
    r->bfar = *(volatile uint32_t *)0xE000ED38u;
    r->fault = 1;
    watchdog_hw->scratch[1] = frame[6] | 1u;
    if (crumb_fault_hook) { crumb_fault_hook(frame); }   /* PEX: which module, persisted */
    /* Guarantee a watchdog reset even if something disabled the watchdog
     * earlier in the boot (e.g., bootrom explicit_buy). Keep pause_on_debug
     * true so an actively halted SWD session can still inspect state, while
     * any running board recovers automatically within 200 ms. */
    watchdog_enable(200, true);
    for (;;) { __asm volatile("nop"); }
}

__attribute__((naked)) void isr_hardfault(void) {
#if defined(__ARM_ARCH_6M__)
    /* Thumb-1 has no IT block and no tst-immediate. Bit 2 of EXC_RETURN
     * still selects PSP (1) or MSP (0), same as on M33. */
    __asm volatile(
        "movs r0, #4\n"
        "mov  r1, lr\n"
        "tst  r1, r0\n"
        "beq  .Lhf_msp\n"
        "mrs  r0, psp\n"
        "b    .Lhf_go\n"
        ".Lhf_msp:\n"
        "mrs  r0, msp\n"
        ".Lhf_go:\n"
        "b    crumb_hardfault_c\n");
#else
    __asm volatile(
        "mov r1, lr\n"
        "tst lr, #4\n"
        "ite eq\n"
        "mrseq r0, msp\n"
        "mrsne r0, psp\n"
        "b crumb_hardfault_c\n");
#endif
}
#endif

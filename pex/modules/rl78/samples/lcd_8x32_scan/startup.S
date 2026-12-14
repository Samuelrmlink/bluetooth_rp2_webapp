/*
 * Minimal bare-metal startup, vector table, Option Bytes, and Security ID
 * for Renesas RL78/L13 (R5F10WMG, S2 core) compiled with LLVM for RL78.
 */
    .section .vec, "a", @progbits
    .align 2
    .global _vectors
_vectors:
    .short _start           /* 0x0000: Reset vector */
    /* Fill remaining interrupt vectors (0x0002..0x007E -> 63 entries) */
    .rept 63
    .short _unhandled_isr
    .endr

/*
 * User Option Bytes (0x000C0..0x000C2) & On-Chip Debug Option Byte (0x000C3):
 *   0x000C0 = 0xEF : WDT stopped after reset (WDTON = 0)
 *   0x000C1 = 0xFF : LVD disabled (works across full 1.8V..5.5V VDD range)
 *   0x000C2 = 0xAA : LS main mode (1.8V..5.5V), fIH = 8 MHz HOCO
 *                    (CMODE=10b, bit5=1, FRQSEL4=0, FRQSEL3..0=1010b)
 *   0x000C3 = 0x85 : OCD enabled, erase flash on auth fail (safe for TOOL0)
 */
    .section .optbytes, "a", @progbits
    .byte 0xEF
    .byte 0xFF
    .byte 0xAA
    .byte 0x85

/*
 * Security ID (0x000C4..0x000CD): 10 bytes of 0xFF (unlocked).
 */
    .section .secid, "a", @progbits
    .fill 10, 1, 0xFF

    .section .text.startup, "ax", @progbits
    .global _start
    .type _start, @function
_start:
    di
    /* Initialize stack pointer to top of usable RAM (below register banks 0xFFEE0) */
    movw    sp, #_estack

    /* Zero .bss */
    movw    hl, #__bss_start
    movw    de, #__bss_end
    clrb    a
.Lbss_loop:
    movw    ax, hl
    cmpw    ax, de
    bz      $.Lbss_done
    mov     [hl], a
    incw    hl
    br      $.Lbss_loop
.Lbss_done:

    /* Copy .data from ROM (near mirror or low ROM via ES=0) to RAM */
    movw    hl, #__data_start
    movw    de, #__data_end
    movw    bc, #__data_load
    mov     es, #0
.Ldata_loop:
    movw    ax, hl
    cmpw    ax, de
    bz      $.Ldata_done
    mov     a, es:[bc]
    mov     [hl], a
    incw    hl
    incw    bc
    br      $.Ldata_loop
.Ldata_done:

    /* Jump to C entry point (RL78 ABI prefixes C symbols with '_') */
    call    !!_main

.Lhalt:
    halt
    br      $.Lhalt
    .size _start, . - _start

    .global _unhandled_isr
    .type _unhandled_isr, @function
_unhandled_isr:
    reti
    .size _unhandled_isr, . - _unhandled_isr

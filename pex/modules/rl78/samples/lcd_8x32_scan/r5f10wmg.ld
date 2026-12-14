/*
 * Linker script for Renesas RL78/L13 R5F10WMG (128 KiB Code Flash, 8 KiB RAM)
 * using LLVM for Renesas RL78 (ld.lld).
 *
 * Memory Map (R5F10WMG):
 *   0x00000..0x0007F : Vector table
 *   0x000C0..0x000C3 : Option Bytes
 *   0x000C4..0x000CD : Security ID (10 bytes)
 *   0x000D8..0x1FFFF : Code Flash (128 KiB)
 *   0xFDF00..0xFFEFF : Internal RAM (8 KiB) -> near 0xDF00..0xFEFF
 *                      (0xFFEE0..0xFFEFF reserved for CPU register banks 0..3)
 */
ENTRY(_start)

MEMORY
{
    VEC   (rx)  : ORIGIN = 0x00000, LENGTH = 0x00080
    OPT   (r)   : ORIGIN = 0x000C0, LENGTH = 0x00004
    SECID (r)   : ORIGIN = 0x000C4, LENGTH = 0x0000A
    ROM   (rx)  : ORIGIN = 0x000D8, LENGTH = 0x0FF28  /* Near 64 KiB code window */
    RAM   (rwx) : ORIGIN = 0xFDF00, LENGTH = 0x01F00  /* 0xFDF00..0xFFDFF */
}

_estack = 0xFFE00;

SECTIONS
{
    .vec 0x00000 :
    {
        KEEP(*(.vec))
    } > VEC

    .optbytes 0x000C0 :
    {
        KEEP(*(.optbytes))
    } > OPT

    .secid 0x000C4 :
    {
        KEEP(*(.secid))
    } > SECID

    .text 0x000D8 :
    {
        KEEP(*(.text.startup))
        *(.text .text.*)
        . = ALIGN(2);
    } > ROM

    __data_load = LOADADDR(.data);

    /*
     * Place .rodata in RAM (copied from ROM at startup) so 16-bit near pointers
     * (__RL78_SMALL__, 0xF0000..0xFFFFF) always read valid data without requiring
     * the 0x02000 mirror window.
     */
    .data :
    {
        __data_start = .;
        *(.rodata .rodata.*)
        *(.data .data.*)
        . = ALIGN(2);
        __data_end = .;
    } > RAM AT > ROM

    .bss (NOLOAD) :
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(2);
        __bss_end = .;
    } > RAM

    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
    }
}

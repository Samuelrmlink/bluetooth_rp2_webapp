/* PEX linker script: target c6 (ESP32-C6), code model reloc.
 * The C6 core is the same rv32imac as the C5, so the layout is the c5 one.
 * pex.cmake links with -L pex/sdk/ld, which is where INCLUDE looks.
 */
INCLUDE pex_c5_reloc.ld

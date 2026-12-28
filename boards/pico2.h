#ifndef _BTGW_BOARD_PICO2_H
#define _BTGW_BOARD_PICO2_H

// Raspberry Pi Pico 2 (non-W): RP2350A, 4 MB flash, onboard LED on GP25, no CYW43439.
// rp2350-arm-s is set explicitly so the build does not follow a RISC-V default.

#define BTGW_PICO2

pico_board_cmake_set_default(PICO_PLATFORM, rp2350-arm-s)
pico_board_cmake_set_default(PICO_FLASH_SIZE_BYTES, (4 * 1024 * 1024))

#include "boards/pico2.h"

#endif

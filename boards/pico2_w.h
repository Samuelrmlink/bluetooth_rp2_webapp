#ifndef _BTGW_BOARD_PICO2_W_H
#define _BTGW_BOARD_PICO2_W_H

// Raspberry Pi Pico 2 W: RP2350A, CYW43439, 4 MB flash. The stock module pins
// come from the SDK header included below. This file is found first, so the
// SDK header's pico_board_cmake_set lines are not parsed and are repeated here.
// rp2350-arm-s is set explicitly so the build does not follow a RISC-V default.

#define BTGW_PICO2_W

pico_board_cmake_set_default(PICO_PLATFORM, rp2350-arm-s)
pico_board_cmake_set(PICO_CYW43_SUPPORTED, 1)
pico_board_cmake_set_default(PICO_FLASH_SIZE_BYTES, (4 * 1024 * 1024))

#include "boards/pico2_w.h"

#endif

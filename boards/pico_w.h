#ifndef _BTGW_BOARD_PICO_W_H
#define _BTGW_BOARD_PICO_W_H

// Raspberry Pi Pico W: RP2040, CYW43439, 2 MB flash. The stock module pins
// come from the SDK header included below. This file is found first, so the
// SDK header's pico_board_cmake_set lines are not parsed and are repeated here.

#define BTGW_PICO_W

pico_board_cmake_set(PICO_PLATFORM, rp2040)
pico_board_cmake_set(PICO_CYW43_SUPPORTED, 1)
pico_board_cmake_set_default(PICO_FLASH_SIZE_BYTES, (2 * 1024 * 1024))

#include "boards/pico_w.h"

#endif

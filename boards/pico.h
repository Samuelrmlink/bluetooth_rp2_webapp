#ifndef _BTGW_BOARD_PICO_H
#define _BTGW_BOARD_PICO_H

// Raspberry Pi Pico (non-W): RP2040, 2 MB flash, onboard LED on GP25, no CYW43439.

#define BTGW_PICO

pico_board_cmake_set(PICO_PLATFORM, rp2040)
pico_board_cmake_set_default(PICO_FLASH_SIZE_BYTES, (2 * 1024 * 1024))

#include "boards/pico.h"

#endif

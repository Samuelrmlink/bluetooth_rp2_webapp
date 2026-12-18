#ifndef RL78_PEX_H
#define RL78_PEX_H

#include <stdint.h>

/* Exported C ABI for sibling PEX modules (e.g. mcu_commander) */
int rl78_exp_connect(uint8_t tool0_pin, int8_t reset_pin, uint32_t baud, uint16_t vdd_mv);
int rl78_exp_disconnect(void);
int rl78_exp_erase_block(uint32_t addr);
int rl78_exp_program(uint32_t addr, const uint8_t *data, uint32_t len);
int rl78_exp_verify(uint32_t addr, const uint8_t *data, uint32_t len);
int rl78_exp_checksum(uint32_t start_addr, uint32_t end_addr, uint16_t *out_cs);
int rl78_exp_reset_run(void);

#endif

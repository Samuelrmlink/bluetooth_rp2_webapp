#ifndef BTGW_BOARD_INIT_H
#define BTGW_BOARD_INIT_H
/* Board pins that must be set before the radio starts. Empty unless a
 * boards/<board>/sdkconfig.defaults turns a BTGW_BOARD_* symbol on. */
void board_init(void);
#endif

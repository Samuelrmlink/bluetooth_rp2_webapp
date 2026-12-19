/* smp.c walks the stat table; fs_mgmt_esp.c now implements smp_fs_cmds. */
#include "ota/smp.h"

const smp_cmd_t smp_stat_cmds[] = { { 0, 0, false, NULL } };

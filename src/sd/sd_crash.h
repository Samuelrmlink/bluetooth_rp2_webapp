#ifndef BTGW_SD_CRASH_H
#define BTGW_SD_CRASH_H

/* Storage-worker side of crashlog (src/util/crashlog.h). Runs exclusively
 * inside sd_core_worker_body() in src/sd/sd_core.c. */
#include <stdbool.h>

bool sd_crash_slice(void);

#endif /* BTGW_SD_CRASH_H */

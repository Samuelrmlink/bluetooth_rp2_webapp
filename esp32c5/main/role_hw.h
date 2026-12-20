#ifndef C5_ROLE_HW_H
#define C5_ROLE_HW_H

#include <stddef.h>
#include <stdint.h>

#include "sdkconfig.h"

/* Poll console for the BLE role image. HTTP only queues lines and reads
 * the log; the poll task is what calls the PEX bt group. */
#if CONFIG_BTGW_ROLE_HW
void role_hw_poll(void);
void role_hw_note(const char *line);
void role_hw_submit(const char *line);
void role_hw_console(uint32_t from, char *dst, size_t cap);
void role_hw_restart(void);
#else
static inline void role_hw_poll(void) {}
static inline void role_hw_note(const char *line) { (void)line; }
static inline void role_hw_submit(const char *line) { (void)line; }
static inline void role_hw_console(uint32_t from, char *dst, size_t cap) {
    (void)from;
    if (dst && cap) dst[0] = 0;
}
static inline void role_hw_restart(void) {}
#endif

#endif

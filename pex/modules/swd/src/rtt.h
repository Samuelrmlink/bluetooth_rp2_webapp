#ifndef SWD_RTT_H
#define SWD_RTT_H

#include <stdint.h>
#include "adiv5.h"

#define SWD_RTT_MAX_SUBS     4
#define SWD_RTT_PULL_CAP     512u

void swd_rtt_init(adiv5_ctx_t *dap);
void swd_rtt_deinit(void);

int swd_rtt_start(uint32_t cb_addr, int has_addr, uint32_t ch_mask, uint32_t poll_ms, int ws_emit,
                  uint32_t scan_start, uint32_t scan_len);
void swd_rtt_stop(void);
uint32_t swd_rtt_last_cb_addr(void);

int swd_rtt_write_ch(uint32_t ch, const uint8_t *data, uint32_t len);
int swd_rtt_read_pull(uint32_t ch, uint8_t *out, uint32_t cap);

int swd_rtt_sub_add(const char *mod_name, uint32_t fn_addr, void *arg, uint32_t ch_mask);
int swd_rtt_sub_del(int id);

int swd_rtt_status_json(char *dst, size_t cap);

#endif

#ifndef SWD_RTT_LOG_H
#define SWD_RTT_LOG_H

#include <stddef.h>
#include <stdint.h>

enum {
    RTT_LOG_STOPPED   = 0,
    RTT_LOG_RECORDING = 1,
    RTT_LOG_PAUSED    = 2,
};

void swd_rtt_log_init(void);
void swd_rtt_log_deinit(void);

int  swd_rtt_log_start(const char *vol_req, const char *dir_req, const char *name_req,
                       uint32_t ch_mask, uint32_t quota_kb, char *err_out, size_t err_cap);
int  swd_rtt_log_pause(void);
int  swd_rtt_log_resume(void);
void swd_rtt_log_stop(void);
int  swd_rtt_log_delete(const char *path, char *err_out, size_t err_cap);

void swd_rtt_log_feed(uint32_t ch, const uint8_t *data, uint32_t len);
void swd_rtt_log_pump(void);

int  swd_rtt_log_status_json(char *dst, size_t cap);
void swd_rtt_log_write_fields(pex_jw_t *w);

#endif /* SWD_RTT_LOG_H */

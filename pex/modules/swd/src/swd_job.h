#ifndef SWD_JOB_H
#define SWD_JOB_H

#include <stddef.h>
#include <stdint.h>
#include "adiv5.h"
#include "swd_target.h"

void swd_job_init(adiv5_ctx_t *dap, const swd_target_ops_t *target, swd_target_info_t *tinfo);
void swd_job_deinit(void);

/* Enqueue a transaction from swd.job params_json.
 * Returns PEX_OK (accepted, reply written) or negative PEX_E* (error in reply). */
int swd_job_submit(const char *params_json, char *reply, size_t cap);

/* Abort one job by ref token (NULL = abort all active + queued jobs). */
int swd_job_abort(const char *ref_raw);

int swd_job_inflight(void);
int swd_job_max_inflight(void);
int swd_job_status_json(char *dst, size_t cap);

/* Quadruple-buffered raw binary HTTP stream endpoint (POST /api/pex/stream/swd.write) */
int  swd_stream_register(void);
void swd_stream_unregister(void);
int  swd_stream_available(void);

#endif

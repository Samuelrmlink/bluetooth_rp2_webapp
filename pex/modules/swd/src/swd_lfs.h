#ifndef SWD_LFS_H
#define SWD_LFS_H

#include <stddef.h>
#include "adiv5.h"
#include "swd_target.h"

void swd_lfs_init(adiv5_ctx_t *dap, const swd_target_ops_t *tgt, const swd_target_info_t *tinfo);
void swd_lfs_unmount(void);
int  swd_lfs_is_mounted(void);
int  swd_lfs_op(const char *params, char *reply, size_t cap);

/* Internal cooperative helpers used by swd_job manifest execution */
int  swd_lfs_job_mount_begin(uint32_t off, uint32_t blk_sz, uint32_t blocks, uint32_t nmax);
int  swd_lfs_job_mount_step(void);
int  swd_lfs_job_poll(void);
int  swd_lfs_job_format(uint32_t off, uint32_t blk_sz, uint32_t blocks, uint32_t nmax);
int  swd_lfs_job_mkdir(const char *path);
int  swd_lfs_job_rm(const char *path);
int  swd_lfs_job_write_chunk(const char *path, uint32_t off, const uint8_t *data,
                             uint32_t len, int fin, uint32_t *size_out);

#endif

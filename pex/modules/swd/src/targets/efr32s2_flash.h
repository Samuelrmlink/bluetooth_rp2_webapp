#ifndef EFR32S2_FLASH_H
#define EFR32S2_FLASH_H

#include "swd_target.h"

typedef struct {
    const char *family;
    uint32_t flash_base;
    uint32_t ram_base;
    uint32_t default_flash_size;
    uint32_t default_ram_size;
    uint32_t sector_size;
    uint8_t  has_cmu_clken1;
} efr32s2_cfg_t;

int efr32s2_probe(adiv5_ctx_t *dap, swd_target_info_t *info, const efr32s2_cfg_t *cfg);
int efr32s2_chip_erase(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg);
int efr32s2_flash_prep(adiv5_ctx_t *dap, const swd_target_info_t *info, const efr32s2_cfg_t *cfg);
int efr32s2_erase_sector(adiv5_ctx_t *dap, const swd_target_info_t *info,
                         const efr32s2_cfg_t *cfg, uint32_t addr);
int efr32s2_write_page(adiv5_ctx_t *dap, const swd_target_info_t *info,
                       const efr32s2_cfg_t *cfg, uint32_t addr,
                       const uint8_t *data, uint32_t len);
int efr32s2_write_async_stage(adiv5_ctx_t *dap, const swd_target_info_t *info,
                              const efr32s2_cfg_t *cfg, uint32_t addr,
                              const uint8_t *data, uint32_t len);
int efr32s2_write_async_poll(adiv5_ctx_t *dap);
int efr32s2_write_async_kick(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg);
int efr32s2_flash_finish(adiv5_ctx_t *dap, const swd_target_info_t *info);
int efr32s2_hw_crc32_seed(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg,
                          uint32_t addr, uint32_t len, uint32_t seed, uint32_t *crc_out);
int efr32s2_hw_crc32_start(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg,
                           uint32_t addr, uint32_t len, uint32_t seed);
int efr32s2_fill_lfs_stub(adiv5_ctx_t *dap, const swd_target_info_t *info, const efr32s2_cfg_t *cfg,
                          cm_lfs_mbox_t *mb, uint32_t *stack_out);
int efr32s2_reset(adiv5_ctx_t *dap, int halt_after, int use_nreset);

#endif

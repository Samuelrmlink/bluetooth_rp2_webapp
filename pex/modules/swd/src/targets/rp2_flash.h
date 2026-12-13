#ifndef RP2_FLASH_H
#define RP2_FLASH_H

#include "swd_target.h"

typedef struct {
    const char *family;
    uint32_t chip_part;
    uint32_t default_flash_size;
    uint32_t ram_size;
    uint32_t stack_top;
    uint32_t psm_wdsel_addr;
    uint32_t psm_wdsel_val;
    uint32_t wd_ctrl_addr;
    uint32_t wd_scr4_addr;
    uint8_t  is_rp2350;
} rp2_chip_cfg_t;

int rp2_probe(adiv5_ctx_t *dap, swd_target_info_t *info, const rp2_chip_cfg_t *cfg);
int rp2_flash_prep(adiv5_ctx_t *dap, const swd_target_info_t *info, const rp2_chip_cfg_t *cfg);
int rp2_erase_sector(adiv5_ctx_t *dap, const swd_target_info_t *info, const rp2_chip_cfg_t *cfg, uint32_t addr);
int rp2_erase_block(adiv5_ctx_t *dap, const swd_target_info_t *info, const rp2_chip_cfg_t *cfg,
                    uint32_t addr, uint32_t max_bytes, uint32_t *erased_out);
int rp2_write_page(adiv5_ctx_t *dap, const swd_target_info_t *info, const rp2_chip_cfg_t *cfg,
                   uint32_t addr, const uint8_t *data, uint32_t len);
int rp2_flash_finish(adiv5_ctx_t *dap, const swd_target_info_t *info);
int rp2_hw_crc32_seed(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg,
                      uint32_t addr, uint32_t len, uint32_t seed, uint32_t *crc_out);
int rp2_hw_crc32_start(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg,
                       uint32_t addr, uint32_t len, uint32_t seed);
int rp2_fill_lfs_stub(adiv5_ctx_t *dap, const swd_target_info_t *info, const rp2_chip_cfg_t *cfg,
                      cm_lfs_mbox_t *mb, uint32_t *stack_out);
int rp2_chip_erase(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg);
int rp2_reset(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg, int halt_after, int use_nreset);

#endif

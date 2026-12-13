#include "rp2_flash.h"
#include <stddef.h>

static const rp2_chip_cfg_t s_cfg = {
    .family             = "rp2040",
    .chip_part          = 0x0002u,
    .default_flash_size = 2048u * 1024u,
    .ram_size           = 264u * 1024u,
    .stack_top          = 0x20042000u,
    .psm_wdsel_addr     = 0x40010008u,
    .psm_wdsel_val      = 0x0001FFFCu,
    .wd_ctrl_addr       = 0x40058000u,
    .wd_scr4_addr       = 0x4005801Cu,
    .is_rp2350          = 0u,
};

static int rp2040_probe(adiv5_ctx_t *dap, swd_target_info_t *info) {
    return rp2_probe(dap, info, &s_cfg);
}

static int rp2040_chip_erase(adiv5_ctx_t *dap) {
    return rp2_chip_erase(dap, &s_cfg);
}

static int rp2040_flash_prep(adiv5_ctx_t *dap, const swd_target_info_t *info) {
    return rp2_flash_prep(dap, info, &s_cfg);
}

static int rp2040_erase_sector(adiv5_ctx_t *dap, const swd_target_info_t *info, uint32_t addr) {
    return rp2_erase_sector(dap, info, &s_cfg, addr);
}

static int rp2040_erase_block(adiv5_ctx_t *dap, const swd_target_info_t *info,
                              uint32_t addr, uint32_t max_bytes, uint32_t *erased_out) {
    return rp2_erase_block(dap, info, &s_cfg, addr, max_bytes, erased_out);
}

static int rp2040_write_page(adiv5_ctx_t *dap, const swd_target_info_t *info,
                             uint32_t addr, const uint8_t *data, uint32_t len) {
    return rp2_write_page(dap, info, &s_cfg, addr, data, len);
}

static int rp2040_reset(adiv5_ctx_t *dap, int halt_after, int use_nreset) {
    return rp2_reset(dap, &s_cfg, halt_after, use_nreset);
}

static const swd_target_ops_t s_rp2040 = {
    .name         = "rp2040",
    .targetsel    = 0x01002927u,
    .ap_base      = 0u,
    .dormant      = 1u,
    .probe        = rp2040_probe,
    .chip_erase   = rp2040_chip_erase,
    .flash_prep   = rp2040_flash_prep,
    .erase_sector = rp2040_erase_sector,
    .erase_block  = rp2040_erase_block,
    .write_page   = rp2040_write_page,
    .flash_finish = rp2_flash_finish,
    .hw_crc32     = NULL,
    .reset        = rp2040_reset,
};

const swd_target_ops_t *swd_target_get(void) {
    return &s_rp2040;
}

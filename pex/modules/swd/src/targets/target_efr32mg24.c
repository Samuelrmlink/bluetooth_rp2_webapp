#include "pex.h"
#include "efr32s2_flash.h"
#include <stddef.h>

static PEX_PTR_TABLE efr32s2_cfg_t s_cfg = {
    .family             = "efr32mg24",
    .flash_base         = 0x08000000u,
    .ram_base           = 0x20000000u,
    .default_flash_size = 1536u * 1024u,
    .default_ram_size   = 256u * 1024u,
    .sector_size        = 8192u,
    .has_cmu_clken1     = 1u,
};

static int efr32mg24_probe(adiv5_ctx_t *dap, swd_target_info_t *info) {
    return efr32s2_probe(dap, info, &s_cfg);
}

static int efr32mg24_chip_erase(adiv5_ctx_t *dap) {
    return efr32s2_chip_erase(dap, &s_cfg);
}

static int efr32mg24_flash_prep(adiv5_ctx_t *dap, const swd_target_info_t *info) {
    return efr32s2_flash_prep(dap, info, &s_cfg);
}

static int efr32mg24_erase_sector(adiv5_ctx_t *dap, const swd_target_info_t *info, uint32_t addr) {
    return efr32s2_erase_sector(dap, info, &s_cfg, addr);
}

static int efr32mg24_write_page(adiv5_ctx_t *dap, const swd_target_info_t *info,
                                uint32_t addr, const uint8_t *data, uint32_t len) {
    return efr32s2_write_page(dap, info, &s_cfg, addr, data, len);
}

static int efr32mg24_write_async_stage(adiv5_ctx_t *dap, const swd_target_info_t *info,
                                       uint32_t addr, const uint8_t *data, uint32_t len) {
    return efr32s2_write_async_stage(dap, info, &s_cfg, addr, data, len);
}

static int efr32mg24_write_async_kick(adiv5_ctx_t *dap) {
    return efr32s2_write_async_kick(dap, &s_cfg);
}

static int efr32mg24_hw_crc32_seed(adiv5_ctx_t *dap, uint32_t addr, uint32_t len, uint32_t seed, uint32_t *crc_out) {
    return efr32s2_hw_crc32_seed(dap, &s_cfg, addr, len, seed, crc_out);
}

static int efr32mg24_hw_crc32_start(adiv5_ctx_t *dap, uint32_t addr, uint32_t len, uint32_t seed) {
    return efr32s2_hw_crc32_start(dap, &s_cfg, addr, len, seed);
}

static int efr32mg24_fill_lfs_stub(adiv5_ctx_t *dap, const swd_target_info_t *info,
                                   cm_lfs_mbox_t *mb, uint32_t *stack_out) {
    return efr32s2_fill_lfs_stub(dap, info, &s_cfg, mb, stack_out);
}

static PEX_PTR_TABLE swd_target_ops_t s_efr32mg24 = {
    .name           = "efr32mg24",
    .targetsel      = 0u,
    .ap_base        = 0u,
    .dormant        = 0u,
    .probe          = efr32mg24_probe,
    .chip_erase     = efr32mg24_chip_erase,
    .flash_prep     = efr32mg24_flash_prep,
    .erase_sector   = efr32mg24_erase_sector,
    .write_page        = efr32mg24_write_page,
    .write_async_stage = efr32mg24_write_async_stage,
    .write_async_poll  = efr32s2_write_async_poll,
    .write_async_kick  = efr32mg24_write_async_kick,
    .flash_finish      = efr32s2_flash_finish,
    .hw_crc32       = NULL,
    .hw_crc32_seed  = efr32mg24_hw_crc32_seed,
    .hw_crc32_start = efr32mg24_hw_crc32_start,
    .fill_lfs_stub  = efr32mg24_fill_lfs_stub,
    .reset          = efr32s2_reset,
};

const swd_target_ops_t *swd_target_get(void) {
    return &s_efr32mg24;
}

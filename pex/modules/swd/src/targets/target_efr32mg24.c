#include "efr32s2_flash.h"
#include <stddef.h>

static const efr32s2_cfg_t s_cfg = {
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

static const swd_target_ops_t s_efr32mg24 = {
    .name         = "efr32mg24",
    .targetsel    = 0u,
    .ap_base      = 0u,
    .dormant      = 0u,
    .probe        = efr32mg24_probe,
    .chip_erase   = efr32mg24_chip_erase,
    .flash_prep   = efr32mg24_flash_prep,
    .erase_sector = efr32mg24_erase_sector,
    .write_page   = efr32mg24_write_page,
    .flash_finish = efr32s2_flash_finish,
    .hw_crc32     = NULL,
    .reset        = efr32s2_reset,
};

const swd_target_ops_t *swd_target_get(void) {
    return &s_efr32mg24;
}

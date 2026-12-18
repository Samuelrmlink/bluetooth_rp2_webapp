#ifndef SWD_TARGET_H
#define SWD_TARGET_H

#include <stddef.h>
#include <stdint.h>
#include "adiv5.h"
#include "targets/cm_lfs_mbox.h"

typedef struct {
    const char *family;
    uint32_t id_reg;       /* e.g. SAMD21 DSU.DID */
    uint32_t flash_base;
    uint32_t flash_size;
    uint32_t ram_base;
    uint32_t ram_size;
    uint32_t page_size;    /* write granularity (64 on SAMD21) */
    uint32_t sector_size;  /* erase granularity (row = 256 on SAMD21) */
    uint8_t  locked;
} swd_target_info_t;

typedef struct {
    const char *name;
    uint32_t targetsel; /* 0 = single-drop; nonzero = ADIv5.2 multi-drop TARGETSEL */
    uint32_t ap_base;   /* 0 = ADIv5 AP0; nonzero = ADIv6 AP base (e.g. 0x2000) */
    uint8_t  dormant;   /* 1 = use ADIv5.2/ADIv6 Dormant-to-SWD wake sequence */
    int (*probe)(adiv5_ctx_t *dap, swd_target_info_t *info);
    int (*chip_erase)(adiv5_ctx_t *dap);
    int (*flash_prep)(adiv5_ctx_t *dap, const swd_target_info_t *info);
    int (*erase_sector)(adiv5_ctx_t *dap, const swd_target_info_t *info, uint32_t addr);
    int (*erase_block)(adiv5_ctx_t *dap, const swd_target_info_t *info,
                       uint32_t addr, uint32_t max_bytes, uint32_t *erased_out);
    int (*write_page)(adiv5_ctx_t *dap, const swd_target_info_t *info, uint32_t addr, const uint8_t *data, uint32_t len);
    /* Optional async double-buffered page writer (overlaps SWD SRAM upload with target flash programming) */
    int (*write_async_stage)(adiv5_ctx_t *dap, const swd_target_info_t *info,
                             uint32_t addr, const uint8_t *data, uint32_t len);
    int (*write_async_poll)(adiv5_ctx_t *dap);
    int (*write_async_kick)(adiv5_ctx_t *dap);
    int (*flash_finish)(adiv5_ctx_t *dap, const swd_target_info_t *info);
    int (*hw_crc32)(adiv5_ctx_t *dap, uint32_t addr, uint32_t len, uint32_t *crc_out);
    int (*hw_crc32_seed)(adiv5_ctx_t *dap, uint32_t addr, uint32_t len, uint32_t seed, uint32_t *crc_out);
    int (*hw_crc32_start)(adiv5_ctx_t *dap, uint32_t addr, uint32_t len, uint32_t seed);
    int (*fill_lfs_stub)(adiv5_ctx_t *dap, const swd_target_info_t *info,
                         cm_lfs_mbox_t *mb, uint32_t *stack_out);
    int (*reset)(adiv5_ctx_t *dap, int halt_after, int use_nreset);
    /* Optional target-specific debug/core ops (e.g. RP2350 dual ARM Cortex-M33 / Hazard3 RISC-V) */
    const char *(*core_arch)(adiv5_ctx_t *dap);
    int (*halt)(adiv5_ctx_t *dap);
    int (*resume)(adiv5_ctx_t *dap, int detach);
    int (*step)(adiv5_ctx_t *dap);
    int (*read_regs)(adiv5_ctx_t *dap, char *reply, size_t cap);
    int (*set_arch)(adiv5_ctx_t *dap, const char *arch, int halt_after);
} swd_target_ops_t;

const swd_target_ops_t *swd_target_get(void);

#endif

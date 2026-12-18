#ifndef CM_LFS_MBOX_H
#define CM_LFS_MBOX_H

#include <stdint.h>

/* Fixed SRAM addresses used during target-side LFS2 stub execution.
 * Shared across RP2040, RP2350, EFR32MG21, EFR32MG24 (all have SRAM at 0x20000000).
 * 0x20000000..0x20000007 : Cortex-M trampoline (blx r4; bkpt #0; nop; b .)
 * 0x20000200..0x200013FF : cm_lfs_mbox_t (mailbox + 4096 B data buffer)
 * 0x20002000..           : compiled Thumb-1 target LFS stub (.text/.rodata/.data/.bss)
 */
#define CM_LFS_TRAMP_ADDR   0x20000000u
#define CM_LFS_MBOX_ADDR    0x20000200u
#define CM_LFS_STUB_BASE    0x20002000u
#define CM_LFS_STUB_MAGIC   0x53464C32u /* "2LFS" */
#define CM_LFS_BUF_SIZE     4096u
#define CM_LFS_PATH_MAX     128u

enum {
    CM_LFS_TGT_RP2   = 0,
    CM_LFS_TGT_EFR32 = 1,
};

enum {
    CM_LFS_OP_MOUNT     = 1,
    CM_LFS_OP_FORMAT    = 2,
    CM_LFS_OP_UNMOUNT   = 3,
    CM_LFS_OP_MKDIR     = 4,
    CM_LFS_OP_RM        = 5,
    CM_LFS_OP_STAT      = 6,
    CM_LFS_OP_READ      = 7,
    CM_LFS_OP_WRITE     = 8,
    CM_LFS_OP_LS        = 9,
    CM_LFS_OP_FINISH_WR = 10, /* close open write handle cleanly */
};

typedef struct {
    uint32_t magic;       /* CM_LFS_STUB_MAGIC */
    uint32_t entry;       /* Thumb entry address: int stub_entry(cm_lfs_mbox_t *mb) */
    uint32_t bss_start;
    uint32_t bss_end;
} cm_lfs_stub_hdr_t;

typedef struct {
    /* Flash/target config filled before MOUNT / FORMAT */
    uint32_t target_type;
    uint32_t flash_base;
    uint32_t fs_offset;
    uint32_t block_count;
    uint32_t block_size;
    uint32_t rp2_fn[6];       /* connect_flash, exit_xip, erase, prog, flush, enter_xip */
    uint32_t efr32_msc_base;
    uint32_t efr32_cmu_base;
    uint32_t efr32_has_clken1;

    /* Per-command parameters & results */
    uint32_t op;
    uint32_t arg_off;
    uint32_t arg_len;
    uint32_t arg_flags;       /* WRITE: bit0=open(creat|trunc), bit1=close after write */
    int32_t  rc;
    uint32_t out_len;
    uint32_t out_type;        /* 1=REG, 2=DIR */
    uint32_t out_total;       /* LS: total entries seen */
    char     path[CM_LFS_PATH_MAX];
    uint8_t  buf[CM_LFS_BUF_SIZE];
} cm_lfs_mbox_t;

#endif

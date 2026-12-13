#ifndef SWD_ADIV5_H
#define SWD_ADIV5_H

#include <stdint.h>
#include "swd_phy.h"

/* DP register byte addresses (A[3:2] << 2) */
#define ADIV5_DP_DPIDR     0x00u /* R */
#define ADIV5_DP_ABORT     0x00u /* W */
#define ADIV5_DP_CTRL_STAT 0x04u /* R/W */
#define ADIV5_DP_SELECT    0x08u /* W */
#define ADIV5_DP_RDBUFF    0x0Cu /* R */
#define ADIV5_DP_TARGETSEL 0x0Cu /* W (ADIv5.2 multi-drop) */

/* DP CTRL/STAT bits */
#define ADIV5_CS_ORUNDETECT    (1u << 0)
#define ADIV5_CS_STICKYORUN    (1u << 1)
#define ADIV5_CS_STICKYCMP     (1u << 4)
#define ADIV5_CS_STICKYERR     (1u << 5)
#define ADIV5_CS_READOK        (1u << 6)
#define ADIV5_CS_WDATAERR      (1u << 7)
#define ADIV5_CS_CDBGRSTREQ    (1u << 26)
#define ADIV5_CS_CDBGRSTACK    (1u << 27)
#define ADIV5_CS_CDBGPWRUPREQ  (1u << 28)
#define ADIV5_CS_CDBGPWRUPACK  (1u << 29)
#define ADIV5_CS_CSYSPWRUPREQ  (1u << 30)
#define ADIV5_CS_CSYSPWRUPACK  (1u << 31)

/* DP ABORT bits */
#define ADIV5_ABORT_DAPABORT   (1u << 0)
#define ADIV5_ABORT_STKCMPCLR  (1u << 1)
#define ADIV5_ABORT_STKERRCLR  (1u << 2)
#define ADIV5_ABORT_WDERRCLR   (1u << 3)
#define ADIV5_ABORT_ORUNERRCLR (1u << 4)
#define ADIV5_ABORT_ALL        0x1Eu

/* MEM-AP register addresses */
#define ADIV5_AP_CSW       0x00u
#define ADIV5_AP_TAR       0x04u
#define ADIV5_AP_DRW       0x0Cu
#define ADIV5_AP_IDR       0xFCu

/* MEM-AP CSW bits (ARM Cortex-M0+ / AHB-AP) */
#define ADIV5_CSW_SIZE_8       0x00u
#define ADIV5_CSW_SIZE_16      0x01u
#define ADIV5_CSW_SIZE_32      0x02u
#define ADIV5_CSW_SIZE_MASK    0x07u
#define ADIV5_CSW_ADDRINC_OFF  (0u << 4)
#define ADIV5_CSW_ADDRINC_1    (1u << 4)
#define ADIV5_CSW_ADDRINC_PACK (2u << 4)
#define ADIV5_CSW_ADDRINC_MASK (3u << 4)
#define ADIV5_CSW_PROT_DEFAULT (0x23000040u) /* MasterType=1, HPROT=Data/Priv, DbgSwEnable */

typedef struct {
    const swd_phy_ops_t *phy;
    uint32_t dpidr;
    uint32_t ap_idr;
    uint32_t targetsel;
    uint32_t ap_base;
    uint32_t select_cache;
    uint32_t csw_base;
    uint32_t csw_cur;
    uint32_t rv_csw_base;
    uint8_t  ap_sel;
    uint8_t  is_adiv6;
    uint8_t  connected;
    uint8_t  no_flasher_stub; /* 1 = disable SRAM flashloader & CRC32 stubs (--no-flasher-stub) */
    uint8_t  use_sba;         /* 1 = route adiv5_mem_* via RISC-V Debug Module SBA */
    uint8_t  rv_active;       /* 1 = active core is RISC-V (Hazard3 on RP2350) */
    uint8_t  rv_hart;         /* selected RISC-V hart (0 or 1) */
} adiv5_ctx_t;

#ifdef CONFIG_SWD_FLASHER_STUB
#define SWD_FLASHER_STUB_ENABLED(dap) (!(dap)->no_flasher_stub)
#else
#define SWD_FLASHER_STUB_ENABLED(dap) 0
#endif

int adiv5_connect(adiv5_ctx_t *ctx, const swd_phy_ops_t *phy);
int adiv5_connect_target(adiv5_ctx_t *ctx, const swd_phy_ops_t *phy,
                         uint32_t targetsel, uint8_t dormant, uint32_t ap_base);
void adiv5_disconnect(adiv5_ctx_t *ctx);
#ifdef CONFIG_SWD_TARGET_RP2350
int adiv5_rp2350_rescue(adiv5_ctx_t *ctx);
#endif

int adiv5_dp_read(adiv5_ctx_t *ctx, uint8_t addr, uint32_t *out);
int adiv5_dp_write(adiv5_ctx_t *ctx, uint8_t addr, uint32_t val);
int adiv5_ap_read(adiv5_ctx_t *ctx, uint8_t apsel, uint8_t reg, uint32_t *out);
int adiv5_ap_write(adiv5_ctx_t *ctx, uint8_t apsel, uint8_t reg, uint32_t val);

int adiv5_mem_read32(adiv5_ctx_t *ctx, uint32_t addr, uint32_t *out);
int adiv5_mem_write32(adiv5_ctx_t *ctx, uint32_t addr, uint32_t val);
int adiv5_mem_read16(adiv5_ctx_t *ctx, uint32_t addr, uint16_t *out);
int adiv5_mem_write16(adiv5_ctx_t *ctx, uint32_t addr, uint16_t val);
int adiv5_mem_read8(adiv5_ctx_t *ctx, uint32_t addr, uint8_t *out);
int adiv5_mem_write8(adiv5_ctx_t *ctx, uint32_t addr, uint8_t val);

/* 32-bit aligned bulk transfers (auto-incrementing TAR safely across 1 KB boundaries) */
int adiv5_mem_read_words(adiv5_ctx_t *ctx, uint32_t addr, uint32_t *dst, uint32_t nwords);
int adiv5_mem_write_words(adiv5_ctx_t *ctx, uint32_t addr, const uint32_t *src, uint32_t nwords);

/* Byte-granular wrappers (handle unaligned head/tail cleanly) */
int adiv5_mem_read(adiv5_ctx_t *ctx, uint32_t addr, void *dst, uint32_t len);
int adiv5_mem_write(adiv5_ctx_t *ctx, uint32_t addr, const void *src, uint32_t len);

#endif

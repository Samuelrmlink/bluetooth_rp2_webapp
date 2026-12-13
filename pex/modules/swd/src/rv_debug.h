#ifndef SWD_RV_DEBUG_H
#define SWD_RV_DEBUG_H

#include <stdint.h>
#include "adiv5.h"

/* RP2350 RISC-V Debug Module (DM v0.13.2) behind ADIv6 APB-AP 0x0000A000 */
#define RV_RP2350_AP_BASE      0x0000A000u

/* RISC-V DM register indices (byte address on APB-AP = reg * 4) */
#define RV_DM_DATA0            0x04u
#define RV_DM_DATA1            0x05u
#define RV_DM_DMCONTROL        0x10u
#define RV_DM_DMSTATUS         0x11u
#define RV_DM_HARTINFO         0x12u
#define RV_DM_ABSTRACTCS       0x16u
#define RV_DM_COMMAND          0x17u
#define RV_DM_PROGBUF0         0x20u
#define RV_DM_PROGBUF1         0x21u
#define RV_DM_SBCS             0x38u
#define RV_DM_SBADDRESS0       0x39u
#define RV_DM_SBDATA0          0x3Cu

/* DMCONTROL bits */
#define RV_DMCTL_DMACTIVE      (1u << 0)
#define RV_DMCTL_NDMRESET      (1u << 1)
#define RV_DMCTL_CLRRESETHALT  (1u << 2)
#define RV_DMCTL_SETRESETHALT  (1u << 3)
#define RV_DMCTL_HARTSEL_SHIFT 16u
#define RV_DMCTL_ACKHAVERESET  (1u << 28)
#define RV_DMCTL_RESUMEREQ     (1u << 30)
#define RV_DMCTL_HALTREQ       (1u << 31)

/* DMSTATUS bits */
#define RV_DMST_VERSION_MASK   0x0Fu
#define RV_DMST_ANYHALTED      (1u << 8)
#define RV_DMST_ALLHALTED      (1u << 9)
#define RV_DMST_ANYRUNNING     (1u << 10)
#define RV_DMST_ALLRUNNING     (1u << 11)
#define RV_DMST_ANYUNAVAIL     (1u << 12)
#define RV_DMST_ALLUNAVAIL     (1u << 13)
#define RV_DMST_ALLRESUMEACK   (1u << 17)
#define RV_DMST_ANYHAVERESET   (1u << 18)

/* ABSTRACTCS bits */
#define RV_ABSCS_CMDERR_MASK   (7u << 8)
#define RV_ABSCS_BUSY          (1u << 12)

/* SBCS bits */
#define RV_SBCS_SBERROR_MASK   (7u << 12)
#define RV_SBCS_SBREADONDATA   (1u << 15)
#define RV_SBCS_SBAUTOINC      (1u << 16)
#define RV_SBCS_SBACCESS_SHIFT 17u
#define RV_SBCS_SBREADONADDR   (1u << 20)
#define RV_SBCS_SBBUSY         (1u << 21)
#define RV_SBCS_SBBUSYERROR    (1u << 22)

/* RISC-V Abstract Command register numbers */
#define RV_REG_DCSR            0x07B0u
#define RV_REG_DPC             0x07B1u
#define RV_REG_MSTATUS         0x0300u
#define RV_REG_MISA            0x0301u
#define RV_REG_GPR_BASE        0x1000u /* x0..x31 = 0x1000..0x101F */

int rv_dm_init(adiv5_ctx_t *dap);
int rv_dm_read(adiv5_ctx_t *dap, uint8_t dm_reg, uint32_t *out);
int rv_dm_write(adiv5_ctx_t *dap, uint8_t dm_reg, uint32_t val);

int rv_halt(adiv5_ctx_t *dap);
int rv_resume(adiv5_ctx_t *dap);
int rv_step(adiv5_ctx_t *dap);
int rv_reset(adiv5_ctx_t *dap, int halt_after);
int rv_reg_read(adiv5_ctx_t *dap, uint16_t regno, uint32_t *out);
int rv_reg_write(adiv5_ctx_t *dap, uint16_t regno, uint32_t val);

int rv_sba_read32(adiv5_ctx_t *dap, uint32_t addr, uint32_t *out);
int rv_sba_write32(adiv5_ctx_t *dap, uint32_t addr, uint32_t val);
int rv_sba_read16(adiv5_ctx_t *dap, uint32_t addr, uint16_t *out);
int rv_sba_write16(adiv5_ctx_t *dap, uint32_t addr, uint16_t val);
int rv_sba_read8(adiv5_ctx_t *dap, uint32_t addr, uint8_t *out);
int rv_sba_write8(adiv5_ctx_t *dap, uint32_t addr, uint8_t val);
int rv_sba_read_words(adiv5_ctx_t *dap, uint32_t addr, uint32_t *dst, uint32_t nwords);
int rv_sba_write_words(adiv5_ctx_t *dap, uint32_t addr, const uint32_t *src, uint32_t nwords);

#endif

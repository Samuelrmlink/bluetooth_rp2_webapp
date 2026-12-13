#include "pex.h"
#include "rp2_flash.h"
#include "cm_debug.h"
#include "rv_debug.h"
#include <stddef.h>
#include <string.h>

#define RP2350_OTP_ARCHSEL        0x40120158u
#define RP2350_OTP_ARCHSEL_STATUS 0x4012015Cu
#define RP2350_PSM_FRCE_OFF       0x40018004u
#define RP2350_PSM_PROC0_BIT      (1u << 23)

static const rp2_chip_cfg_t s_cfg = {
    .family             = "rp2350",
    .chip_part          = 0x0004u,
    .default_flash_size = 4096u * 1024u,
    .ram_size           = 520u * 1024u,
    .stack_top          = 0x20082000u,
    .psm_wdsel_addr     = 0x40018008u,
    .psm_wdsel_val      = 0x01FFFFF3u,
    .wd_ctrl_addr       = 0x400D8000u,
    .wd_scr4_addr       = 0x400D801Cu,
    .is_rp2350          = 1u,
};

static void rp2350_refresh_arch(adiv5_ctx_t *dap) {
    if (!dap || !dap->connected) { return; }
    uint32_t st = 0;
    int rc = adiv5_mem_read32(dap, RP2350_OTP_ARCHSEL_STATUS, &st);
    if (rc < 0 && !dap->use_sba) {
        adiv5_dp_write(dap, ADIV5_DP_ABORT, ADIV5_ABORT_ALL);
        if (rv_dm_init(dap) == PEX_OK) {
            dap->use_sba = 1u;
            rc = adiv5_mem_read32(dap, RP2350_OTP_ARCHSEL_STATUS, &st);
            if (rc == PEX_OK) {
                dap->rv_active = (uint8_t)((st & 1u) != 0u);
                if (!dap->rv_active) { dap->use_sba = 0u; }
            } else {
                dap->use_sba = 0u;
            }
        }
    }
    if (rc == PEX_OK) {
        if ((st & 1u) != 0u) {
            if (!dap->rv_active) {
                if (rv_dm_init(dap) == PEX_OK) {
                    dap->rv_active = 1u;
                    dap->use_sba = 1u;
                }
            }
        } else if (dap->rv_active) {
            dap->rv_active = 0u;
            dap->use_sba = 0u;
            dap->select_cache = 0xFFFFFFFFu;
            dap->csw_cur = 0xFFFFFFFFu;
        }
    }
}

static int rp2350_switch_arch(adiv5_ctx_t *dap, int to_riscv, int halt_after) {
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    rp2350_refresh_arch(dap);
    if (rv_dm_init(dap) < 0) {
        /* Host simulator without APB-AP 0xA000: only allow ARM */
        return to_riscv ? PEX_ENOTSUP : PEX_OK;
    }

    /* Route PSM + OTP writes through RISC-V DM SBA so toggling PROC0 never drops AHB5-AP */
    dap->use_sba = 1u;
    int rc = adiv5_mem_write32(dap, RP2350_OTP_ARCHSEL, to_riscv ? 0x3u : 0x0u);
    if (rc < 0) { return rc; }

    if (to_riscv && halt_after) {
        rv_dm_write(dap, RV_DM_DMCONTROL, RV_DMCTL_DMACTIVE | RV_DMCTL_SETRESETHALT);
    }

    /* Warm-reset Core 0 via PSM_FRCE_OFF SET/CLR so ARCHSEL takes effect immediately */
    rc = adiv5_mem_write32(dap, RP2350_PSM_FRCE_OFF + 0x2000u, RP2350_PSM_PROC0_BIT);
    if (rc < 0) {
        if (!to_riscv && dap->dpidr == 0x4C013477u) {
            rc = adiv5_rp2350_rescue(dap);
            return (rc == PEX_OK && halt_after) ? cm_halt(dap) : rc;
        }
        return rc;
    }
    uint32_t t0 = pex_ms();
    for (int i = 0; i < 32 && (uint32_t)(pex_ms() - t0) < 3u; i++) {
        uint32_t dummy = 0;
        adiv5_mem_read32(dap, RP2350_OTP_ARCHSEL_STATUS, &dummy);
    }
    rc = adiv5_mem_write32(dap, RP2350_PSM_FRCE_OFF + 0x3000u, RP2350_PSM_PROC0_BIT);
    if (rc < 0) {
        /* Fallback direct write (and RP-AP rescue if switching to ARM) so PROC0 is never left off */
        adiv5_mem_write32(dap, RP2350_PSM_FRCE_OFF, 0u);
        if (!to_riscv && dap->dpidr == 0x4C013477u) {
            rc = adiv5_rp2350_rescue(dap);
            return (rc == PEX_OK && halt_after) ? cm_halt(dap) : rc;
        }
        return rc;
    }

    t0 = pex_ms();
    uint32_t want = to_riscv ? 1u : 0u;
    for (int i = 0; i < 100; i++) {
        uint32_t st = 0;
        if (adiv5_mem_read32(dap, RP2350_OTP_ARCHSEL_STATUS, &st) == PEX_OK && (st & 1u) == want) {
            break;
        }
        if ((uint32_t)(pex_ms() - t0) > 30u) { break; }
    }

    if (to_riscv) {
        dap->rv_active = 1u;
        dap->use_sba = 1u;
        if (halt_after) {
            rc = rv_halt(dap);
            rv_dm_write(dap, RV_DM_DMCONTROL, RV_DMCTL_DMACTIVE | RV_DMCTL_CLRRESETHALT | RV_DMCTL_ACKHAVERESET);
            return rc;
        }
        rv_dm_write(dap, RV_DM_DMCONTROL, RV_DMCTL_DMACTIVE | RV_DMCTL_CLRRESETHALT | RV_DMCTL_ACKHAVERESET);
        return PEX_OK;
    }

    /* Back to ARM Cortex-M33: restore AHB5-AP Secure CSW */
    dap->rv_active = 0u;
    dap->use_sba = 0u;
    dap->select_cache = 0xFFFFFFFFu;
    dap->csw_cur = 0xFFFFFFFFu;
    uint32_t csw = 0;
    int csw_ok = (adiv5_ap_read(dap, 0u, ADIV5_AP_CSW, &csw) == PEX_OK && csw != 0u);
    if (csw_ok) {
        dap->csw_base = (csw & ~(ADIV5_CSW_SIZE_MASK | ADIV5_CSW_ADDRINC_MASK | (1u << 30))) | 0x23000000u;
    }
    /* If flash holds a Hazard3 IMAGE_DEF, BootROM may immediately switch Core 0 back to
     * RISC-V on PROC0 release (disabling AHB5-AP CSW.DeviceEn bit 6). Fall back to RP-AP
     * RESCUE_RESTART to park Core 0 cleanly in ARM Cortex-M33 BootROM rescue mode. */
    int arm_ok = (csw_ok && (csw & 0x40u) != 0u) ? 1 : 0;
    if (arm_ok && halt_after) {
        if (cm_halt(dap) < 0) { arm_ok = 0; }
    }
    if (!arm_ok && dap->dpidr == 0x4C013477u) {
        int rrc = adiv5_rp2350_rescue(dap);
        if (rrc < 0) { return rrc; }
        if (halt_after) {
            return cm_halt(dap);
        }
        return PEX_OK;
    }
    if (!arm_ok) {
        return halt_after ? cm_halt(dap) : PEX_OK;
    }
    return PEX_OK;
}

static int rp2350_ensure_arm(adiv5_ctx_t *dap) {
    rp2350_refresh_arch(dap);
    if (dap->rv_active) {
        /* When switching from Hazard3 to ARM for flashing/stub ops on real RP2350 hardware,
         * RP-AP RESCUE_RESTART cleanly resets into ARM Cortex-M33 BootROM rescue mode without
         * BootROM re-switching back to a flashed Hazard3 IMAGE_DEF. Fall back to OTP_ARCHSEL
         * + PSM_FRCE_OFF for host simulators that do not emulate RP-AP. */
        if (dap->dpidr == 0x4C013477u && adiv5_rp2350_rescue(dap) == PEX_OK) {
            uint32_t st = 0;
            if (adiv5_mem_read32(dap, RP2350_OTP_ARCHSEL_STATUS, &st) == PEX_OK && (st & 1u) == 0u) {
                return cm_halt(dap);
            }
        }
        return rp2350_switch_arch(dap, 0, 1);
    }
    return PEX_OK;
}

static int rp2350_probe(adiv5_ctx_t *dap, swd_target_info_t *info) {
    /* Detect active Hazard3 RISC-V core before rp2_probe() so an inactive ARM AHB5-AP
     * switches cleanly to RISC-V DM SBA instead of triggering an RP-AP rescue reset. */
    rp2350_refresh_arch(dap);
    int rc = rp2_probe(dap, info, &s_cfg);
    if (rc == PEX_OK) {
        rp2350_refresh_arch(dap);
    }
    return rc;
}

static int rp2350_chip_erase(adiv5_ctx_t *dap) {
    int rc = rp2350_ensure_arm(dap);
    if (rc < 0) { return rc; }
    return rp2_chip_erase(dap, &s_cfg);
}

static int rp2350_flash_prep(adiv5_ctx_t *dap, const swd_target_info_t *info) {
    int rc = rp2350_ensure_arm(dap);
    if (rc < 0) { return rc; }
    return rp2_flash_prep(dap, info, &s_cfg);
}

static int rp2350_erase_sector(adiv5_ctx_t *dap, const swd_target_info_t *info, uint32_t addr) {
    int rc = rp2350_ensure_arm(dap);
    if (rc < 0) { return rc; }
    return rp2_erase_sector(dap, info, &s_cfg, addr);
}

static int rp2350_erase_block(adiv5_ctx_t *dap, const swd_target_info_t *info,
                              uint32_t addr, uint32_t max_bytes, uint32_t *erased_out) {
    int rc = rp2350_ensure_arm(dap);
    if (rc < 0) { return rc; }
    return rp2_erase_block(dap, info, &s_cfg, addr, max_bytes, erased_out);
}

static int rp2350_write_page(adiv5_ctx_t *dap, const swd_target_info_t *info,
                             uint32_t addr, const uint8_t *data, uint32_t len) {
    return rp2_write_page(dap, info, &s_cfg, addr, data, len);
}

static int rp2350_hw_crc32_seed(adiv5_ctx_t *dap, uint32_t addr, uint32_t len, uint32_t seed, uint32_t *crc_out) {
    int rc = rp2350_ensure_arm(dap);
    if (rc < 0) { return rc; }
    return rp2_hw_crc32_seed(dap, &s_cfg, addr, len, seed, crc_out);
}

static int rp2350_hw_crc32_start(adiv5_ctx_t *dap, uint32_t addr, uint32_t len, uint32_t seed) {
    int rc = rp2350_ensure_arm(dap);
    if (rc < 0) { return rc; }
    return rp2_hw_crc32_start(dap, &s_cfg, addr, len, seed);
}

static int rp2350_fill_lfs_stub(adiv5_ctx_t *dap, const swd_target_info_t *info,
                                cm_lfs_mbox_t *mb, uint32_t *stack_out) {
    int rc = rp2350_ensure_arm(dap);
    if (rc < 0) { return rc; }
    return rp2_fill_lfs_stub(dap, info, &s_cfg, mb, stack_out);
}

static int rp2350_reset(adiv5_ctx_t *dap, int halt_after, int use_nreset) {
    rp2350_refresh_arch(dap);
    if (halt_after && !use_nreset && dap->rv_active) {
        /* Warm-reset Core 0 via PSM_FRCE_OFF + SETRESETHALT so OTP_ARCHSEL stays in Hazard3
         * (NDMRESET triggers HAD_HZD_SYS_RESET_REQ which resets OTP_ARCHSEL back to ARM). */
        return rp2350_switch_arch(dap, 1, 1);
    }
    int rc = rp2_reset(dap, &s_cfg, halt_after, use_nreset);
    if (rc == PEX_OK && !halt_after) {
        /* After a free-running watchdog reset, BootROM may auto-switch ARM <-> Hazard3
         * based on the flashed IMAGE_DEF; let the next status/op refresh the active core. */
        dap->select_cache = 0xFFFFFFFFu;
        dap->csw_cur = 0xFFFFFFFFu;
    }
    return rc;
}

static const char *rp2350_core_arch(adiv5_ctx_t *dap) {
    rp2350_refresh_arch(dap);
    return (dap && dap->rv_active) ? "hazard3" : "cortex-m33";
}

static int rp2350_halt(adiv5_ctx_t *dap) {
    rp2350_refresh_arch(dap);
    return dap->rv_active ? rv_halt(dap) : cm_halt(dap);
}

static int rp2350_resume(adiv5_ctx_t *dap, int detach) {
    rp2350_refresh_arch(dap);
    return dap->rv_active ? rv_resume(dap) : cm_resume(dap, detach);
}

static int rp2350_step(adiv5_ctx_t *dap) {
    rp2350_refresh_arch(dap);
    return dap->rv_active ? rv_step(dap) : cm_step(dap);
}

static int rp2350_read_regs(adiv5_ctx_t *dap, char *reply, size_t cap) {
    rp2350_refresh_arch(dap);
    if (!dap->rv_active) {
        int rc = cm_halt(dap);
        if (rc < 0) { return rc; }
        pex_jw_t w;
        pex_jw_init(&w, reply, cap);
        pex_jw_obj(&w, NULL);
        pex_jw_str(&w, "core", "cortex-m33");
        pex_jw_arr(&w, "regs");
        for (uint8_t r = 0; r <= 18; r++) {
            uint32_t v = 0;
            if (cm_reg_read(dap, r, &v) < 0) { return PEX_EIO; }
            char hex[12];
            pex_snprintf(hex, sizeof hex, "0x%08x", (unsigned)v);
            pex_jw_str(&w, NULL, hex);
        }
        pex_jw_end(&w);
        pex_jw_end(&w);
        return pex_jw_finish(&w);
    }

    int rc = rv_halt(dap);
    if (rc < 0) { return rc; }
    uint32_t dpc = 0, dcsr = 0, misa = 0;
    if ((rc = rv_reg_read(dap, RV_REG_DPC, &dpc)) < 0) { return rc; }
    rv_reg_read(dap, RV_REG_DCSR, &dcsr);
    rv_reg_read(dap, RV_REG_MISA, &misa);

    pex_jw_t w;
    pex_jw_init(&w, reply, cap);
    pex_jw_obj(&w, NULL);
    pex_jw_str(&w, "core", "hazard3");
    pex_jw_int(&w, "hart", (int64_t)dap->rv_hart);
    char hex[12];
    pex_snprintf(hex, sizeof hex, "0x%08x", (unsigned)dpc);
    pex_jw_str(&w, "dpc", hex);
    pex_snprintf(hex, sizeof hex, "0x%08x", (unsigned)dcsr);
    pex_jw_str(&w, "dcsr", hex);
    pex_snprintf(hex, sizeof hex, "0x%08x", (unsigned)misa);
    pex_jw_str(&w, "misa", hex);
    pex_jw_arr(&w, "regs");
    for (uint16_t r = 0; r < 32u; r++) {
        uint32_t v = 0;
        if (rv_reg_read(dap, (uint16_t)(RV_REG_GPR_BASE + r), &v) < 0) { return PEX_EIO; }
        pex_snprintf(hex, sizeof hex, "0x%08x", (unsigned)v);
        pex_jw_str(&w, NULL, hex);
    }
    pex_jw_end(&w);
    pex_jw_end(&w);
    return pex_jw_finish(&w);
}

static int rp2350_set_arch(adiv5_ctx_t *dap, const char *arch, int halt_after) {
    if (!arch) { return PEX_EINVAL; }
    if (strcmp(arch, "riscv") == 0 || strcmp(arch, "hazard3") == 0) {
        return rp2350_switch_arch(dap, 1, halt_after);
    }
    if (strcmp(arch, "arm") == 0 || strcmp(arch, "cortex-m33") == 0 || strcmp(arch, "m33") == 0) {
        return rp2350_switch_arch(dap, 0, halt_after);
    }
    return PEX_EINVAL;
}

static const swd_target_ops_t s_rp2350 = {
    .name           = "rp2350",
    .targetsel      = 0u,
    .ap_base        = 0x00002000u,
    .dormant        = 1u,
    .probe          = rp2350_probe,
    .chip_erase     = rp2350_chip_erase,
    .flash_prep     = rp2350_flash_prep,
    .erase_sector   = rp2350_erase_sector,
    .erase_block    = rp2350_erase_block,
    .write_page     = rp2350_write_page,
    .flash_finish   = rp2_flash_finish,
    .hw_crc32       = NULL,
    .hw_crc32_seed  = rp2350_hw_crc32_seed,
    .hw_crc32_start = rp2350_hw_crc32_start,
    .fill_lfs_stub  = rp2350_fill_lfs_stub,
    .reset          = rp2350_reset,
    .core_arch      = rp2350_core_arch,
    .halt           = rp2350_halt,
    .resume         = rp2350_resume,
    .step           = rp2350_step,
    .read_regs      = rp2350_read_regs,
    .set_arch       = rp2350_set_arch,
};

const swd_target_ops_t *swd_target_get(void) {
    return &s_rp2350;
}

#include "pex.h"
#include "cm_debug.h"
#include "rp2_flash.h"

#define RP2_SYSINFO_CHIP_ID    0x40000000u
#define RP2_WD_TRIGGER         (1u << 31)
#define RP2_NVIC_ICER0         0xE000E180u
#define RP2_NVIC_ICER1         0xE000E184u

/* RP2040 / RP2350 clock boost register bases (12 MHz XOSC -> 125 MHz / 150 MHz PLL_SYS) */
#define RP2040_CLOCKS_BASE     0x40008000u
#define RP2040_RESETS_BASE     0x4000C000u
#define RP2040_RESET_PLL_SYS   (1u << 12)
#define RP2040_XOSC_BASE       0x40024000u
#define RP2040_PLL_SYS_BASE    0x40028000u

#define RP2350_CLOCKS_BASE     0x40010000u
#define RP2350_RESETS_BASE     0x40020000u
#define RP2350_RESET_PLL_SYS   (1u << 14)
#define RP2350_XOSC_BASE       0x40048000u
#define RP2350_PLL_SYS_BASE    0x40050000u

#define RP2_CPACR              0xE000ED88u
#define RP2_CPACR_ALL_CP       0x00F0C303u /* CP0 (GPIOC), CP4 (DCP), CP7 (RCP), CP10/11 (FPU) */

#define RP2_ROM_FUNC_TABLE     0x00000014u
#define RP2040_ROM_LOOKUP      0x00000018u
#define RP2350_ROM_LOOKUP      0x00000016u
#define RP2350_FLAG_ARM_SEC    0x0004u
#define ROM_CODE(c1, c2)       ((uint32_t)(uint8_t)(c1) | ((uint32_t)(uint8_t)(c2) << 8))

/* SRAM scratch layout used only while Core 0 is halted for BootROM/CRC ops */
#define RP2_STUB_ADDR          0x20000000u
#define RP2_DATA_BUF           0x20000200u
#define RP2_MAX_PROG           4096u

static uint32_t s_prog_words[RP2_MAX_PROG / 4u];

static struct {
    uint16_t func_table;
    uint32_t stack_top;
    uint32_t fn_lookup;
    uint32_t fn_state_reset;
    uint32_t fn_connect_flash;
    uint32_t fn_exit_xip;
    uint32_t fn_erase;
    uint32_t fn_prog;
    uint32_t fn_flush;
    uint32_t fn_enter_xip;
    uint8_t  is_rp2350;
    uint8_t  looked_up;
    uint8_t  prepped;
} s_rp;

static int call_rom_fn(adiv5_ctx_t *dap, uint32_t fn, int nargs,
                       uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                       uint32_t *r0_out, uint32_t timeout_ms) {
    return cm_call_fn(dap, RP2_STUB_ADDR, s_rp.stack_top, fn,
                      nargs, r0, r1, r2, r3, r0_out, timeout_ms);
}

static int rom_lookup(adiv5_ctx_t *dap, uint32_t code, uint32_t *fn_out) {
    if (s_rp.is_rp2350) {
        return call_rom_fn(dap, s_rp.fn_lookup, 2, code, RP2350_FLAG_ARM_SEC, 0u, 0u, fn_out, 100u);
    }
    return call_rom_fn(dap, s_rp.fn_lookup, 2, s_rp.func_table, code, 0u, 0u, fn_out, 100u);
}

static uint32_t to_flash_off(uint32_t addr) {
    return (addr >= 0x10000000u) ? (addr - 0x10000000u) : addr;
}

static void spin_ms(uint32_t ms) {
    uint32_t t0 = pex_ms();
    for (uint32_t i = 0; i < 2000000u && (uint32_t)(pex_ms() - t0) < ms; i++) { }
}

static void rp2350_rescue_reset(adiv5_ctx_t *dap) {
    if (!dap || !dap->phy || !dap->is_adiv6) { return; }
    adiv5_dp_write(dap, ADIV5_DP_ABORT, ADIV5_ABORT_DAPABORT | ADIV5_ABORT_ALL);
    adiv5_dp_write(dap, ADIV5_DP_SELECT, 0x00080000u); /* RP-AP base */
    dap->select_cache = 0x00080000u;
    uint32_t v1 = 0x80000000u, v0 = 0u; /* RP-AP CTRL.RESCUE_RESTART (bit 31) */
    uint8_t ack = 0;
    for (int i = 0; i < 64; i++) {
        if (dap->phy->transfer(swd_make_req(1, 0, 0x00u), &v1, &ack) == PEX_OK || ack != SWD_ACK_WAIT) { break; }
    }
    spin_ms(5u);
    for (int i = 0; i < 64; i++) {
        if (dap->phy->transfer(swd_make_req(1, 0, 0x00u), &v0, &ack) == PEX_OK || ack != SWD_ACK_WAIT) { break; }
    }
    spin_ms(20u);
    adiv5_dp_write(dap, ADIV5_DP_ABORT, ADIV5_ABORT_ALL);
    adiv5_dp_write(dap, ADIV5_DP_SELECT, 0u);
    dap->select_cache = 0xFFFFFFFFu;
    dap->csw_cur = 0xFFFFFFFFu;
}

int rp2_probe(adiv5_ctx_t *dap, swd_target_info_t *info, const rp2_chip_cfg_t *cfg) {
    if (!dap || !info || !cfg) { return PEX_EINVAL; }
    memset(info, 0, sizeof *info);
    memset(&s_rp, 0, sizeof s_rp);

    uint32_t chip_id = 0;
    int rc = adiv5_mem_read32(dap, RP2_SYSINFO_CHIP_ID, &chip_id);
    if (rc < 0 && cfg->is_rp2350 && !dap->rv_active && !dap->use_sba) {
        rp2350_rescue_reset(dap);
        rc = adiv5_mem_read32(dap, RP2_SYSINFO_CHIP_ID, &chip_id);
    }
    if (rc < 0) { return rc; }

    /* PART field [27:12], Raspberry Pi JEP-106 manufacturer (0x926/0x927 in bits [11:0]) */
    uint32_t part = (chip_id >> 12) & 0xFFFFu;
    uint32_t mfr = chip_id & 0xFFEu;
    if (part != cfg->chip_part || mfr != 0x926u) {
        return PEX_ENOTSUP;
    }

    info->family = cfg->family;
    info->id_reg = chip_id;
    info->flash_base = 0x10000000u;
    info->flash_size = cfg->default_flash_size;
    info->ram_base = 0x20000000u;
    info->ram_size = cfg->ram_size;
    info->page_size = SWD_FLASHER_STUB_ENABLED(dap) ? RP2_MAX_PROG : 512u;
    info->sector_size = 4096u;
    info->locked = 0;
    return PEX_OK;
}

static void rp2_boost_clk(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg) {
    if (!dap || !cfg || !SWD_FLASHER_STUB_ENABLED(dap)) { return; }
    uint32_t clk_base  = cfg->is_rp2350 ? RP2350_CLOCKS_BASE   : RP2040_CLOCKS_BASE;
    uint32_t rst_base  = cfg->is_rp2350 ? RP2350_RESETS_BASE   : RP2040_RESETS_BASE;
    uint32_t rst_pll   = cfg->is_rp2350 ? RP2350_RESET_PLL_SYS : RP2040_RESET_PLL_SYS;
    uint32_t xosc_base = cfg->is_rp2350 ? RP2350_XOSC_BASE     : RP2040_XOSC_BASE;
    uint32_t pll_base  = cfg->is_rp2350 ? RP2350_PLL_SYS_BASE  : RP2040_PLL_SYS_BASE;
    uint32_t pll_prim  = cfg->is_rp2350 ? ((5u << 16) | (2u << 12)) : ((6u << 16) | (2u << 12));
    uint32_t sys_div1  = cfg->is_rp2350 ? 0x00010000u : 0x00000100u;

    uint32_t sys_ctrl = 0;
    if (adiv5_mem_read32(dap, clk_base + 0x3Cu, &sys_ctrl) < 0) { return; }
    if ((sys_ctrl & 1u) != 0u) {
        uint32_t cs = 0, pwr = 0;
        if ((sys_ctrl & 0xE0u) == 0u &&
            adiv5_mem_read32(dap, pll_base + 0x00u, &cs) == PEX_OK &&
            adiv5_mem_read32(dap, pll_base + 0x04u, &pwr) == PEX_OK &&
            (cs & (1u << 31)) && (pwr == 0x04u)) {
            return; /* already running cleanly on locked integer-mode PLL_SYS */
        }
        /* Switch CLK_SYS safely back to clk_ref WITHOUT disturbing AUXSRC while SRC=1!
         * (On RP2350, CLK_SYS_CTRL resets to 0x41 = SRC:1, AUXSRC:2/ROSC.) */
        adiv5_mem_write32(dap, clk_base + 0x3Cu, sys_ctrl & ~1u);
        uint32_t t0 = pex_ms();
        for (;;) {
            uint32_t sel = 0;
            if (adiv5_mem_read32(dap, clk_base + 0x44u, &sel) == PEX_OK && (sel & 1u)) { break; }
            if ((uint32_t)(pex_ms() - t0) > 10u) { return; }
        }
    }
    /* Enable 12 MHz XOSC; skip cleanly if register doesn't respond (e.g. simulator) */
    adiv5_mem_write32(dap, xosc_base + 0x0Cu, 47u);
    adiv5_mem_write32(dap, xosc_base + 0x00u, (0xFABu << 12) | 0xAA0u);
    uint32_t chk = 0;
    if (adiv5_mem_read32(dap, xosc_base + 0x00u, &chk) < 0 || chk == 0u) { return; }
    uint32_t t0 = pex_ms();
    for (;;) {
        uint32_t st = 0;
        if (adiv5_mem_read32(dap, xosc_base + 0x04u, &st) == PEX_OK && (st & (1u << 31))) { break; }
        if ((uint32_t)(pex_ms() - t0) > 20u) { return; }
    }
    /* Release PLL_SYS from reset */
    uint32_t rst = 0;
    if (adiv5_mem_read32(dap, rst_base + 0x00u, &rst) < 0) { return; }
    adiv5_mem_write32(dap, rst_base + 0x00u, rst & ~rst_pll);
    t0 = pex_ms();
    for (;;) {
        uint32_t dn = 0;
        if (adiv5_mem_read32(dap, rst_base + 0x08u, &dn) == PEX_OK && (dn & rst_pll)) { break; }
        if ((uint32_t)(pex_ms() - t0) > 10u) { return; }
    }
    /* Configure integer-mode PLL_SYS (keep DSMPD=1): 12 MHz * 125 / (postdiv1 * postdiv2) */
    adiv5_mem_write32(dap, pll_base + 0x04u, 0x2Du);
    adiv5_mem_write32(dap, pll_base + 0x00u, 1u);
    adiv5_mem_write32(dap, pll_base + 0x08u, 125u);
    adiv5_mem_write32(dap, pll_base + 0x04u, 0x0Cu); /* VCO + main on, POSTDIVPD=1, DSMPD=1 */
    t0 = pex_ms();
    for (;;) {
        uint32_t cs = 0;
        if (adiv5_mem_read32(dap, pll_base + 0x00u, &cs) == PEX_OK && (cs & (1u << 31))) { break; }
        if ((uint32_t)(pex_ms() - t0) > 10u) { return; }
    }
    adiv5_mem_write32(dap, pll_base + 0x0Cu, pll_prim);
    adiv5_mem_write32(dap, pll_base + 0x04u, 0x04u); /* postdiv on, keep DSMPD=1 */
    /* Switch CLK_REF -> XOSC (12 MHz) and CLK_SYS -> PLL_SYS (125/150 MHz) via glitchless muxes */
    adiv5_mem_write32(dap, clk_base + 0x30u, 2u);
    t0 = pex_ms();
    for (;;) {
        uint32_t sel = 0;
        if (adiv5_mem_read32(dap, clk_base + 0x38u, &sel) == PEX_OK && (sel & (1u << 2))) { break; }
        if ((uint32_t)(pex_ms() - t0) > 10u) { break; }
    }
    adiv5_mem_write32(dap, clk_base + 0x40u, sys_div1);
    adiv5_mem_write32(dap, clk_base + 0x3Cu, 0u); /* ensure AUXSRC=0 while SRC=0 */
    adiv5_mem_write32(dap, clk_base + 0x3Cu, 1u);
    t0 = pex_ms();
    for (;;) {
        uint32_t sel = 0;
        if (adiv5_mem_read32(dap, clk_base + 0x44u, &sel) == PEX_OK && (sel & (1u << 1))) { break; }
        if ((uint32_t)(pex_ms() - t0) > 10u) { break; }
    }
}

/* On RP2350, halting at VC_CORERESET stops Core 0 before BootROM enables CPACR.CP7
 * and seeds the Redundancy Coprocessor (RCP) salt; calling rom_table_lookup or any
 * BootROM routine then faults with NOCP. Enable CP0/4/7/10/11 and seed Core 0 salt
 * only if rcp_canary_status reports unseeded (N=0). */
static void rp2350_init_rcp(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg) {
    if (!dap || !cfg || !cfg->is_rp2350) { return; }
    /* Disable BootROM MPU/SAU (BootROM rescue mode marks SRAM XN and sets MSPLIM=0x400E0000)
     * and clear any sticky fault status before running our SRAM MSPLIM/RCP init stub. */
    adiv5_mem_write32(dap, 0xE000ED94u, 0u);          /* MPU_CTRL = 0 */
    adiv5_mem_write32(dap, 0xE000EDD0u, 0u);          /* SAU_CTRL = 0 */
    adiv5_mem_write32(dap, 0xE000ED28u, 0xFFFFFFFFu); /* CFSR clear */
    adiv5_mem_write32(dap, 0xE000ED2Cu, 0xFFFFFFFFu); /* HFSR clear */
    uint32_t cpacr = 0;
    if (adiv5_mem_read32(dap, RP2_CPACR, &cpacr) < 0) { return; }
    adiv5_mem_write32(dap, RP2_CPACR, cpacr | RP2_CPACR_ALL_CP);
    uint32_t chk = 0;
    if (adiv5_mem_read32(dap, RP2_CPACR, &chk) < 0 || (chk & 0x0000C000u) == 0u) {
        return; /* host simulator or non-RP2350 CPACR */
    }
    /* Thumb-2 stub at RP2_STUB_ADDR:
     *   0x00: 2200       movs  r2, #0
     *   0x02: F382 880A  msr   msplim, r2                     (clear BootROM BOOTRAM MSPLIM!)
     *   0x06: EE30 F710  mrc   p7, #1, apsr_nzcv, c0, c0, #0  (rcp_canary_status -> N=1 if seeded)
     *   0x0A: D401       bmi.n +2                             (skip to 0x10 if already seeded)
     *   0x0C: FC41 0780  mcrr2 p7, #8, r0, r1, c0             (rcp_salt_core0_nodelay)
     *   0x10: BE00       bkpt  #0
     *   0x12: E7FE       b .
     */
    static const uint32_t rcp_stub[5] = {
        0xF3822200u, 0xEE30880Au, 0xD401F710u, 0x0780FC41u, 0xE7FEBE00u
    };
    if (adiv5_mem_write_words(dap, RP2_STUB_ADDR, rcp_stub, 5u) < 0) { return; }
    if (cm_reg_write(dap, 0u, 0x5A5A5A5Au) < 0) { return; }
    if (cm_reg_write(dap, 1u, 0xA5A5A5A5u) < 0) { return; }
    if (cm_reg_write(dap, 13u, cfg->stack_top) < 0) { return; }
    if (cm_reg_write(dap, 15u, RP2_STUB_ADDR) < 0) { return; }
    if (cm_reg_write(dap, 16u, 0x01000000u) < 0) { return; }
    cm_reg_write(dap, 20u, 0u); /* clear CONTROL/PRIMASK/FAULTMASK/BASEPRI (MSP, privileged) */
    if (adiv5_mem_write32(dap, CM_DHCSR, CM_DHCSR_DBGKEY | CM_DHCSR_C_DEBUGEN) < 0) { return; }
    uint32_t t0 = pex_ms();
    for (;;) {
        uint32_t dh = 0;
        if (adiv5_mem_read32(dap, CM_DHCSR, &dh) == PEX_OK && (dh & CM_DHCSR_S_HALT)) { break; }
        if ((uint32_t)(pex_ms() - t0) > 50u) {
            cm_halt(dap);
            break;
        }
    }
}

int rp2_flash_prep(adiv5_ctx_t *dap, const swd_target_info_t *info, const rp2_chip_cfg_t *cfg) {
    (void)info;
    if (!cfg) { return PEX_EINVAL; }
    if (s_rp.prepped) {
        uint32_t dh = 0;
        if (adiv5_mem_read32(dap, CM_DHCSR, &dh) == PEX_OK && (dh & CM_DHCSR_S_HALT)) {
            return PEX_OK;
        }
        s_rp.prepped = 0;
    }
    int rc = cm_halt(dap);
    if (rc < 0) { return rc; }
    rp2_boost_clk(dap, cfg);
    rp2350_init_rcp(dap, cfg);
    adiv5_mem_write32(dap, RP2_NVIC_ICER0, 0xFFFFFFFFu);
    if (cfg->is_rp2350) { adiv5_mem_write32(dap, RP2_NVIC_ICER1, 0xFFFFFFFFu); }

    if ((rc = cm_write_trampoline(dap, RP2_STUB_ADDR)) < 0) { return rc; }

    s_rp.is_rp2350 = cfg->is_rp2350;
    s_rp.stack_top = cfg->stack_top;

    if (!s_rp.looked_up) {
        uint16_t ftab = 0, tlook = 0;
        if (!cfg->is_rp2350) {
            if ((rc = adiv5_mem_read16(dap, RP2_ROM_FUNC_TABLE, &ftab)) < 0) { return rc; }
            if ((rc = adiv5_mem_read16(dap, RP2040_ROM_LOOKUP, &tlook)) < 0) { return rc; }
            if (!ftab || !tlook) { return PEX_ENOTSUP; }
        } else {
            if ((rc = adiv5_mem_read16(dap, RP2350_ROM_LOOKUP, &tlook)) < 0) { return rc; }
            if (!tlook) { return PEX_ENOTSUP; }
        }

        s_rp.func_table = ftab;
        s_rp.fn_lookup = (uint32_t)tlook;

        if (cfg->is_rp2350) {
            if (rom_lookup(dap, ROM_CODE('S', 'R'), &s_rp.fn_state_reset) == PEX_OK && s_rp.fn_state_reset) {
                call_rom_fn(dap, s_rp.fn_state_reset, 1, 0x05u, 0u, 0u, 0u, NULL, 100u);
            }
        }
        if ((rc = rom_lookup(dap, ROM_CODE('I', 'F'), &s_rp.fn_connect_flash)) < 0) { return rc; }
        if ((rc = rom_lookup(dap, ROM_CODE('E', 'X'), &s_rp.fn_exit_xip)) < 0) { return rc; }
        if ((rc = rom_lookup(dap, ROM_CODE('R', 'E'), &s_rp.fn_erase)) < 0) { return rc; }
        if ((rc = rom_lookup(dap, ROM_CODE('R', 'P'), &s_rp.fn_prog)) < 0) { return rc; }
        if ((rc = rom_lookup(dap, ROM_CODE('F', 'C'), &s_rp.fn_flush)) < 0) { return rc; }
        if ((rc = rom_lookup(dap, ROM_CODE('C', 'X'), &s_rp.fn_enter_xip)) < 0) { return rc; }
        s_rp.looked_up = 1;
    }

    if ((rc = call_rom_fn(dap, s_rp.fn_connect_flash, 0, 0u, 0u, 0u, 0u, NULL, 100u)) < 0) { return rc; }
    if ((rc = call_rom_fn(dap, s_rp.fn_exit_xip, 0, 0u, 0u, 0u, 0u, NULL, 100u)) < 0) { return rc; }

    s_rp.prepped = 1;
    return PEX_OK;
}

int rp2_erase_sector(adiv5_ctx_t *dap, const swd_target_info_t *info,
                     const rp2_chip_cfg_t *cfg, uint32_t addr) {
    uint32_t ssz = (info && info->sector_size) ? info->sector_size : 4096u;
    uint32_t off = to_flash_off(addr);
    if ((off & (ssz - 1u)) != 0u) { return PEX_EINVAL; }
    if (!s_rp.prepped) {
        int rc = rp2_flash_prep(dap, info, cfg);
        if (rc < 0) { return rc; }
    }
    return call_rom_fn(dap, s_rp.fn_erase, 4, off, ssz, 65536u, 0xD8u, NULL, 250u);
}

int rp2_erase_block(adiv5_ctx_t *dap, const swd_target_info_t *info, const rp2_chip_cfg_t *cfg,
                    uint32_t addr, uint32_t max_bytes, uint32_t *erased_out) {
    uint32_t ssz = (info && info->sector_size) ? info->sector_size : 4096u;
    uint32_t off = to_flash_off(addr);
    if ((off & (ssz - 1u)) != 0u) { return PEX_EINVAL; }
    if (!s_rp.prepped) {
        int rc = rp2_flash_prep(dap, info, cfg);
        if (rc < 0) { return rc; }
    }
    if ((off & 0xFFFFu) == 0u && max_bytes >= 65536u) {
        int rc = call_rom_fn(dap, s_rp.fn_erase, 4, off, 65536u, 65536u, 0xD8u, NULL, 1200u);
        if (rc == PEX_OK && erased_out) { *erased_out = 65536u; }
        return rc;
    }
    int rc = call_rom_fn(dap, s_rp.fn_erase, 4, off, ssz, 65536u, 0xD8u, NULL, 250u);
    if (rc == PEX_OK && erased_out) { *erased_out = ssz; }
    return rc;
}

int rp2_write_page(adiv5_ctx_t *dap, const swd_target_info_t *info, const rp2_chip_cfg_t *cfg,
                   uint32_t addr, const uint8_t *data, uint32_t len) {
    uint32_t psz = (info && info->page_size && info->page_size <= RP2_MAX_PROG) ? info->page_size : RP2_MAX_PROG;
    uint32_t off = to_flash_off(addr);
    if (!data || len == 0 || len > psz || (off & 255u) != 0u) {
        return PEX_EINVAL;
    }
    if (!s_rp.prepped) {
        int rc = rp2_flash_prep(dap, info, cfg);
        if (rc < 0) { return rc; }
    }
    uint32_t prog_len = (len + 255u) & ~255u;
    memset(s_prog_words, 0xFF, prog_len);
    memcpy(s_prog_words, data, len);
    int rc = adiv5_mem_write_words(dap, RP2_DATA_BUF, s_prog_words, prog_len / 4u);
    if (rc < 0) { return rc; }
    uint32_t timeout_ms = (prog_len > 512u) ? 450u : 150u;
    return call_rom_fn(dap, s_rp.fn_prog, 3, off, RP2_DATA_BUF, prog_len, 0u, NULL, timeout_ms);
}

int rp2_flash_finish(adiv5_ctx_t *dap, const swd_target_info_t *info) {
    (void)info;
    if (!s_rp.prepped) { return PEX_OK; }
    s_rp.prepped = 0;
    int rc = call_rom_fn(dap, s_rp.fn_flush, 0, 0u, 0u, 0u, 0u, NULL, 100u);
    if (rc < 0) { return rc; }
    return call_rom_fn(dap, s_rp.fn_enter_xip, 0, 0u, 0u, 0u, 0u, NULL, 100u);
}

int rp2_hw_crc32_start(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg,
                       uint32_t addr, uint32_t len, uint32_t seed) {
#ifndef CONFIG_SWD_FLASHER_STUB
    (void)dap; (void)cfg; (void)addr; (void)len; (void)seed;
    return PEX_ENOTSUP;
#else
    if (!dap || !cfg) { return PEX_EINVAL; }
    if (!SWD_FLASHER_STUB_ENABLED(dap)) { return PEX_ENOTSUP; }
    if (s_rp.prepped) {
        int rc = rp2_flash_finish(dap, NULL);
        if (rc < 0) { return rc; }
    }
    rp2_boost_clk(dap, cfg);
    return cm_start_crc32_stub(dap, RP2_STUB_ADDR, cfg->stack_top, addr, len, seed);
#endif
}

int rp2_hw_crc32_seed(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg,
                      uint32_t addr, uint32_t len, uint32_t seed, uint32_t *crc_out) {
#ifndef CONFIG_SWD_FLASHER_STUB
    (void)dap; (void)cfg; (void)addr; (void)len; (void)seed; (void)crc_out;
    return PEX_ENOTSUP;
#else
    if (!dap || !cfg || !crc_out) { return PEX_EINVAL; }
    if (!SWD_FLASHER_STUB_ENABLED(dap)) { return PEX_ENOTSUP; }
    if (s_rp.prepped) {
        int rc = rp2_flash_finish(dap, NULL);
        if (rc < 0) { return rc; }
    }
    return cm_run_crc32_stub(dap, RP2_STUB_ADDR, cfg->stack_top, addr, len, seed, crc_out);
#endif
}

int rp2_chip_erase(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg) {
    swd_target_info_t info;
    int rc = rp2_probe(dap, &info, cfg);
    if (rc < 0) { return rc; }
    rc = rp2_flash_prep(dap, &info, cfg);
    if (rc < 0) { return rc; }
    for (uint32_t off = 0; off < info.flash_size; off += 65536u) {
        rc = call_rom_fn(dap, s_rp.fn_erase, 4, off, 65536u, 65536u, 0xD8u, NULL, 2000u);
        if (rc < 0) { return rc; }
    }
    return rp2_flash_finish(dap, &info);
}

int rp2_reset(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg, int halt_after, int use_nreset) {
    if (!dap || !dap->connected || !cfg) { return PEX_ESTATE; }
    s_rp.prepped = 0;
    if (use_nreset || halt_after) {
        return cm_reset(dap, halt_after, use_nreset);
    }
    if (cfg->is_rp2350) {
        /* Clear POWMAN_CHIP_RESET.RESCUE_FLAG (WC bit 4) and DOUBLE_TAP (bit 0) with
         * POWMAN password (0x5AFE0000) so BootROM boots flash instead of parking in rescue wfi
         * after any earlier RP-AP rescue reset (watchdog PSM reset does not clear RESCUE_FLAG). */
        adiv5_mem_write32(dap, 0x4010002Cu, 0x5AFE0010u);
    }
    int rc = adiv5_mem_write32(dap, cfg->psm_wdsel_addr, cfg->psm_wdsel_val);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, cfg->wd_scr4_addr, 0u);
    if (rc < 0) { return rc; }
    if (cfg->is_rp2350) {
        /* Use a short (~3 ms) delayed watchdog countdown instead of instantaneous WD_TRIGGER:
         * on RP2350, WD_TRIGGER resets PSM (PROC_COLD/BUSFABRIC/AHB5-AP) mid-AP-write while
         * leaving the ADIv6 SW-DP un-reset, which can wedge the SW-DP in permanent WAIT.
         * Retiring the ENABLE write via RDBUFF 3 ms before PSM fires avoids that race completely. */
        adiv5_mem_write32(dap, cfg->wd_ctrl_addr, 0u);
        adiv5_mem_write32(dap, 0x40108034u, 12u);       /* TICKS_WATCHDOG_CYCLES = 12 (1 MHz) */
        adiv5_mem_write32(dap, 0x40108030u, 1u);        /* TICKS_WATCHDOG_CTRL = ENABLE */
        adiv5_mem_write32(dap, cfg->wd_ctrl_addr + 4u, 3000u); /* WATCHDOG_LOAD = 3 ms */
        rc = adiv5_mem_write32(dap, cfg->wd_ctrl_addr, (1u << 30)); /* ENABLE, PAUSE_DBG=0 */
        if (rc < 0) { return rc; }
        uint32_t dummy = 0;
        adiv5_dp_read(dap, ADIV5_DP_RDBUFF, &dummy);
        spin_ms(25u);
        return PEX_OK;
    }
    return adiv5_mem_write32(dap, cfg->wd_ctrl_addr, RP2_WD_TRIGGER);
}

int rp2_fill_lfs_stub(adiv5_ctx_t *dap, const swd_target_info_t *info, const rp2_chip_cfg_t *cfg,
                      cm_lfs_mbox_t *mb, uint32_t *stack_out) {
    if (!dap || !cfg || !mb || !stack_out) { return PEX_EINVAL; }
    if (!s_rp.looked_up) {
        int rc = rp2_flash_prep(dap, info, cfg);
        if (rc < 0) { return rc; }
    }
    if (s_rp.prepped) {
        int rc = rp2_flash_finish(dap, info);
        if (rc < 0) { return rc; }
    }
    mb->target_type = CM_LFS_TGT_RP2;
    mb->flash_base = 0x10000000u;
    mb->rp2_fn[0] = s_rp.fn_connect_flash;
    mb->rp2_fn[1] = s_rp.fn_exit_xip;
    mb->rp2_fn[2] = s_rp.fn_erase;
    mb->rp2_fn[3] = s_rp.fn_prog;
    mb->rp2_fn[4] = s_rp.fn_flush;
    mb->rp2_fn[5] = s_rp.fn_enter_xip;
    *stack_out = cfg->stack_top;
    return PEX_OK;
}

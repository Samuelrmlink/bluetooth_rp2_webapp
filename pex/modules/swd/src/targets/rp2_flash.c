#include "pex.h"
#include "cm_debug.h"
#include "rp2_flash.h"

#define RP2_SYSINFO_CHIP_ID    0x40000000u
#define RP2_WD_TRIGGER         (1u << 31)
#define RP2_NVIC_ICER0         0xE000E180u
#define RP2_NVIC_ICER1         0xE000E184u

/* RP2040 clock boost registers (12 MHz XOSC -> 125 MHz PLL_SYS for fast XIP/stub execution) */
#define RP2040_CLOCKS_BASE     0x40008000u
#define RP2040_CLK_REF_CTRL    (RP2040_CLOCKS_BASE + 0x30u)
#define RP2040_CLK_REF_SEL     (RP2040_CLOCKS_BASE + 0x38u)
#define RP2040_CLK_SYS_CTRL    (RP2040_CLOCKS_BASE + 0x3Cu)
#define RP2040_CLK_SYS_DIV     (RP2040_CLOCKS_BASE + 0x40u)
#define RP2040_CLK_SYS_SEL     (RP2040_CLOCKS_BASE + 0x44u)
#define RP2040_RESETS_RESET    0x4000C000u
#define RP2040_RESETS_DONE     0x4000C008u
#define RP2040_RESET_PLL_SYS   (1u << 12)
#define RP2040_XOSC_CTRL       0x40024000u
#define RP2040_XOSC_STATUS     0x40024004u
#define RP2040_XOSC_STARTUP    0x4002400Cu
#define RP2040_PLL_SYS_CS      0x40028000u
#define RP2040_PLL_SYS_PWR     0x40028004u
#define RP2040_PLL_SYS_FBDIV   0x40028008u
#define RP2040_PLL_SYS_PRIM    0x4002800Cu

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

int rp2_probe(adiv5_ctx_t *dap, swd_target_info_t *info, const rp2_chip_cfg_t *cfg) {
    if (!dap || !info || !cfg) { return PEX_EINVAL; }
    memset(info, 0, sizeof *info);
    memset(&s_rp, 0, sizeof s_rp);

    uint32_t chip_id = 0;
    int rc = adiv5_mem_read32(dap, RP2_SYSINFO_CHIP_ID, &chip_id);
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

static void rp2040_boost_clk(adiv5_ctx_t *dap, const rp2_chip_cfg_t *cfg) {
    if (!dap || !cfg || cfg->is_rp2350 || !SWD_FLASHER_STUB_ENABLED(dap)) { return; }
    uint32_t sys_ctrl = 0;
    if (adiv5_mem_read32(dap, RP2040_CLK_SYS_CTRL, &sys_ctrl) < 0) { return; }
    if ((sys_ctrl & 1u) != 0u) {
        uint32_t cs = 0, pwr = 0;
        if (adiv5_mem_read32(dap, RP2040_PLL_SYS_CS, &cs) == PEX_OK &&
            adiv5_mem_read32(dap, RP2040_PLL_SYS_PWR, &pwr) == PEX_OK &&
            (cs & (1u << 31)) && (pwr == 0x04u)) {
            return; /* already running cleanly on locked integer-mode PLL_SYS */
        }
        /* Switch CLK_SYS safely back to clk_ref before reconfiguring PLL_SYS */
        adiv5_mem_write32(dap, RP2040_CLK_SYS_CTRL, 0u);
        uint32_t t0 = pex_ms();
        for (;;) {
            uint32_t sel = 0;
            if (adiv5_mem_read32(dap, RP2040_CLK_SYS_SEL, &sel) == PEX_OK && (sel & 1u)) { break; }
            if ((uint32_t)(pex_ms() - t0) > 10u) { return; }
        }
    }
    /* Enable 12 MHz XOSC; skip cleanly if register doesn't respond (e.g. simulator) */
    adiv5_mem_write32(dap, RP2040_XOSC_STARTUP, 47u);
    adiv5_mem_write32(dap, RP2040_XOSC_CTRL, (0xFABu << 12) | 0xAA0u);
    uint32_t chk = 0;
    if (adiv5_mem_read32(dap, RP2040_XOSC_CTRL, &chk) < 0 || chk == 0u) { return; }
    uint32_t t0 = pex_ms();
    for (;;) {
        uint32_t st = 0;
        if (adiv5_mem_read32(dap, RP2040_XOSC_STATUS, &st) == PEX_OK && (st & (1u << 31))) { break; }
        if ((uint32_t)(pex_ms() - t0) > 20u) { return; }
    }
    /* Release PLL_SYS from reset */
    uint32_t rst = 0;
    if (adiv5_mem_read32(dap, RP2040_RESETS_RESET, &rst) < 0) { return; }
    adiv5_mem_write32(dap, RP2040_RESETS_RESET, rst & ~RP2040_RESET_PLL_SYS);
    t0 = pex_ms();
    for (;;) {
        uint32_t dn = 0;
        if (adiv5_mem_read32(dap, RP2040_RESETS_DONE, &dn) == PEX_OK && (dn & RP2040_RESET_PLL_SYS)) { break; }
        if ((uint32_t)(pex_ms() - t0) > 10u) { return; }
    }
    /* Configure integer-mode PLL_SYS (keep DSMPD=1): 12 MHz * 125 / (6 * 2) = 125 MHz */
    adiv5_mem_write32(dap, RP2040_PLL_SYS_PWR, 0x2Du);
    adiv5_mem_write32(dap, RP2040_PLL_SYS_CS, 1u);
    adiv5_mem_write32(dap, RP2040_PLL_SYS_FBDIV, 125u);
    adiv5_mem_write32(dap, RP2040_PLL_SYS_PWR, 0x0Cu); /* VCO + main on, POSTDIVPD=1, DSMPD=1 */
    t0 = pex_ms();
    for (;;) {
        uint32_t cs = 0;
        if (adiv5_mem_read32(dap, RP2040_PLL_SYS_CS, &cs) == PEX_OK && (cs & (1u << 31))) { break; }
        if ((uint32_t)(pex_ms() - t0) > 10u) { return; }
    }
    adiv5_mem_write32(dap, RP2040_PLL_SYS_PRIM, (6u << 16) | (2u << 12));
    adiv5_mem_write32(dap, RP2040_PLL_SYS_PWR, 0x04u); /* postdiv on, keep DSMPD=1 */
    /* Switch CLK_REF -> XOSC (12 MHz) and CLK_SYS -> PLL_SYS (125 MHz) via glitchless muxes */
    adiv5_mem_write32(dap, RP2040_CLK_REF_CTRL, 2u);
    t0 = pex_ms();
    for (;;) {
        uint32_t sel = 0;
        if (adiv5_mem_read32(dap, RP2040_CLK_REF_SEL, &sel) == PEX_OK && (sel & (1u << 2))) { break; }
        if ((uint32_t)(pex_ms() - t0) > 10u) { break; }
    }
    adiv5_mem_write32(dap, RP2040_CLK_SYS_DIV, 0x00000100u);
    adiv5_mem_write32(dap, RP2040_CLK_SYS_CTRL, 0u); /* ensure AUXSRC=0 while SRC=0 */
    adiv5_mem_write32(dap, RP2040_CLK_SYS_CTRL, 1u);
    t0 = pex_ms();
    for (;;) {
        uint32_t sel = 0;
        if (adiv5_mem_read32(dap, RP2040_CLK_SYS_SEL, &sel) == PEX_OK && (sel & (1u << 1))) { break; }
        if ((uint32_t)(pex_ms() - t0) > 10u) { break; }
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
    rp2040_boost_clk(dap, cfg);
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
                call_rom_fn(dap, s_rp.fn_state_reset, 1, 0x01u, 0u, 0u, 0u, NULL, 100u);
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
    rp2040_boost_clk(dap, cfg);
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
    int rc = adiv5_mem_write32(dap, cfg->psm_wdsel_addr, cfg->psm_wdsel_val);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, cfg->wd_scr4_addr, 0u);
    if (rc < 0) { return rc; }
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

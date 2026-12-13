#include "pex.h"
#include "cm_debug.h"
#include "rp2_flash.h"

#define RP2_SYSINFO_CHIP_ID    0x40000000u
#define RP2_WD_TRIGGER         (1u << 31)
#define RP2_NVIC_ICER0         0xE000E180u
#define RP2_NVIC_ICER1         0xE000E184u

#define RP2_ROM_FUNC_TABLE     0x00000014u
#define RP2040_ROM_LOOKUP      0x00000018u
#define RP2350_ROM_LOOKUP      0x00000016u
#define RP2350_FLAG_ARM_SEC    0x0004u
#define ROM_CODE(c1, c2)       ((uint32_t)(uint8_t)(c1) | ((uint32_t)(uint8_t)(c2) << 8))

/* SRAM scratch layout used only while Core 0 is halted for BootROM flash ops */
#define RP2_STUB_ADDR          0x20000000u
#define RP2_DATA_BUF           0x20000100u
#define RP2_MAX_PROG           512u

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

static int wait_halt(adiv5_ctx_t *dap, uint32_t timeout_ms) {
    uint32_t t0 = pex_ms();
    for (;;) {
        uint32_t dh = 0;
        int rc = adiv5_mem_read32(dap, CM_DHCSR, &dh);
        if (rc == PEX_OK && (dh & CM_DHCSR_S_HALT)) { return PEX_OK; }
        if (rc < 0 && rc != PEX_EAGAIN) { return rc; }
        if ((uint32_t)(pex_ms() - t0) >= timeout_ms) { return PEX_EAGAIN; }
    }
}

/* Execute a BootROM Thumb function via the 2-instruction trampoline at RP2_STUB_ADDR:
 *   blx r4   (0x47a0)
 *   bkpt #0  (0xbe00)
 *   b .      (0xe7fe)
 */
static int call_rom_fn(adiv5_ctx_t *dap, uint32_t fn, int nargs,
                       uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                       uint32_t *r0_out, uint32_t timeout_ms) {
    if (!fn) { return PEX_ENOTSUP; }
    int rc;
    if (nargs >= 1 && (rc = cm_reg_write(dap, 0u, r0)) < 0) { return rc; }
    if (nargs >= 2 && (rc = cm_reg_write(dap, 1u, r1)) < 0) { return rc; }
    if (nargs >= 3 && (rc = cm_reg_write(dap, 2u, r2)) < 0) { return rc; }
    if (nargs >= 4 && (rc = cm_reg_write(dap, 3u, r3)) < 0) { return rc; }
    if ((rc = cm_reg_write(dap, 4u, fn | 1u)) < 0) { return rc; }
    if ((rc = cm_reg_write(dap, 13u, s_rp.stack_top)) < 0) { return rc; }
    if ((rc = cm_reg_write(dap, 15u, RP2_STUB_ADDR)) < 0) { return rc; }
    if ((rc = cm_reg_write(dap, 16u, 0x01000000u)) < 0) { return rc; }
    if ((rc = adiv5_mem_write32(dap, CM_DHCSR, CM_DHCSR_DBGKEY | CM_DHCSR_C_DEBUGEN)) < 0) {
        return rc;
    }
    if ((rc = wait_halt(dap, timeout_ms)) < 0) { return rc; }
    if (r0_out) {
        if ((rc = cm_reg_read(dap, 0u, r0_out)) < 0) { return rc; }
    }
    return PEX_OK;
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
    info->page_size = RP2_MAX_PROG;
    info->sector_size = 4096u;
    info->locked = 0;
    return PEX_OK;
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
    adiv5_mem_write32(dap, RP2_NVIC_ICER0, 0xFFFFFFFFu);
    if (cfg->is_rp2350) { adiv5_mem_write32(dap, RP2_NVIC_ICER1, 0xFFFFFFFFu); }

    static const uint32_t stub[2] = { 0xBE0047A0u, 0xBF00E7FEu };
    if ((rc = adiv5_mem_write_words(dap, RP2_STUB_ADDR, stub, 2u)) < 0) { return rc; }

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
    return call_rom_fn(dap, s_rp.fn_prog, 3, off, RP2_DATA_BUF, prog_len, 0u, NULL, 150u);
}

int rp2_flash_finish(adiv5_ctx_t *dap, const swd_target_info_t *info) {
    (void)info;
    if (!s_rp.prepped) { return PEX_OK; }
    s_rp.prepped = 0;
    int rc = call_rom_fn(dap, s_rp.fn_flush, 0, 0u, 0u, 0u, 0u, NULL, 100u);
    if (rc < 0) { return rc; }
    return call_rom_fn(dap, s_rp.fn_enter_xip, 0, 0u, 0u, 0u, 0u, NULL, 100u);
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

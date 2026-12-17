#include "pex.h"
#include "adiv5.h"
#ifdef CONFIG_SWD_TARGET_RP2350
#include "rv_debug.h"
#endif

#define SWD_WAIT_RETRIES 256

static void spin_ms(uint32_t ms) {
    uint32_t t0 = pex_ms();
    for (uint32_t i = 0; i < 2000000u && (uint32_t)(pex_ms() - t0) < ms; i++) { }
}

const swd_phy_ops_t *swd_phy_select(const char *name) {
    if (!name || !name[0] || strcmp(name, "auto") == 0) {
#if defined(CONFIG_SWD_PHY_PIO) && !defined(SWD_NO_PIO)
        if (pex_has(PEX_GROUP_PIO)) { return &swd_phy_pio; }
#endif
#ifdef CONFIG_SWD_PHY_SPI
        if (pex_has(PEX_GROUP_GPIO)) { return &swd_phy_spi; }
#endif
#ifdef CONFIG_SWD_PHY_GPIO
        if (pex_has(PEX_GROUP_GPIO)) { return &swd_phy_gpio; }
#endif
        return NULL;
    }
#if defined(CONFIG_SWD_PHY_PIO) && !defined(SWD_NO_PIO)
    if (strcmp(name, "pio") == 0) { return &swd_phy_pio; }
#endif
#ifdef CONFIG_SWD_PHY_SPI
    if (strcmp(name, "spi") == 0) { return &swd_phy_spi; }
#endif
#ifdef CONFIG_SWD_PHY_GPIO
    if (strcmp(name, "gpio") == 0) { return &swd_phy_gpio; }
#endif
    return NULL;
}

int swd_phy_list_drivers(const char **out, int max) {
    int n = 0;
#if defined(CONFIG_SWD_PHY_PIO) && !defined(SWD_NO_PIO)
    if (pex_has(PEX_GROUP_PIO) && n < max) { out[n++] = "pio"; }
#endif
#ifdef CONFIG_SWD_PHY_SPI
    if (pex_has(PEX_GROUP_GPIO) && n < max) { out[n++] = "spi"; }
#endif
#ifdef CONFIG_SWD_PHY_GPIO
    if (pex_has(PEX_GROUP_GPIO) && n < max) { out[n++] = "gpio"; }
#endif
    return n;
}

static int xfer_retry(adiv5_ctx_t *ctx, int ap, int rnw, uint8_t addr, uint32_t *val) {
    uint8_t req = swd_make_req(ap, rnw, addr);
    uint8_t ack = 0;
    for (int i = 0; i < SWD_WAIT_RETRIES; i++) {
        int rc = ctx->phy->transfer(req, val, &ack);
        if (rc == PEX_OK) { return PEX_OK; }
        if (ack == SWD_ACK_WAIT) { continue; }
        if (ack == SWD_ACK_FAULT) {
            /* Clear sticky fault flags via DP ABORT */
            uint32_t ab = ADIV5_ABORT_ALL;
            uint8_t ab_req = swd_make_req(0, 0, ADIV5_DP_ABORT);
            uint8_t ab_ack = 0;
            ctx->phy->transfer(ab_req, &ab, &ab_ack);
            return PEX_EIO;
        }
        return rc < 0 ? rc : PEX_EIO;
    }
    /* Stuck in WAIT -> abort active DAP transaction */
    uint32_t ab = ADIV5_ABORT_DAPABORT | ADIV5_ABORT_ALL;
    uint8_t ab_req = swd_make_req(0, 0, ADIV5_DP_ABORT);
    uint8_t ab_ack = 0;
    ctx->phy->transfer(ab_req, &ab, &ab_ack);
    return PEX_EAGAIN;
}

int adiv5_dp_read(adiv5_ctx_t *ctx, uint8_t addr, uint32_t *out) {
    return xfer_retry(ctx, 0, 1, addr, out);
}

int adiv5_dp_write(adiv5_ctx_t *ctx, uint8_t addr, uint32_t val) {
    return xfer_retry(ctx, 0, 0, addr, &val);
}

static int set_select(adiv5_ctx_t *ctx, uint8_t apsel, uint8_t reg) {
    uint32_t sel = ctx->is_adiv6
        ? (ctx->ap_base + 0xD00u + (uint32_t)(reg & 0xF0u))
        : (((uint32_t)apsel << 24) | ((uint32_t)(reg & 0xF0u)));
    if (sel == ctx->select_cache) { return PEX_OK; }
    int rc = adiv5_dp_write(ctx, ADIV5_DP_SELECT, sel);
    if (rc == PEX_OK) { ctx->select_cache = sel; }
    return rc;
}

int adiv5_ap_read(adiv5_ctx_t *ctx, uint8_t apsel, uint8_t reg, uint32_t *out) {
    int rc = set_select(ctx, apsel, reg);
    if (rc < 0) { return rc; }
    uint32_t dummy = 0;
    rc = xfer_retry(ctx, 1, 1, (uint8_t)(reg & 0x0Cu), &dummy);
    if (rc < 0) { return rc; }
    return adiv5_dp_read(ctx, ADIV5_DP_RDBUFF, out);
}

int adiv5_ap_write(adiv5_ctx_t *ctx, uint8_t apsel, uint8_t reg, uint32_t val) {
    int rc = set_select(ctx, apsel, reg);
    if (rc < 0) { return rc; }
    return xfer_retry(ctx, 1, 0, (uint8_t)(reg & 0x0Cu), &val);
}

int adiv5_connect_target(adiv5_ctx_t *ctx, const swd_phy_ops_t *phy,
                         uint32_t targetsel, uint8_t dormant, uint32_t ap_base) {
    if (!ctx || !phy) { return PEX_EINVAL; }
    memset(ctx, 0, sizeof *ctx);
    ctx->phy = phy;
    ctx->targetsel = targetsel;
    ctx->ap_base = ap_base;
    ctx->select_cache = 0xFFFFFFFFu;
    ctx->csw_cur = 0xFFFFFFFFu;

    int rc;
    if (dormant || targetsel != 0u) {
        /* ADIv5.2 / ADIv6 Dormant-to-SWD wake sequence (+ optional multi-drop TARGETSEL) */
        static const uint32_t alert[4] = {
            0x6209F392u, 0x86852D95u, 0xE3DDAFE9u, 0x19BC0EA2u
        };
        if ((rc = phy->swd_seq(0xFFFFFFFFu, 8)) < 0) { return rc; }
        for (int i = 0; i < 4; i++) {
            if ((rc = phy->swd_seq(alert[i], 32)) < 0) { return rc; }
        }
        if ((rc = phy->swd_seq(0x0u, 4)) < 0) { return rc; }
        if ((rc = phy->swd_seq(0x1Au, 8)) < 0) { return rc; }
        if ((rc = phy->line_reset()) < 0) { return rc; }
        if (targetsel != 0u) {
            if (!phy->write_noack) { return PEX_ENOTSUP; }
            if ((rc = phy->write_noack(swd_make_req(0, 0, ADIV5_DP_TARGETSEL), targetsel)) < 0) {
                return rc;
            }
        }
    } else {
        /* JTAG-to-SWD switch sequence (ADIv5.1): >=50 ones, 0xE79E LSB-first, line reset + idle */
        rc = phy->swd_seq(0xFFFFFFFFu, 32);
        if (rc < 0) { return rc; }
        rc = phy->swd_seq(0xFFFFFFFFu, 24);
        if (rc < 0) { return rc; }
        rc = phy->swd_seq(0xE79Eu, 16);
        if (rc < 0) { return rc; }
        rc = phy->line_reset();
        if (rc < 0) { return rc; }
    }

    rc = adiv5_dp_read(ctx, ADIV5_DP_DPIDR, &ctx->dpidr);
    if (rc < 0) { return rc; }
    if (ctx->dpidr == 0u || ctx->dpidr == 0xFFFFFFFFu) { return PEX_ENOTSUP; }
    if (((ctx->dpidr >> 12) & 0xFu) == 3u || ap_base != 0u) {
        ctx->is_adiv6 = 1u;
        if (ctx->ap_base == 0u) { ctx->ap_base = 0x2000u; }
    }

    rc = adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_ALL);
    if (rc < 0) { return rc; }

    /* Try to zero DP_SELECT (DPBANKSEL=0); if an earlier AP write was mid-flight across
     * reset, DP_SELECT may return WAIT — fall through to CTRL_STAT/abort recovery. */
    uint32_t cs = 0;
    adiv5_dp_read(ctx, ADIV5_DP_CTRL_STAT, &cs);
    rc = adiv5_dp_write(ctx, ADIV5_DP_SELECT, 0u);
    if (rc < 0 && !ctx->is_adiv6) {
        ctx->ap_idr = cs;
        return rc;
    }
    ctx->select_cache = ctx->is_adiv6 ? 0xFFFFFFFFu : 0u;

    uint32_t want = ADIV5_CS_CDBGPWRUPREQ | ADIV5_CS_CSYSPWRUPREQ;
    rc = adiv5_dp_write(ctx, ADIV5_DP_CTRL_STAT, want);
    if (rc == PEX_EAGAIN && ctx->is_adiv6 && ctx->dpidr == 0x4C013477u) {
        /* Release any lingering RP-AP RESCUE_RESTART or stalled AP before retrying CTRL_STAT */
        adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_DAPABORT | ADIV5_ABORT_ALL);
        adiv5_dp_write(ctx, ADIV5_DP_SELECT, 0x00080000u);
        uint32_t v0 = 0u;
        xfer_retry(ctx, 1, 0, 0x00u, &v0);
        spin_ms(5u);
        adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_ALL);
        adiv5_dp_write(ctx, ADIV5_DP_SELECT, 0u);
        rc = adiv5_dp_write(ctx, ADIV5_DP_CTRL_STAT, want);
    }
    if (rc < 0) {
        adiv5_dp_read(ctx, ADIV5_DP_CTRL_STAT, &ctx->ap_idr);
        return rc;
    }

    uint32_t ack_mask = ADIV5_CS_CDBGPWRUPACK | ADIV5_CS_CSYSPWRUPACK;
    for (int i = 0; i < 200; i++) {
        rc = adiv5_dp_read(ctx, ADIV5_DP_CTRL_STAT, &cs);
        if (rc < 0) { return rc; }
        if ((cs & ack_mask) == ack_mask) { break; }
    }
    if ((cs & ack_mask) != ack_mask) { return PEX_EIO; }

    rc = adiv5_ap_read(ctx, 0, ADIV5_AP_IDR, &ctx->ap_idr);
    uint32_t csw = 0;
    int csw_rc = (rc == PEX_OK) ? adiv5_ap_read(ctx, 0, ADIV5_AP_CSW, &csw) : rc;
#ifdef CONFIG_SWD_TARGET_RP2350
    /* On RP2350, Core 0's AHB5-AP (0x2000) is disabled (CSW.DeviceEn bit 6 == 0, or
     * IDR fails/reads 0) whenever Core 0 is switched to Hazard3 RISC-V mode. Probe
     * the RISC-V Debug Module (APB-AP 0xA000) + SBA before considering rescue reset. */
    if (ctx->is_adiv6 && ctx->dpidr == 0x4C013477u &&
        (rc < 0 || ctx->ap_idr == 0u || ctx->ap_idr == 0xFFFFFFFFu ||
         csw_rc < 0 || (csw != 0u && (csw & 0x40u) == 0u))) {
        adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_DAPABORT | ADIV5_ABORT_ALL);
        int rrc = rv_dm_init(ctx);
        if (rrc == PEX_OK) {
            ctx->connected = 1u;
            uint32_t dmst = 0, arch_st = 0;
            rv_dm_read(ctx, RV_DM_DMSTATUS, &dmst);
            int arc = rv_sba_read32(ctx, 0x4012015Cu, &arch_st);
            if ((arc == PEX_OK && (arch_st & 1u) != 0u) || !(dmst & RV_DMST_ALLUNAVAIL)) {
                ctx->rv_active = 1u;
                ctx->use_sba = (arc == PEX_OK) ? 1u : 0u;
                return PEX_OK;
            }
            ctx->connected = 0u;
        }
    }
#endif
    if (rc == PEX_EAGAIN && ctx->is_adiv6 && ctx->dpidr == 0x4C013477u) {
        /* RP2350 AHB5-AP stuck in WAIT and not in Hazard3 mode (e.g. frozen CLK_SYS):
         * trigger RP-AP Rescue Reset (always retry v0=0 so RESCUE_RESTART is released). */
        adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_DAPABORT | ADIV5_ABORT_ALL);
        adiv5_dp_write(ctx, ADIV5_DP_SELECT, 0x00080000u);
        ctx->select_cache = 0x00080000u;
        uint32_t v1 = 0x80000000u, v0 = 0u;
        xfer_retry(ctx, 1, 0, 0x00u, &v1);
        spin_ms(5u);
        xfer_retry(ctx, 1, 0, 0x00u, &v0);
        spin_ms(25u);
        ctx->phy->line_reset();
        adiv5_dp_read(ctx, ADIV5_DP_DPIDR, &ctx->dpidr);
        adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_DAPABORT | ADIV5_ABORT_ALL);
        adiv5_dp_write(ctx, ADIV5_DP_SELECT, 0u);
        ctx->select_cache = 0xFFFFFFFFu;
        adiv5_dp_write(ctx, ADIV5_DP_CTRL_STAT, want);
        for (int i = 0; i < 200; i++) {
            if (adiv5_dp_read(ctx, ADIV5_DP_CTRL_STAT, &cs) == PEX_OK && (cs & ack_mask) == ack_mask) {
                break;
            }
        }
        rc = adiv5_ap_read(ctx, 0, ADIV5_AP_IDR, &ctx->ap_idr);
        csw_rc = (rc == PEX_OK) ? adiv5_ap_read(ctx, 0, ADIV5_AP_CSW, &csw) : rc;
    }
    if (rc < 0) { return rc; }

    /* Preserve device-specific CSW bits (Prot/Cache/DbgSwEnable) from initial CSW.
     * Clear bit 30 (AHB5-AP SProt/HNONSEC; RES0 on AHB3-AP) so Cortex-M33 debug
     * transfers (RP2350, EFR32 Series 2) execute with Secure privilege instead of
     * tripping TrustZone/ACCESSCTRL faults. */
    if (csw_rc == PEX_OK && csw != 0u) {
        ctx->csw_base = csw & ~(ADIV5_CSW_SIZE_MASK | ADIV5_CSW_ADDRINC_MASK | (1u << 30));
        if (ctx->is_adiv6) {
            ctx->csw_base |= 0x23000000u; /* MasterType=1, HProt=Priv+Data */
        }
    } else {
        ctx->csw_base = ADIV5_CSW_PROT_DEFAULT;
    }
    ctx->connected = 1;
    return PEX_OK;
}

#ifdef CONFIG_SWD_TARGET_RP2350
/* Trigger RP2350 RP-AP (0x00080000) RESCUE_RESTART: resets the switched core into ARM
 * Cortex-M33 BootROM rescue loop (sets POWMAN_CHIP_RESET.RESCUE_FLAG so BootROM does not
 * scan flash or auto-switch to Hazard3), then re-syncs SW-DP and Secure AHB5-AP CSW. */
int adiv5_rp2350_rescue(adiv5_ctx_t *ctx) {
    if (!ctx || !ctx->phy || !ctx->is_adiv6) { return PEX_ENOTSUP; }
    adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_DAPABORT | ADIV5_ABORT_ALL);
    adiv5_dp_write(ctx, ADIV5_DP_SELECT, 0x00080000u);
    ctx->select_cache = 0x00080000u;
    uint32_t v1 = 0x80000000u, v0 = 0u;
    xfer_retry(ctx, 1, 0, 0x00u, &v1);
    spin_ms(5u);
    xfer_retry(ctx, 1, 0, 0x00u, &v0);
    spin_ms(25u);

    ctx->phy->line_reset();
    adiv5_dp_read(ctx, ADIV5_DP_DPIDR, &ctx->dpidr);
    adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_ALL);
    adiv5_dp_write(ctx, ADIV5_DP_SELECT, 0u);
    ctx->select_cache = 0xFFFFFFFFu;
    ctx->csw_cur = 0xFFFFFFFFu;
    ctx->rv_active = 0u;
    ctx->use_sba = 0u;

    uint32_t want = ADIV5_CS_CDBGPWRUPREQ | ADIV5_CS_CSYSPWRUPREQ;
    uint32_t ack_mask = ADIV5_CS_CDBGPWRUPACK | ADIV5_CS_CSYSPWRUPACK;
    uint32_t cs = 0;
    adiv5_dp_write(ctx, ADIV5_DP_CTRL_STAT, want);
    for (int i = 0; i < 200; i++) {
        if (adiv5_dp_read(ctx, ADIV5_DP_CTRL_STAT, &cs) == PEX_OK && (cs & ack_mask) == ack_mask) {
            break;
        }
    }
    int rc = adiv5_ap_read(ctx, 0, ADIV5_AP_IDR, &ctx->ap_idr);
    if (rc < 0) { return rc; }
    uint32_t csw = 0;
    if (adiv5_ap_read(ctx, 0, ADIV5_AP_CSW, &csw) == PEX_OK && csw != 0u) {
        ctx->csw_base = (csw & ~(ADIV5_CSW_SIZE_MASK | ADIV5_CSW_ADDRINC_MASK | (1u << 30))) | 0x23000000u;
    } else {
        ctx->csw_base = ADIV5_CSW_PROT_DEFAULT;
    }
    return PEX_OK;
}
#endif

int adiv5_connect(adiv5_ctx_t *ctx, const swd_phy_ops_t *phy) {
    return adiv5_connect_target(ctx, phy, 0u, 0u, 0u);
}

void adiv5_disconnect(adiv5_ctx_t *ctx) {
    if (!ctx) { return; }
    if (ctx->connected && ctx->phy) {
        adiv5_dp_write(ctx, ADIV5_DP_SELECT, 0u);
        adiv5_dp_write(ctx, ADIV5_DP_CTRL_STAT, 0u);
    }
    ctx->connected = 0;
}

static int ensure_csw(adiv5_ctx_t *ctx, uint32_t mode) {
    uint32_t csw = ctx->csw_base | mode;
    if (csw == ctx->csw_cur) { return PEX_OK; }
    int rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_CSW, csw);
    if (rc == PEX_OK) { ctx->csw_cur = csw; }
    return rc;
}

int adiv5_mem_read32(adiv5_ctx_t *ctx, uint32_t addr, uint32_t *out) {
    if (!ctx || !ctx->connected || !out) { return PEX_ESTATE; }
#ifdef CONFIG_SWD_TARGET_RP2350
    if (ctx->use_sba) { return rv_sba_read32(ctx, addr, out); }
#endif
    int rc = ensure_csw(ctx, ADIV5_CSW_SIZE_32 | ADIV5_CSW_ADDRINC_OFF);
    if (rc < 0) { return rc; }
    rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_TAR, addr);
    if (rc < 0) { return rc; }
    return adiv5_ap_read(ctx, ctx->ap_sel, ADIV5_AP_DRW, out);
}

int adiv5_mem_write32(adiv5_ctx_t *ctx, uint32_t addr, uint32_t val) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
#ifdef CONFIG_SWD_TARGET_RP2350
    if (ctx->use_sba) { return rv_sba_write32(ctx, addr, val); }
#endif
    int rc = ensure_csw(ctx, ADIV5_CSW_SIZE_32 | ADIV5_CSW_ADDRINC_OFF);
    if (rc < 0) { return rc; }
    rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_TAR, addr);
    if (rc < 0) { return rc; }
    return adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_DRW, val);
}

int adiv5_mem_read16(adiv5_ctx_t *ctx, uint32_t addr, uint16_t *out) {
    if (!ctx || !ctx->connected || !out) { return PEX_ESTATE; }
#ifdef CONFIG_SWD_TARGET_RP2350
    if (ctx->use_sba) { return rv_sba_read16(ctx, addr, out); }
#endif
    int rc = ensure_csw(ctx, ADIV5_CSW_SIZE_16 | ADIV5_CSW_ADDRINC_OFF);
    if (rc < 0) { return rc; }
    rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_TAR, addr);
    if (rc < 0) { return rc; }
    uint32_t v = 0;
    rc = adiv5_ap_read(ctx, ctx->ap_sel, ADIV5_AP_DRW, &v);
    if (rc < 0) { return rc; }
    *out = (uint16_t)(v >> ((addr & 2u) * 8u));
    return PEX_OK;
}

int adiv5_mem_write16(adiv5_ctx_t *ctx, uint32_t addr, uint16_t val) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
#ifdef CONFIG_SWD_TARGET_RP2350
    if (ctx->use_sba) { return rv_sba_write16(ctx, addr, val); }
#endif
    int rc = ensure_csw(ctx, ADIV5_CSW_SIZE_16 | ADIV5_CSW_ADDRINC_OFF);
    if (rc < 0) { return rc; }
    rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_TAR, addr);
    if (rc < 0) { return rc; }
    uint32_t lane = (uint32_t)val << ((addr & 2u) * 8u);
    return adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_DRW, lane);
}

int adiv5_mem_read8(adiv5_ctx_t *ctx, uint32_t addr, uint8_t *out) {
    if (!ctx || !ctx->connected || !out) { return PEX_ESTATE; }
#ifdef CONFIG_SWD_TARGET_RP2350
    if (ctx->use_sba) { return rv_sba_read8(ctx, addr, out); }
#endif
    int rc = ensure_csw(ctx, ADIV5_CSW_SIZE_8 | ADIV5_CSW_ADDRINC_OFF);
    if (rc < 0) { return rc; }
    rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_TAR, addr);
    if (rc < 0) { return rc; }
    uint32_t v = 0;
    rc = adiv5_ap_read(ctx, ctx->ap_sel, ADIV5_AP_DRW, &v);
    if (rc < 0) { return rc; }
    *out = (uint8_t)(v >> ((addr & 3u) * 8u));
    return PEX_OK;
}

int adiv5_mem_write8(adiv5_ctx_t *ctx, uint32_t addr, uint8_t val) {
    if (!ctx || !ctx->connected) { return PEX_ESTATE; }
#ifdef CONFIG_SWD_TARGET_RP2350
    if (ctx->use_sba) { return rv_sba_write8(ctx, addr, val); }
#endif
    int rc = ensure_csw(ctx, ADIV5_CSW_SIZE_8 | ADIV5_CSW_ADDRINC_OFF);
    if (rc < 0) { return rc; }
    rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_TAR, addr);
    if (rc < 0) { return rc; }
    uint32_t lane = (uint32_t)val << ((addr & 3u) * 8u);
    return adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_DRW, lane);
}

int adiv5_mem_read_words(adiv5_ctx_t *ctx, uint32_t addr, uint32_t *dst, uint32_t nwords) {
    if (!ctx || !ctx->connected || (nwords && !dst)) { return PEX_ESTATE; }
    if (nwords == 0) { return PEX_OK; }
#ifdef CONFIG_SWD_TARGET_RP2350
    if (ctx->use_sba) { return rv_sba_read_words(ctx, addr, dst, nwords); }
#endif
    int rc = ensure_csw(ctx, ADIV5_CSW_SIZE_32 | ADIV5_CSW_ADDRINC_1);
    if (rc < 0) { return rc; }

    uint32_t done = 0;
    while (done < nwords) {
        /* ADIv5 TAR auto-increment is only guaranteed within a 1 KB (0x400) page */
        uint32_t cur_addr = addr + done * 4u;
        uint32_t room_bytes = 0x400u - (cur_addr & 0x3FFu);
        uint32_t chunk = room_bytes / 4u;
        if (chunk > nwords - done) { chunk = nwords - done; }
        if (chunk == 0) { chunk = 1; }

        rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_TAR, cur_addr);
        if (rc < 0) { return rc; }
        rc = set_select(ctx, ctx->ap_sel, ADIV5_AP_DRW);
        if (rc < 0) { return rc; }

        /* Pipelined AP reads: 1st read primes, reads 1..chunk-1 return previous, final RDBUFF */
        uint32_t val = 0;
        rc = xfer_retry(ctx, 1, 1, ADIV5_AP_DRW & 0x0Cu, &val);
        if (rc < 0) { return rc; }
        for (uint32_t i = 1; i < chunk; i++) {
            rc = xfer_retry(ctx, 1, 1, ADIV5_AP_DRW & 0x0Cu, &dst[done + i - 1u]);
            if (rc < 0) { return rc; }
        }
        rc = adiv5_dp_read(ctx, ADIV5_DP_RDBUFF, &dst[done + chunk - 1u]);
        if (rc < 0) { return rc; }
        done += chunk;
    }
    return PEX_OK;
}

int adiv5_mem_write_words(adiv5_ctx_t *ctx, uint32_t addr, const uint32_t *src, uint32_t nwords) {
    if (!ctx || !ctx->connected || (nwords && !src)) { return PEX_ESTATE; }
    if (nwords == 0) { return PEX_OK; }
#ifdef CONFIG_SWD_TARGET_RP2350
    if (ctx->use_sba) { return rv_sba_write_words(ctx, addr, src, nwords); }
#endif
    int rc = ensure_csw(ctx, ADIV5_CSW_SIZE_32 | ADIV5_CSW_ADDRINC_1);
    if (rc < 0) { return rc; }

    int burst_unavail = 0;
    uint32_t done = 0;
    while (done < nwords) {
        uint32_t cur_addr = addr + done * 4u;
        uint32_t room_bytes = 0x400u - (cur_addr & 0x3FFu);
        uint32_t chunk = room_bytes / 4u;
        if (chunk > nwords - done) { chunk = nwords - done; }
        if (chunk == 0) { chunk = 1; }

        rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_TAR, cur_addr);
        if (rc < 0) { return rc; }
        rc = set_select(ctx, ctx->ap_sel, ADIV5_AP_DRW);
        if (rc < 0) { return rc; }

        if (ctx->phy->write_burst && !burst_unavail && chunk >= 4u) {
            uint32_t cs_norm = ADIV5_CS_CDBGPWRUPREQ | ADIV5_CS_CSYSPWRUPREQ;
            int orun_rc = adiv5_dp_write(ctx, ADIV5_DP_CTRL_STAT, cs_norm | ADIV5_CS_ORUNDETECT);
            int ab_rc = (orun_rc == PEX_OK)
                ? adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_ALL)
                : orun_rc;
            if (orun_rc == PEX_OK && ab_rc == PEX_OK) {
                uint8_t req = swd_make_req(1, 0, ADIV5_AP_DRW & 0x0Cu);
                int brc = ctx->phy->write_burst(req, src + done, chunk);
                if (brc == PEX_ENOTSUP) { burst_unavail = 1; }
                uint32_t cs = 0;
                int rd_rc = adiv5_dp_read(ctx, ADIV5_DP_CTRL_STAT, &cs);
                uint32_t sticky = cs & (ADIV5_CS_STICKYORUN | ADIV5_CS_STICKYERR | ADIV5_CS_WDATAERR);
                if (brc < 0 || rd_rc < 0 || sticky != 0u) {
                    /* Clear sticky error flags before clearing ORUNDETECT so DP_CTRL_STAT
                     * write does not receive ACK_FAULT on ARM SW-DP. */
                    adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_ALL);
                    adiv5_dp_write(ctx, ADIV5_DP_CTRL_STAT, cs_norm);
                    rc = adiv5_ap_write(ctx, ctx->ap_sel, ADIV5_AP_TAR, cur_addr);
                    if (rc < 0) { return rc; }
                    rc = set_select(ctx, ctx->ap_sel, ADIV5_AP_DRW);
                    if (rc < 0) { return rc; }
                } else {
                    int cl_rc = adiv5_dp_write(ctx, ADIV5_DP_CTRL_STAT, cs_norm);
                    if (cl_rc < 0) { return cl_rc; }
                    done += chunk;
                    continue;
                }
            } else if (orun_rc == PEX_OK) {
                adiv5_dp_write(ctx, ADIV5_DP_ABORT, ADIV5_ABORT_ALL);
                adiv5_dp_write(ctx, ADIV5_DP_CTRL_STAT, cs_norm);
            }
        }

        for (uint32_t i = 0; i < chunk; i++) {
            uint32_t w = src[done + i];
            rc = xfer_retry(ctx, 1, 0, ADIV5_AP_DRW & 0x0Cu, &w);
            if (rc < 0) { return rc; }
        }
        done += chunk;
    }
    return PEX_OK;
}

int adiv5_mem_read(adiv5_ctx_t *ctx, uint32_t addr, void *dst, uint32_t len) {
    uint8_t *p = (uint8_t *)dst;
    while (len > 0 && (addr & 3u) != 0) {
        int rc = adiv5_mem_read8(ctx, addr, p);
        if (rc < 0) { return rc; }
        addr++; p++; len--;
    }
    uint32_t nwords = len / 4u;
    if (nwords > 0) {
        if (((uintptr_t)p & 3u) == 0) {
            int rc = adiv5_mem_read_words(ctx, addr, (uint32_t *)p, nwords);
            if (rc < 0) { return rc; }
            addr += nwords * 4u;
            p += nwords * 4u;
            len -= nwords * 4u;
        } else {
            while (len >= 4u) {
                uint32_t w = 0;
                int rc = adiv5_mem_read32(ctx, addr, &w);
                if (rc < 0) { return rc; }
                memcpy(p, &w, 4);
                addr += 4u; p += 4u; len -= 4u;
            }
        }
    }
    while (len > 0) {
        int rc = adiv5_mem_read8(ctx, addr, p);
        if (rc < 0) { return rc; }
        addr++; p++; len--;
    }
    return PEX_OK;
}

int adiv5_mem_write(adiv5_ctx_t *ctx, uint32_t addr, const void *src, uint32_t len) {
    const uint8_t *p = (const uint8_t *)src;
    while (len > 0 && (addr & 3u) != 0) {
        int rc = adiv5_mem_write8(ctx, addr, *p);
        if (rc < 0) { return rc; }
        addr++; p++; len--;
    }
    uint32_t nwords = len / 4u;
    if (nwords > 0) {
        if (((uintptr_t)p & 3u) == 0) {
            int rc = adiv5_mem_write_words(ctx, addr, (const uint32_t *)p, nwords);
            if (rc < 0) { return rc; }
            addr += nwords * 4u;
            p += nwords * 4u;
            len -= nwords * 4u;
        } else {
            while (len >= 4u) {
                uint32_t w = 0;
                memcpy(&w, p, 4);
                int rc = adiv5_mem_write32(ctx, addr, w);
                if (rc < 0) { return rc; }
                addr += 4u; p += 4u; len -= 4u;
            }
        }
    }
    while (len > 0) {
        int rc = adiv5_mem_write8(ctx, addr, *p);
        if (rc < 0) { return rc; }
        addr++; p++; len--;
    }
    return PEX_OK;
}

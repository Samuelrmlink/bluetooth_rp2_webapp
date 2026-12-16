#include "pex.h"
#include "cm_debug.h"
#include "efr32s2_flash.h"
#include "cm_stubs.h"

/* Silicon Labs Series 2 DEVINFO page */
#define EFR32_DEVINFO_BASE          0x0FE08000u
#define EFR32_DEVINFO_PART          (EFR32_DEVINFO_BASE + 0x004u)
#define EFR32_DEVINFO_MEMINFO       (EFR32_DEVINFO_BASE + 0x008u)
#define EFR32_DEVINFO_MSIZE         (EFR32_DEVINFO_BASE + 0x00Cu)

/* TrustZone Secure / Non-Secure peripheral aliases */
#define EFR32_CMU_S_BASE            0x40008000u
#define EFR32_CMU_NS_BASE           0x50008000u
#define EFR32_CMU_CLKEN1_SET        0x1068u
#define EFR32_CMU_CLKEN1_MSC        (1u << 17)

#define EFR32_MSC_S_BASE            0x40030000u
#define EFR32_MSC_NS_BASE           0x50030000u

/* MSC register offsets (Series 2) */
#define EFR32_MSC_IPVERSION         0x000u
#define EFR32_MSC_READCTRL          0x008u
#define EFR32_MSC_WRITECTRL         0x00Cu
#define EFR32_MSC_WRITECMD          0x010u
#define EFR32_MSC_ADDRB             0x014u
#define EFR32_MSC_WDATA             0x018u
#define EFR32_MSC_STATUS            0x01Cu
#define EFR32_MSC_LOCK              0x03Cu
#define EFR32_MSC_MISCLOCKWORD      0x040u

#define EFR32_MSC_WRITECTRL_WREN    (1u << 0)

#define EFR32_MSC_WRITECMD_ERASEPAGE  (1u << 1)
#define EFR32_MSC_WRITECMD_WRITEEND   (1u << 2)
#define EFR32_MSC_WRITECMD_ERASERANGE (1u << 8)
#define EFR32_MSC_WRITECMD_ERASEMAIN0 (1u << 12)

#define EFR32_MSC_STATUS_BUSY       (1u << 0)
#define EFR32_MSC_STATUS_LOCKED     (1u << 1)
#define EFR32_MSC_STATUS_INVADDR    (1u << 2)
#define EFR32_MSC_STATUS_WDATAREADY (1u << 3)
#define EFR32_MSC_STATUS_REGLOCK    (1u << 16)

#define EFR32_MSC_UNLOCK_CODE       0x1B71u
#define EFR32_MSC_PAGE_CHUNK        256u
#define EFR32_MSC_FAST_CHUNK        4096u
#define EFR32_MSC_BURST_MAX         2048u

#define EFR32_SRAM_BUF0_OFF         0x0200u
#define EFR32_SRAM_BUF1_OFF         0x1200u

typedef struct {
    uint32_t msc_base;
    uint32_t cmu_base;
} efr32_alias_t;

static const efr32_alias_t k_aliases[2] = {
    { EFR32_MSC_S_BASE,  EFR32_CMU_S_BASE  },
    { EFR32_MSC_NS_BASE, EFR32_CMU_NS_BASE },
};

static struct {
    uint32_t msc_base;
    uint32_t cmu_base;
    uint8_t  alias_known;
    uint8_t  prepped;
    uint8_t  stub_loaded;
    uint8_t  async_busy;
    uint8_t  async_staged;
    uint8_t  stage_buf;
    uint32_t stage_dst;
    uint32_t stage_nwords;
    uint32_t async_start_ms;
} s_msc;

static int msc_try_prep_alias(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg, const efr32_alias_t *al) {
    if (cfg->has_cmu_clken1) {
        if (adiv5_mem_write32(dap, al->cmu_base + EFR32_CMU_CLKEN1_SET, EFR32_CMU_CLKEN1_MSC) < 0) {
            return 0;
        }
    }
    uint32_t ipver = 0, status = 0;
    if (adiv5_mem_read32(dap, al->msc_base + EFR32_MSC_IPVERSION, &ipver) < 0) { return 0; }
    if (adiv5_mem_read32(dap, al->msc_base + EFR32_MSC_STATUS, &status) < 0) { return 0; }
    if (ipver == 0xFFFFFFFFu || status == 0xFFFFFFFFu) { return 0; }

    if (adiv5_mem_write32(dap, al->msc_base + EFR32_MSC_LOCK, EFR32_MSC_UNLOCK_CODE) < 0) { return 0; }
    if (adiv5_mem_write32(dap, al->msc_base + EFR32_MSC_WRITECTRL, EFR32_MSC_WRITECTRL_WREN) < 0) { return 0; }

    uint32_t wctrl = 0;
    if (adiv5_mem_read32(dap, al->msc_base + EFR32_MSC_WRITECTRL, &wctrl) < 0) { return 0; }
    return (wctrl & EFR32_MSC_WRITECTRL_WREN) != 0u;
}

static int msc_select_and_prep(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg) {
    efr32_alias_t order[2];
    if (s_msc.alias_known && s_msc.msc_base == EFR32_MSC_NS_BASE) {
        order[0] = k_aliases[1];
        order[1] = k_aliases[0];
    } else {
        order[0] = k_aliases[0];
        order[1] = k_aliases[1];
    }
    for (int i = 0; i < 2; i++) {
        if (msc_try_prep_alias(dap, cfg, &order[i])) {
            s_msc.msc_base = order[i].msc_base;
            s_msc.cmu_base = order[i].cmu_base;
            s_msc.alias_known = 1u;
            return PEX_OK;
        }
    }
    return PEX_EIO;
}

static int msc_wait_status(adiv5_ctx_t *dap, uint32_t msc_base, uint32_t mask,
                           uint32_t expect, uint32_t timeout_ms, int check_err) {
    uint32_t t0 = pex_ms();
    for (uint32_t i = 0; i < 200000u; i++) {
        uint32_t st = 0;
        int rc = adiv5_mem_read32(dap, msc_base + EFR32_MSC_STATUS, &st);
        if (rc < 0) { return rc; }
        if (check_err && (st & (EFR32_MSC_STATUS_LOCKED | EFR32_MSC_STATUS_INVADDR)) != 0u) {
            return PEX_EIO;
        }
        if ((st & mask) == expect) { return PEX_OK; }
        if ((uint32_t)(pex_ms() - t0) >= timeout_ms) { return PEX_EAGAIN; }
    }
    return PEX_EAGAIN;
}

int efr32s2_probe(adiv5_ctx_t *dap, swd_target_info_t *info, const efr32s2_cfg_t *cfg) {
    if (!dap || !info || !cfg) { return PEX_EINVAL; }
    if (!dap->connected) { return PEX_ESTATE; }
    memset(info, 0, sizeof *info);
    memset(&s_msc, 0, sizeof s_msc);
    s_msc.msc_base = EFR32_MSC_S_BASE;
    s_msc.cmu_base = EFR32_CMU_S_BASE;

    info->family      = cfg->family;
    info->flash_base  = cfg->flash_base;
    info->flash_size  = cfg->default_flash_size;
    info->ram_base    = cfg->ram_base;
    info->ram_size    = cfg->default_ram_size;
    info->page_size   = SWD_FLASHER_STUB_ENABLED(dap) ? EFR32_MSC_FAST_CHUNK : EFR32_MSC_PAGE_CHUNK;
    info->sector_size = cfg->sector_size;

    uint32_t part = 0;
    int rc = adiv5_mem_read32(dap, EFR32_DEVINFO_PART, &part);
    if (rc < 0 || part == 0u || part == 0xFFFFFFFFu) {
        info->id_reg = (rc == PEX_OK) ? part : 0u;
        info->locked = 1u;
        return PEX_OK;
    }
    info->id_reg = part;

    uint32_t meminfo = 0;
    if (adiv5_mem_read32(dap, EFR32_DEVINFO_MEMINFO, &meminfo) == PEX_OK &&
        meminfo != 0u && meminfo != 0xFFFFFFFFu) {
        uint32_t exp = meminfo & 0xFFu;
        if (exp <= 6u) {
            info->sector_size = 1024u << exp;
        }
    }

    uint32_t msize = 0;
    if (adiv5_mem_read32(dap, EFR32_DEVINFO_MSIZE, &msize) == PEX_OK &&
        msize != 0xFFFFFFFFu) {
        uint32_t flash_kb = msize & 0xFFFFu;
        uint32_t ram_kb   = (msize >> 16) & 0x7FFu;
        if (flash_kb > 0u) { info->flash_size = flash_kb * 1024u; }
        if (ram_kb > 0u)   { info->ram_size   = ram_kb * 1024u; }
    }

    /* Do NOT probe Secure vs Non-Secure MSC aliases during live connect:
     * reading the wrong security alias on a running TrustZone/SMU firmware
     * (e.g. Zephyr mapping MSC to NS 0x50030000) triggers SMU.PPUFS=9!
     * msc_select_and_prep() resolves the active alias after halting the CPU. */
    return PEX_OK;
}

int efr32s2_flash_prep(adiv5_ctx_t *dap, const swd_target_info_t *info, const efr32s2_cfg_t *cfg) {
    (void)info;
    if (!dap || !cfg) { return PEX_EINVAL; }
    if (!dap->connected) { return PEX_ESTATE; }
    if (s_msc.prepped) { return PEX_OK; }

    int rc = cm_halt(dap);
    if (rc < 0) { return rc; }

    rc = msc_select_and_prep(dap, cfg);
    if (rc < 0) { return rc; }

    rc = msc_wait_status(dap, s_msc.msc_base, EFR32_MSC_STATUS_BUSY, 0u, 500u, 0);
    if (rc < 0) { return rc; }
    s_msc.prepped = 1u;
    s_msc.stub_loaded = 0u;
    s_msc.async_busy = 0u;
    s_msc.async_staged = 0u;
    s_msc.stage_buf = 0u;
    return PEX_OK;
}

int efr32s2_erase_sector(adiv5_ctx_t *dap, const swd_target_info_t *info,
                         const efr32s2_cfg_t *cfg, uint32_t addr) {
    if (!dap || !cfg) { return PEX_EINVAL; }
    if (!dap->connected) { return PEX_ESTATE; }
    uint32_t ssz = (info && info->sector_size) ? info->sector_size : cfg->sector_size;
    if (ssz == 0u || (addr & (ssz - 1u)) != 0u) { return PEX_EINVAL; }

    if (!s_msc.prepped) {
        int rc = efr32s2_flash_prep(dap, info, cfg);
        if (rc < 0) { return rc; }
    }

    int rc = msc_wait_status(dap, s_msc.msc_base, EFR32_MSC_STATUS_BUSY, 0u, 500u, 0);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, s_msc.msc_base + EFR32_MSC_ADDRB, addr);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, s_msc.msc_base + EFR32_MSC_WRITECMD, EFR32_MSC_WRITECMD_ERASEPAGE);
    if (rc < 0) { return rc; }
    return msc_wait_status(dap, s_msc.msc_base, EFR32_MSC_STATUS_BUSY, 0u, 500u, 1);
}

static int efr32s2_write_dap(adiv5_ctx_t *dap, uint32_t addr, const uint8_t *data, uint32_t len) {
    int rc = msc_wait_status(dap, s_msc.msc_base, EFR32_MSC_STATUS_BUSY, 0u, 200u, 0);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, s_msc.msc_base + EFR32_MSC_ADDRB, addr);
    if (rc < 0) { return rc; }

    uint32_t nwords = (len + 3u) / 4u;
    for (uint32_t i = 0; i < nwords; i++) {
        uint32_t w = 0xFFFFFFFFu;
        uint32_t off = i * 4u;
        uint32_t rem = len - off;
        memcpy(&w, data + off, rem >= 4u ? 4u : rem);
        rc = msc_wait_status(dap, s_msc.msc_base, EFR32_MSC_STATUS_WDATAREADY,
                             EFR32_MSC_STATUS_WDATAREADY, 200u, 1);
        if (rc < 0) { return rc; }
        rc = adiv5_mem_write32(dap, s_msc.msc_base + EFR32_MSC_WDATA, w);
        if (rc < 0) { return rc; }
    }

    rc = adiv5_mem_write32(dap, s_msc.msc_base + EFR32_MSC_WRITECMD, EFR32_MSC_WRITECMD_WRITEEND);
    if (rc < 0) { return rc; }
    return msc_wait_status(dap, s_msc.msc_base, EFR32_MSC_STATUS_BUSY, 0u, 200u, 1);
}

#ifdef CONFIG_SWD_FLASHER_STUB
static int efr32s2_upload_sram(adiv5_ctx_t *dap, uint32_t sram_buf, const uint8_t *data, uint32_t len) {
    uint32_t full_words = len / 4u;
    uint32_t tail_bytes = len & 3u;
    if (((uintptr_t)data & 3u) == 0u) {
        if (full_words > 0u) {
            int rc = adiv5_mem_write_words(dap, sram_buf, (const uint32_t *)data, full_words);
            if (rc < 0) { return rc; }
        }
        if (tail_bytes > 0u) {
            uint32_t tw = 0xFFFFFFFFu;
            memcpy(&tw, data + full_words * 4u, tail_bytes);
            return adiv5_mem_write32(dap, sram_buf + full_words * 4u, tw);
        }
        return PEX_OK;
    }
    uint32_t tmp[32];
    uint32_t off = 0u;
    while (off < len) {
        uint32_t chunk = len - off;
        if (chunk > sizeof tmp) { chunk = sizeof tmp; }
        uint32_t nw = (chunk + 3u) / 4u;
        memset(tmp, 0xFF, nw * 4u);
        memcpy(tmp, data + off, chunk);
        int rc = adiv5_mem_write_words(dap, sram_buf + off, tmp, nw);
        if (rc < 0) { return rc; }
        off += chunk;
    }
    return PEX_OK;
}
#endif

#ifdef CONFIG_SWD_FLASHER_STUB
static int efr32s2_ensure_stub(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg) {
    if (s_msc.stub_loaded) { return PEX_OK; }
    int rc;
    /* Disable MPU/IRQs and force MSP with MSPLIM=0 so SRAM stubs never hit XN/PSP faults */
    adiv5_mem_write32(dap, 0xE000ED94u, 0u); /* MPU_CTRL = 0 */
    adiv5_mem_write32(dap, 0xE000E180u, 0xFFFFFFFFu); /* NVIC ICER0 */
    adiv5_mem_write32(dap, 0xE000E184u, 0xFFFFFFFFu); /* NVIC ICER1 */
    adiv5_mem_write32(dap, 0xE000E188u, 0xFFFFFFFFu); /* NVIC ICER2 */
    cm_reg_write(dap, 20u, 1u); /* PRIMASK=1, CONTROL=0 (MSP) */
    if ((rc = cm_write_trampoline(dap, cfg->ram_base)) < 0) { return rc; }
    if ((rc = adiv5_mem_write_words(dap, cfg->ram_base + 0xC0u, k_cm_stub_efr32_prog,
                                    (uint32_t)(sizeof(k_cm_stub_efr32_prog) / 4u))) < 0) {
        return rc;
    }
    s_msc.stub_loaded = 1u;
    return PEX_OK;
}
#endif

int efr32s2_write_async_poll(adiv5_ctx_t *dap) {
#ifndef CONFIG_SWD_FLASHER_STUB
    (void)dap;
    return PEX_OK;
#else
    if (!dap) { return PEX_EINVAL; }
    if (!s_msc.async_busy) { return PEX_OK; }
    uint32_t st_out = 0u;
    int rc = cm_call_poll(dap, &st_out);
    if (rc == PEX_EPENDING) {
        if ((uint32_t)(pex_ms() - s_msc.async_start_ms) >= 1000u) {
            s_msc.async_busy = 0u;
            return PEX_EAGAIN;
        }
        return PEX_EPENDING;
    }
    s_msc.async_busy = 0u;
    if (rc < 0) { return rc; }
    if ((st_out & (EFR32_MSC_STATUS_LOCKED | EFR32_MSC_STATUS_INVADDR)) != 0u) {
        return PEX_EIO;
    }
    return PEX_OK;
#endif
}

int efr32s2_write_async_stage(adiv5_ctx_t *dap, const swd_target_info_t *info,
                              const efr32s2_cfg_t *cfg, uint32_t addr,
                              const uint8_t *data, uint32_t len) {
#ifndef CONFIG_SWD_FLASHER_STUB
    (void)dap; (void)info; (void)cfg; (void)addr; (void)data; (void)len;
    return PEX_ENOTSUP;
#else
    if (!dap || !cfg || !data || len == 0u) { return PEX_EINVAL; }
    if (!dap->connected) { return PEX_ESTATE; }
    if (!SWD_FLASHER_STUB_ENABLED(dap)) { return PEX_ENOTSUP; }
    if (s_msc.async_staged) { return PEX_EBUSY; }
    if (len > EFR32_MSC_FAST_CHUNK || (addr & 3u) != 0u) { return PEX_EINVAL; }

    if (!s_msc.prepped) {
        int rc = efr32s2_flash_prep(dap, info, cfg);
        if (rc < 0) { return rc; }
    }
    int rc = efr32s2_ensure_stub(dap, cfg);
    if (rc < 0) { return rc; }

    uint32_t nwords = (len + 3u) / 4u;

    /* Upload into the inactive SRAM ping-pong buffer via AHB-AP (safe while target
     * Cortex-M33 is simultaneously programming the other SRAM buffer into flash). */
    uint32_t sram_buf = cfg->ram_base + (s_msc.stage_buf ? EFR32_SRAM_BUF1_OFF : EFR32_SRAM_BUF0_OFF);
    rc = efr32s2_upload_sram(dap, sram_buf, data, len);
    if (rc < 0) { return rc; }

    s_msc.stage_dst = addr;
    s_msc.stage_nwords = nwords;
    s_msc.async_staged = 1u;
    return PEX_OK;
#endif
}

int efr32s2_write_async_kick(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg) {
#ifndef CONFIG_SWD_FLASHER_STUB
    (void)dap; (void)cfg;
    return PEX_ENOTSUP;
#else
    if (!dap || !cfg) { return PEX_EINVAL; }
    if (!s_msc.async_staged) { return PEX_OK; }
    if (s_msc.async_busy) { return PEX_EBUSY; }

    uint32_t sram_buf = cfg->ram_base + (s_msc.stage_buf ? EFR32_SRAM_BUF1_OFF : EFR32_SRAM_BUF0_OFF);
    int rc = cm_call_start(dap, cfg->ram_base, cfg->ram_base + 0x4000u, cfg->ram_base + 0xC0u,
                           4, s_msc.msc_base, s_msc.stage_dst, sram_buf, s_msc.stage_nwords);
    if (rc < 0) { return rc; }

    s_msc.stage_buf ^= 1u;
    s_msc.async_staged = 0u;
    s_msc.async_busy = 1u;
    s_msc.async_start_ms = pex_ms();
    return PEX_OK;
#endif
}

int efr32s2_write_page(adiv5_ctx_t *dap, const swd_target_info_t *info,
                       const efr32s2_cfg_t *cfg, uint32_t addr,
                       const uint8_t *data, uint32_t len) {
    if (!dap || !cfg || !data || len == 0u) { return PEX_EINVAL; }
    if (!dap->connected) { return PEX_ESTATE; }

    uint32_t max_chunk = SWD_FLASHER_STUB_ENABLED(dap) ? EFR32_MSC_FAST_CHUNK : EFR32_MSC_PAGE_CHUNK;
    uint32_t psz = (info && info->page_size && info->page_size <= max_chunk)
                   ? info->page_size : max_chunk;
    if (len > psz || (addr & 3u) != 0u) { return PEX_EINVAL; }

    if (!s_msc.prepped) {
        int rc = efr32s2_flash_prep(dap, info, cfg);
        if (rc < 0) { return rc; }
    }

    uint32_t nwords = (len + 3u) / 4u;

#ifdef CONFIG_SWD_FLASHER_STUB
    if (SWD_FLASHER_STUB_ENABLED(dap)) {
        int rc = efr32s2_ensure_stub(dap, cfg);
        if (rc < 0) { return rc; }
        uint32_t sram_buf = cfg->ram_base + EFR32_SRAM_BUF0_OFF;
        if ((rc = efr32s2_upload_sram(dap, sram_buf, data, len)) < 0) {
            return rc;
        }
        uint32_t st_out = 0u;
        rc = cm_call_fn(dap, cfg->ram_base, cfg->ram_base + 0x4000u, cfg->ram_base + 0xC0u,
                        4, s_msc.msc_base, addr, sram_buf, nwords, &st_out, 500u);
        if (rc < 0) { return rc; }
        if ((st_out & (EFR32_MSC_STATUS_LOCKED | EFR32_MSC_STATUS_INVADDR)) != 0u) {
            return PEX_EIO;
        }
        return PEX_OK;
    }
#endif

    return efr32s2_write_dap(dap, addr, data, len);
}

int efr32s2_flash_finish(adiv5_ctx_t *dap, const swd_target_info_t *info) {
    (void)info;
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    if (!s_msc.prepped) { return PEX_OK; }

    while (s_msc.async_busy) {
        int prc = efr32s2_write_async_poll(dap);
        if (prc == PEX_EPENDING) { continue; }
        if (prc < 0) {
            s_msc.prepped = 0u;
            s_msc.stub_loaded = 0u;
            s_msc.async_staged = 0u;
            return prc;
        }
    }

    int rc = msc_wait_status(dap, s_msc.msc_base, EFR32_MSC_STATUS_BUSY, 0u, 500u, 0);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, s_msc.msc_base + EFR32_MSC_WRITECTRL, 0u);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, s_msc.msc_base + EFR32_MSC_LOCK, 0u);
    s_msc.prepped = 0u;
    s_msc.stub_loaded = 0u;
    s_msc.async_busy = 0u;
    s_msc.async_staged = 0u;
    return rc;
}

int efr32s2_hw_crc32_start(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg,
                           uint32_t addr, uint32_t len, uint32_t seed) {
#ifndef CONFIG_SWD_FLASHER_STUB
    (void)dap; (void)cfg; (void)addr; (void)len; (void)seed;
    return PEX_ENOTSUP;
#else
    if (!dap || !cfg) { return PEX_EINVAL; }
    if (!SWD_FLASHER_STUB_ENABLED(dap)) { return PEX_ENOTSUP; }
    adiv5_mem_write32(dap, 0xE000ED94u, 0u);
    cm_reg_write(dap, 20u, 1u);
    return cm_start_crc32_stub(dap, cfg->ram_base, cfg->ram_base + 0x4000u, addr, len, seed);
#endif
}

int efr32s2_hw_crc32_seed(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg,
                          uint32_t addr, uint32_t len, uint32_t seed, uint32_t *crc_out) {
#ifndef CONFIG_SWD_FLASHER_STUB
    (void)dap; (void)cfg; (void)addr; (void)len; (void)seed; (void)crc_out;
    return PEX_ENOTSUP;
#else
    if (!dap || !cfg || !crc_out) { return PEX_EINVAL; }
    if (!SWD_FLASHER_STUB_ENABLED(dap)) { return PEX_ENOTSUP; }
    adiv5_mem_write32(dap, 0xE000ED94u, 0u);
    cm_reg_write(dap, 20u, 1u);
    return cm_run_crc32_stub(dap, cfg->ram_base, cfg->ram_base + 0x4000u,
                             addr, len, seed, crc_out);
#endif
}

int efr32s2_chip_erase(adiv5_ctx_t *dap, const efr32s2_cfg_t *cfg) {
    if (!dap || !cfg) { return PEX_EINVAL; }
    if (!dap->connected) { return PEX_ESTATE; }

    int rc = efr32s2_flash_prep(dap, NULL, cfg);
    if (rc < 0) { return rc; }

    rc = adiv5_mem_write32(dap, s_msc.msc_base + EFR32_MSC_MISCLOCKWORD, 0u);
    if (rc == PEX_OK) {
        rc = adiv5_mem_write32(dap, s_msc.msc_base + EFR32_MSC_WRITECMD, EFR32_MSC_WRITECMD_ERASEMAIN0);
    }
    if (rc == PEX_OK) {
        rc = msc_wait_status(dap, s_msc.msc_base, EFR32_MSC_STATUS_BUSY, 0u, 2000u, 1);
    }
    int frc = efr32s2_flash_finish(dap, NULL);
    return (rc < 0) ? rc : frc;
}

int efr32s2_reset(adiv5_ctx_t *dap, int halt_after, int use_nreset) {
    if (!dap || !dap->connected) { return PEX_ESTATE; }
    s_msc.prepped = 0u;
    s_msc.stub_loaded = 0u;
    s_msc.async_busy = 0u;
    s_msc.async_staged = 0u;
    return cm_reset(dap, halt_after, use_nreset);
}

int efr32s2_fill_lfs_stub(adiv5_ctx_t *dap, const swd_target_info_t *info, const efr32s2_cfg_t *cfg,
                          cm_lfs_mbox_t *mb, uint32_t *stack_out) {
    if (!dap || !cfg || !mb || !stack_out) { return PEX_EINVAL; }
    if (!s_msc.alias_known) {
        int rc = efr32s2_flash_prep(dap, info, cfg);
        if (rc < 0) { return rc; }
        efr32s2_flash_finish(dap, info);
    }
    mb->target_type = CM_LFS_TGT_EFR32;
    mb->flash_base = cfg->flash_base;
    mb->efr32_msc_base = s_msc.msc_base;
    mb->efr32_cmu_base = s_msc.cmu_base;
    mb->efr32_has_clken1 = cfg->has_cmu_clken1;
    *stack_out = cfg->ram_base + 0x10000u;
    return PEX_OK;
}

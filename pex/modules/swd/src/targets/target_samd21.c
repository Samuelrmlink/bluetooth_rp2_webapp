#include "pex.h"
#include "cm_debug.h"
#include "swd_target.h"

/* ATSAMD21 DSU external debug aperture (0x41002100) and NVMCTRL (0x41004000) */
#define SAMD_DSU_CTRL      0x41002100u
#define SAMD_DSU_STATUSA   0x41002101u
#define SAMD_DSU_STATUSB   0x41002102u
#define SAMD_DSU_ADDR      0x41002104u
#define SAMD_DSU_LENGTH    0x41002108u
#define SAMD_DSU_DATA      0x4100210Cu
#define SAMD_DSU_DID       0x41002118u

#define SAMD_DSU_CTRL_CRC     (1u << 2)
#define SAMD_DSU_CTRL_CE      (1u << 4)
#define SAMD_DSU_SA_DONE      (1u << 0)
#define SAMD_DSU_SA_CRSTEXT   (1u << 1)
#define SAMD_DSU_SA_BERR      (1u << 2)
#define SAMD_DSU_SA_FAIL      (1u << 3)
#define SAMD_DSU_SB_PROT      (1u << 0)

#define SAMD_NVM_CTRLA     0x41004000u
#define SAMD_NVM_CTRLB     0x41004004u
#define SAMD_NVM_PARAM     0x41004008u
#define SAMD_NVM_INTFLAG   0x41004014u
#define SAMD_NVM_STATUS    0x41004018u
#define SAMD_NVM_ADDR      0x4100401Cu

#define SAMD_NVM_CMD_ER    0xA502u
#define SAMD_NVM_CMD_WP    0xA504u
#define SAMD_NVM_CMD_PBC   0xA544u
#define SAMD_NVM_CTRLB_MANW (1u << 7)
#define SAMD_NVM_READY     (1u << 0)
#define SAMD_NVM_ERROR     (1u << 1)

static uint32_t samd21_ram_from_flash(uint32_t flash_size) {
    if (flash_size >= 256u * 1024u) { return 32u * 1024u; }
    if (flash_size >= 128u * 1024u) { return 16u * 1024u; }
    if (flash_size >= 64u * 1024u)  { return 8u * 1024u; }
    return 4u * 1024u;
}

static int nvm_wait_ready(adiv5_ctx_t *dap) {
    for (int i = 0; i < 2000; i++) {
        uint8_t flags = 0;
        int rc = adiv5_mem_read8(dap, SAMD_NVM_INTFLAG, &flags);
        if (rc < 0) { return rc; }
        if (flags & SAMD_NVM_READY) {
            if (flags & SAMD_NVM_ERROR) {
                adiv5_mem_write8(dap, SAMD_NVM_INTFLAG, SAMD_NVM_ERROR);
                return PEX_EIO;
            }
            return PEX_OK;
        }
    }
    return PEX_EAGAIN;
}

static int samd21_probe(adiv5_ctx_t *dap, swd_target_info_t *info) {
    if (!dap || !info) { return PEX_EINVAL; }
    memset(info, 0, sizeof *info);
    info->family = "samd21";
    info->flash_base = 0x00000000u;
    info->ram_base = 0x20000000u;

    /* Clear cold-plug reset extension if target was held there */
    uint8_t sa = 0;
    if (adiv5_mem_read8(dap, SAMD_DSU_STATUSA, &sa) == PEX_OK && (sa & SAMD_DSU_SA_CRSTEXT)) {
        adiv5_mem_write8(dap, SAMD_DSU_STATUSA, SAMD_DSU_SA_CRSTEXT);
    }

    uint32_t did = 0;
    int rc = adiv5_mem_read32(dap, SAMD_DSU_DID, &did);
    if (rc < 0) { return rc; }
    info->id_reg = did;

    /* Processor=1 (M0+), Family=0 (SAMD), Series=1 (SAMD21) */
    uint32_t proc = (did >> 28) & 0xFu;
    uint32_t fam = (did >> 23) & 0x1Fu;
    uint32_t ser = (did >> 16) & 0x3Fu;
    if (proc != 1u || fam != 0u || ser != 1u) {
        return PEX_ENOTSUP;
    }

    uint8_t sb = 0;
    if (adiv5_mem_read8(dap, SAMD_DSU_STATUSB, &sb) == PEX_OK) {
        info->locked = (sb & SAMD_DSU_SB_PROT) ? 1u : 0u;
    }

    if (!info->locked) {
        uint32_t param = 0;
        if (adiv5_mem_read32(dap, SAMD_NVM_PARAM, &param) == PEX_OK && (param & 0xFFFFu) != 0u) {
            uint32_t nvmp = param & 0xFFFFu;
            uint32_t psz = (param >> 16) & 7u;
            info->page_size = 8u << psz;
            info->sector_size = info->page_size * 4u;
            info->flash_size = nvmp * info->page_size;
            info->ram_size = samd21_ram_from_flash(info->flash_size);
            return PEX_OK;
        }
    }

    /* Fallback defaults if locked */
    info->page_size = 64u;
    info->sector_size = 256u;
    info->flash_size = 256u * 1024u;
    info->ram_size = 32u * 1024u;
    return PEX_OK;
}

static int samd21_chip_erase(adiv5_ctx_t *dap) {
    if (!dap) { return PEX_EINVAL; }
    if (dap->phy && dap->phy->cold_plug) {
        dap->phy->cold_plug();
    }
    int rc = adiv5_mem_write8(dap, SAMD_DSU_STATUSA, 0x1Fu);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write8(dap, SAMD_DSU_CTRL, SAMD_DSU_CTRL_CE);
    if (rc < 0) { return rc; }

    uint32_t t0 = pex_ms();
    for (;;) {
        uint8_t sa = 0;
        rc = adiv5_mem_read8(dap, SAMD_DSU_STATUSA, &sa);
        if (rc == PEX_OK) {
            if (sa & SAMD_DSU_SA_DONE) {
                adiv5_mem_write8(dap, SAMD_DSU_STATUSA, SAMD_DSU_SA_DONE);
                return (sa & (SAMD_DSU_SA_BERR | SAMD_DSU_SA_FAIL)) ? PEX_EIO : PEX_OK;
            }
        }
        if ((uint32_t)(pex_ms() - t0) > 2000u) { return PEX_EAGAIN; }
    }
}

static int samd21_flash_prep(adiv5_ctx_t *dap, const swd_target_info_t *info) {
    (void)info;
    int rc = cm_halt(dap);
    if (rc < 0) { return rc; }
    uint32_t ctrlb = 0;
    rc = adiv5_mem_read32(dap, SAMD_NVM_CTRLB, &ctrlb);
    if (rc < 0) { return rc; }
    if (!(ctrlb & SAMD_NVM_CTRLB_MANW)) {
        rc = adiv5_mem_write32(dap, SAMD_NVM_CTRLB, ctrlb | SAMD_NVM_CTRLB_MANW);
        if (rc < 0) { return rc; }
    }
    return nvm_wait_ready(dap);
}

static int samd21_erase_sector(adiv5_ctx_t *dap, const swd_target_info_t *info, uint32_t addr) {
    if (!info || (addr & (info->sector_size - 1u)) != 0u) { return PEX_EINVAL; }
    int rc = nvm_wait_ready(dap);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, SAMD_NVM_ADDR, addr >> 1);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write16(dap, SAMD_NVM_CTRLA, SAMD_NVM_CMD_ER);
    if (rc < 0) { return rc; }
    return nvm_wait_ready(dap);
}

static int samd21_write_page(adiv5_ctx_t *dap, const swd_target_info_t *info,
                             uint32_t addr, const uint8_t *data, uint32_t len) {
    if (!info || !data || len == 0 || len > info->page_size || (addr & (info->page_size - 1u)) != 0u) {
        return PEX_EINVAL;
    }
    int rc = nvm_wait_ready(dap);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write16(dap, SAMD_NVM_CTRLA, SAMD_NVM_CMD_PBC);
    if (rc < 0) { return rc; }
    rc = nvm_wait_ready(dap);
    if (rc < 0) { return rc; }

    /* Pad trailing partial page bytes with 0xFF and write 32-bit words via AHB-AP */
    uint32_t words[16];
    uint32_t nwords = info->page_size / 4u;
    if (nwords > 16u) { return PEX_EINVAL; }
    memset(words, 0xFF, nwords * 4u);
    memcpy(words, data, len);

    rc = adiv5_mem_write_words(dap, addr, words, nwords);
    if (rc < 0) { return rc; }

    rc = adiv5_mem_write32(dap, SAMD_NVM_ADDR, addr >> 1);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write16(dap, SAMD_NVM_CTRLA, SAMD_NVM_CMD_WP);
    if (rc < 0) { return rc; }
    return nvm_wait_ready(dap);
}

static int samd21_hw_crc32(adiv5_ctx_t *dap, uint32_t addr, uint32_t len, uint32_t *crc_out) {
    if (!dap || !crc_out || (addr & 3u) || (len & 3u)) { return PEX_EINVAL; }
    if (len == 0) { *crc_out = 0u; return PEX_OK; }

    int rc = adiv5_mem_write8(dap, SAMD_DSU_STATUSA, 0x1Fu);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, SAMD_DSU_ADDR, addr);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, SAMD_DSU_LENGTH, len);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write32(dap, SAMD_DSU_DATA, 0xFFFFFFFFu);
    if (rc < 0) { return rc; }
    rc = adiv5_mem_write8(dap, SAMD_DSU_CTRL, SAMD_DSU_CTRL_CRC);
    if (rc < 0) { return rc; }

    uint32_t t0 = pex_ms();
    for (;;) {
        uint8_t sa = 0;
        rc = adiv5_mem_read8(dap, SAMD_DSU_STATUSA, &sa);
        if (rc < 0) { return rc; }
        if (sa & SAMD_DSU_SA_DONE) {
            adiv5_mem_write8(dap, SAMD_DSU_STATUSA, SAMD_DSU_SA_DONE);
            if (sa & (SAMD_DSU_SA_BERR | SAMD_DSU_SA_FAIL)) { return PEX_EIO; }
            uint32_t d = 0;
            rc = adiv5_mem_read32(dap, SAMD_DSU_DATA, &d);
            if (rc < 0) { return rc; }
            *crc_out = ~d;
            return PEX_OK;
        }
        if ((uint32_t)(pex_ms() - t0) > 1000u) { return PEX_EAGAIN; }
    }
}

static PEX_PTR_TABLE swd_target_ops_t s_samd21 = {
    .name = "samd21",
    .probe = samd21_probe,
    .chip_erase = samd21_chip_erase,
    .flash_prep = samd21_flash_prep,
    .erase_sector = samd21_erase_sector,
    .write_page = samd21_write_page,
    .hw_crc32 = samd21_hw_crc32,
};

const swd_target_ops_t *swd_target_get(void) {
    return &s_samd21;
}

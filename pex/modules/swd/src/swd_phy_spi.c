#include "pex.h"
#include "swd_phy.h"

#ifdef CONFIG_SWD_PHY_SPI
PEX_WEAK_IMPORT(pex_gpio_claim);
PEX_WEAK_IMPORT(pex_gpio_release);
PEX_WEAK_IMPORT(pex_gpio_dir);
PEX_WEAK_IMPORT(pex_gpio_put);
PEX_WEAK_IMPORT(pex_gpio_delay_ns);
PEX_WEAK_IMPORT(pex_gpio_spi_swd_open);
PEX_WEAK_IMPORT(pex_gpio_spi_swd_close);
PEX_WEAK_IMPORT(pex_gpio_spi_swd_freq);
PEX_WEAK_IMPORT(pex_gpio_spi_swd_xfer);
PEX_WEAK_IMPORT(pex_gpio_spi_swd_write_burst);

static swd_phy_cfg_t s_cfg;
static int s_up;

static int spi_init_phy(const swd_phy_cfg_t *cfg) {
    if (!pex_has(PEX_GROUP_GPIO) || !pex_avail(pex_gpio_spi_swd_open) ||
        !pex_avail(pex_gpio_spi_swd_xfer)) {
        return PEX_ENOTSUP;
    }
    if (!cfg || cfg->swdio_in_pin < 0) {
        return PEX_EINVAL;
    }
    if (cfg->swclk_pin == cfg->swdio_pin ||
        cfg->swclk_pin == (uint8_t)cfg->swdio_in_pin ||
        cfg->swdio_pin == (uint8_t)cfg->swdio_in_pin) {
        return PEX_EINVAL;
    }
    if (cfg->nreset_pin >= 0) {
        uint8_t nr = (uint8_t)cfg->nreset_pin;
        if (nr == cfg->swclk_pin || nr == cfg->swdio_pin || nr == (uint8_t)cfg->swdio_in_pin) {
            return PEX_EINVAL;
        }
    }

    uint32_t khz = cfg->freq_khz ? cfg->freq_khz : CONFIG_SWD_DEFAULT_CLK_KHZ;
    int rc = pex_gpio_spi_swd_open(cfg->swclk_pin, cfg->swdio_pin, cfg->swdio_in_pin, khz);
    if (rc < 0) { return rc; }

    if (cfg->nreset_pin >= 0) {
        rc = pex_gpio_claim((uint8_t)cfg->nreset_pin, PEX_GPIO_IN | PEX_GPIO_PULL_UP);
        if (rc < 0) {
            pex_gpio_spi_swd_close();
            return rc;
        }
    }
    s_cfg = *cfg;
    s_cfg.freq_khz = khz;
    s_up = 1;
    return PEX_OK;
}

static void spi_deinit_phy(void) {
    if (!s_up) { return; }
    if (s_cfg.nreset_pin >= 0) { pex_gpio_release((uint8_t)s_cfg.nreset_pin); }
    pex_gpio_spi_swd_close();
    s_up = 0;
}

static int spi_set_freq(uint32_t khz) {
    if (!s_up) { return PEX_ESTATE; }
    if (khz < 100u) { khz = 100u; }
    if (khz > 20000u) { khz = 20000u; }
    int rc = pex_gpio_spi_swd_freq(khz);
    if (rc == PEX_OK) { s_cfg.freq_khz = khz; }
    return rc;
}

static int spi_seq(uint32_t bits, int nbits) {
    if (!s_up) { return PEX_ESTATE; }
    while (nbits > 0) {
        int chunk = nbits > 32 ? 32 : nbits;
        uint8_t tx[4] = {
            (uint8_t)(bits & 0xFFu),
            (uint8_t)((bits >> 8) & 0xFFu),
            (uint8_t)((bits >> 16) & 0xFFu),
            (uint8_t)((bits >> 24) & 0xFFu),
        };
        int rc = pex_gpio_spi_swd_xfer(tx, NULL, (uint32_t)chunk);
        if (rc < 0) { return rc; }
        bits = (chunk == 32) ? 0u : (bits >> chunk);
        nbits -= chunk;
    }
    return PEX_OK;
}

static int spi_line_reset(void) {
    if (!s_up) { return PEX_ESTATE; }
    /* 56 ones + 8 idle zeros in a single 8-byte SPI transaction */
    static const uint8_t rst[8] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    return pex_gpio_spi_swd_xfer(rst, NULL, 64u);
}

static int spi_transfer_core(uint8_t req, uint32_t *data, uint8_t *ack_out, int check_ack) {
    if (!s_up) { return PEX_ESTATE; }
    int rnw = (req >> 2) & 1u;

    if (rnw) {
        /* Phase 1 (11 bits): 8b req (R0..R7) + 1b turn (R8) + 2b (R9..R10).
         * With falling-edge MISO sampling (F8..F10), rx bits 8..10 hold ACK[0..2]
         * before R11 clocks out DATA[0] (or turnaround on WAIT/FAULT). */
        uint8_t htx[2] = { req, 0x07u };
        uint8_t hrx[2] = { 0, 0 };
        int rc = pex_gpio_spi_swd_xfer(htx, hrx, 11u);
        if (rc < 0) { return rc; }
        uint8_t ack = (uint8_t)(hrx[1] & 7u);
        if (ack_out) { *ack_out = ack; }
        if (check_ack && ack != SWD_ACK_OK) {
            /* Do NOT clock 32 high bits on WAIT/FAULT (would desync target):
             * emit turnaround (R11, R12) + 2 idle low clocks (R13, R14). */
            uint8_t trail = 0x03u;
            pex_gpio_spi_swd_xfer(&trail, NULL, 4u);
            return PEX_EIO;
        }
        /* Phase 2 (37 bits): 32b data (R11..R42) + 1b parity (R43) +
         * 2b turnaround (R44..R45) + 2b idle low clocks (R46..R47). */
        uint8_t dtx[5] = { 0xFF, 0xFF, 0xFF, 0xFF, 0x07 };
        uint8_t drx[5] = { 0 };
        rc = pex_gpio_spi_swd_xfer(dtx, drx, 37u);
        if (rc < 0) { return rc; }
        uint32_t val = (uint32_t)drx[0]
                     | ((uint32_t)drx[1] << 8)
                     | ((uint32_t)drx[2] << 16)
                     | ((uint32_t)drx[3] << 24);
        uint8_t  par = (uint8_t)(drx[4] & 1u);
        if (par != swd_parity32(val)) { return PEX_ECRC; }
        if (data) { *data = val; }
        return PEX_OK;
    }

    uint32_t val = data ? *data : 0u;
    uint8_t  par = swd_parity32(val);

    if (!check_ack) {
        /* Single 48-bit transaction (e.g. TARGETSEL write, no ACK check) */
        uint8_t tx[6] = {
            req,
            (uint8_t)(0x1Fu | ((val & 0x07u) << 5)),
            (uint8_t)((val >> 3) & 0xFFu),
            (uint8_t)((val >> 11) & 0xFFu),
            (uint8_t)((val >> 19) & 0xFFu),
            (uint8_t)(((val >> 27) & 0x1Fu) | ((uint32_t)par << 5)),
        };
        return pex_gpio_spi_swd_xfer(tx, NULL, 48u);
    }

    /* Phase 1 (13 bits): 8b req + 1b turn + 3b ACK + 1b turn */
    uint8_t htx[2] = { req, 0x1Fu };
    uint8_t hrx[2] = { 0, 0 };
    int rc = pex_gpio_spi_swd_xfer(htx, hrx, 13u);
    if (rc < 0) { return rc; }
    uint8_t ack = (uint8_t)(hrx[1] & 7u);
    if (ack_out) { *ack_out = ack; }
    if (ack != SWD_ACK_OK) {
        uint8_t idle = 0u;
        pex_gpio_spi_swd_xfer(&idle, NULL, 2u);
        return PEX_EIO;
    }

    /* Phase 2 (37 bits): 32b data + 1b parity + 4b idle zeros */
    uint8_t dtx[5] = {
        (uint8_t)(val & 0xFFu),
        (uint8_t)((val >> 8) & 0xFFu),
        (uint8_t)((val >> 16) & 0xFFu),
        (uint8_t)((val >> 24) & 0xFFu),
        par,
    };
    return pex_gpio_spi_swd_xfer(dtx, NULL, 37u);
}

static int spi_transfer(uint8_t req, uint32_t *data, uint8_t *ack_out) {
    return spi_transfer_core(req, data, ack_out, 1);
}

static int spi_write_noack(uint8_t req, uint32_t data) {
    return spi_transfer_core(req, &data, NULL, 0);
}

static int spi_write_burst(uint8_t req, const uint32_t *words, uint32_t nwords) {
    if (!s_up) { return PEX_ESTATE; }
    if (nwords == 0u) { return PEX_OK; }
    if (!words) { return PEX_EINVAL; }
    if (!pex_avail(pex_gpio_spi_swd_write_burst)) { return PEX_ENOTSUP; }
    return pex_gpio_spi_swd_write_burst(req, words, nwords);
}

static int spi_set_nreset(int asserted) {
    if (!s_up) { return PEX_ESTATE; }
    if (s_cfg.nreset_pin < 0) { return PEX_ENOTSUP; }
    uint8_t p = (uint8_t)s_cfg.nreset_pin;
    if (asserted) {
        int rc = pex_gpio_put(p, 0);
        if (rc < 0) { return rc; }
        return pex_gpio_dir(p, 1);
    }
    return pex_gpio_dir(p, 0);
}

static int spi_cold_plug(void) {
    if (!s_up) { return PEX_ESTATE; }
    if (s_cfg.nreset_pin < 0) { return PEX_ENOTSUP; }
    int rc = spi_set_nreset(1);
    if (rc < 0) { return rc; }
    pex_gpio_delay_ns(2000000u);
    rc = spi_set_nreset(0);
    pex_gpio_delay_ns(5000000u);
    return rc;
}

PEX_PTR_TABLE swd_phy_ops_t swd_phy_spi = {
    .name         = "spi",
    .init         = spi_init_phy,
    .deinit       = spi_deinit_phy,
    .set_freq_khz = spi_set_freq,
    .line_reset   = spi_line_reset,
    .swd_seq      = spi_seq,
    .transfer     = spi_transfer,
    .write_noack  = spi_write_noack,
    .write_burst  = spi_write_burst,
    .set_nreset   = spi_set_nreset,
    .cold_plug    = spi_cold_plug,
};
#endif

#include "pex.h"
#include "swd_phy.h"

#ifdef CONFIG_SWD_PHY_GPIO
PEX_WEAK_IMPORT(pex_gpio_claim);
PEX_WEAK_IMPORT(pex_gpio_release);
PEX_WEAK_IMPORT(pex_gpio_dir);
PEX_WEAK_IMPORT(pex_gpio_pulls);
PEX_WEAK_IMPORT(pex_gpio_put);
PEX_WEAK_IMPORT(pex_gpio_get);
PEX_WEAK_IMPORT(pex_gpio_delay_ns);
PEX_WEAK_IMPORT(pex_gpio_shift);
PEX_WEAK_IMPORT(pex_gpio_swd_write_burst);

static swd_phy_cfg_t s_cfg;
static uint32_t s_half_ns = 500;
static int s_up;

static void update_half_ns(uint32_t khz) {
    if (khz < 10u) { khz = 10u; }
    if (khz > 10000u) { khz = 10000u; }
    s_cfg.freq_khz = khz;
    /* half period in ns = 500,000 / khz */
    s_half_ns = 500000u / khz;
}

static int gpio_init_phy(const swd_phy_cfg_t *cfg) {
    if (!pex_has(PEX_GROUP_GPIO) || !pex_avail(pex_gpio_claim) || !pex_avail(pex_gpio_shift)) {
        return PEX_ENOTSUP;
    }
    if (!cfg || cfg->swclk_pin == cfg->swdio_pin) { return PEX_EINVAL; }
    if (cfg->nreset_pin >= 0 &&
        ((uint8_t)cfg->nreset_pin == cfg->swclk_pin || (uint8_t)cfg->nreset_pin == cfg->swdio_pin)) {
        return PEX_EINVAL;
    }

    int rc = pex_gpio_claim(cfg->swclk_pin, PEX_GPIO_OUT);
    if (rc < 0) { return rc; }
    rc = pex_gpio_claim(cfg->swdio_pin, PEX_GPIO_OUT | PEX_GPIO_PULL_UP | PEX_GPIO_INIT_HIGH);
    if (rc < 0) {
        pex_gpio_release(cfg->swclk_pin);
        return rc;
    }
    if (cfg->nreset_pin >= 0) {
        rc = pex_gpio_claim((uint8_t)cfg->nreset_pin, PEX_GPIO_IN | PEX_GPIO_PULL_UP);
        if (rc < 0) {
            pex_gpio_release(cfg->swdio_pin);
            pex_gpio_release(cfg->swclk_pin);
            return rc;
        }
    }
    s_cfg = *cfg;
    update_half_ns(cfg->freq_khz ? cfg->freq_khz : CONFIG_SWD_DEFAULT_CLK_KHZ);
    s_up = 1;
    return PEX_OK;
}

static void gpio_deinit_phy(void) {
    if (!s_up) { return; }
    if (s_cfg.nreset_pin >= 0) { pex_gpio_release((uint8_t)s_cfg.nreset_pin); }
    pex_gpio_release(s_cfg.swdio_pin);
    pex_gpio_release(s_cfg.swclk_pin);
    s_up = 0;
}

static int gpio_set_freq(uint32_t khz) {
    update_half_ns(khz);
    return PEX_OK;
}

static int gpio_seq(uint32_t bits, int nbits) {
    if (!s_up) { return PEX_ESTATE; }
    while (nbits > 0) {
        int chunk = nbits > 32 ? 32 : nbits;
        int rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, bits, chunk, NULL);
        if (rc < 0) { return rc; }
        bits = (chunk == 32) ? 0u : (bits >> chunk);
        nbits -= chunk;
    }
    return PEX_OK;
}

static int gpio_line_reset(void) {
    if (!s_up) { return PEX_ESTATE; }
    /* >= 50 clock cycles with SWDIO=1, followed by at least 2 idle low cycles */
    int rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, 0xffffffffu, 32, NULL);
    if (rc < 0) { return rc; }
    rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, 0xffffffffu, 24, NULL);
    if (rc < 0) { return rc; }
    return pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, 0u, 8, NULL);
}

static int gpio_transfer_core(uint8_t req, uint32_t *data, uint8_t *ack_out, int check_ack) {
    if (!s_up) { return PEX_ESTATE; }
    int rnw = (req >> 2) & 1u;
    uint32_t ack = 0;
    /* 1. Send 8-bit header */
    int rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, req, 8, NULL);
    if (rc < 0) { return rc; }
    /* 2. 1-cycle turnaround to input + 3-bit ACK */
    rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 0, 0, 1, NULL);
    if (rc < 0) { return rc; }
    rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 0, 0, 3, &ack);
    if (rc < 0) { return rc; }
    if (ack_out) { *ack_out = (uint8_t)(ack & 7u); }

    if (check_ack && (ack & 7u) != SWD_ACK_OK) {
        /* Turnaround back to host driving idle */
        pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 0, 0, 1, NULL);
        pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, 0, 2, NULL);
        return PEX_EIO;
    }

    if (rnw) {
        uint32_t val = 0, par = 0;
        rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 0, 0, 32, &val);
        if (rc < 0) { return rc; }
        rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 0, 0, 1, &par);
        if (rc < 0) { return rc; }
        /* Turnaround back to host + 2 idle cycles */
        pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 0, 0, 1, NULL);
        pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, 0, 2, NULL);
        if ((par & 1u) != swd_parity32(val)) { return PEX_ECRC; }
        if (data) { *data = val; }
    } else {
        uint32_t val = data ? *data : 0u;
        uint32_t par = swd_parity32(val);
        /* Turnaround back to host driving */
        rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 0, 0, 1, NULL);
        if (rc < 0) { return rc; }
        rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, val, 32, NULL);
        if (rc < 0) { return rc; }
        rc = pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, par, 1, NULL);
        if (rc < 0) { return rc; }
        /* Keep SWCLK clocking idle cycles so write completes on target */
        pex_gpio_shift(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, 1, 0, 4, NULL);
    }
    return PEX_OK;
}

static int gpio_transfer(uint8_t req, uint32_t *data, uint8_t *ack_out) {
    return gpio_transfer_core(req, data, ack_out, 1);
}

static int gpio_write_noack(uint8_t req, uint32_t data) {
    return gpio_transfer_core(req, &data, NULL, 0);
}

static int gpio_set_nreset(int asserted) {
    if (!s_up) { return PEX_ESTATE; }
    if (s_cfg.nreset_pin < 0) { return PEX_ENOTSUP; }
    uint8_t p = (uint8_t)s_cfg.nreset_pin;
    if (asserted) {
        int rc = pex_gpio_put(p, 0);
        if (rc < 0) { return rc; }
        return pex_gpio_dir(p, 1);
    }
    return pex_gpio_dir(p, 0); /* open-drain release with pull-up */
}

static int gpio_cold_plug(void) {
    if (!s_up) { return PEX_ESTATE; }
    if (s_cfg.nreset_pin < 0) { return PEX_ENOTSUP; }
    /* Assert nRESET while holding SWCLK low, then release nRESET */
    int rc = pex_gpio_dir(s_cfg.swclk_pin, 1);
    if (rc < 0) { return rc; }
    pex_gpio_put(s_cfg.swclk_pin, 0);
    rc = gpio_set_nreset(1);
    if (rc < 0) { return rc; }
    pex_gpio_delay_ns(2000000u); /* 2 ms */
    rc = gpio_set_nreset(0);
    pex_gpio_delay_ns(5000000u); /* 5 ms */
    return rc;
}

static int gpio_write_burst(uint8_t req, const uint32_t *words, uint32_t nwords) {
    if (!s_up) { return PEX_ESTATE; }
    if (nwords == 0u) { return PEX_OK; }
    if (!words) { return PEX_EINVAL; }
    if (!pex_avail(pex_gpio_swd_write_burst)) { return PEX_ENOTSUP; }
    return pex_gpio_swd_write_burst(s_cfg.swclk_pin, s_cfg.swdio_pin, s_half_ns, req, words, nwords);
}

PEX_PTR_TABLE swd_phy_ops_t swd_phy_gpio = {
    .name = "gpio",
    .init = gpio_init_phy,
    .deinit = gpio_deinit_phy,
    .set_freq_khz = gpio_set_freq,
    .line_reset = gpio_line_reset,
    .swd_seq = gpio_seq,
    .transfer = gpio_transfer,
    .write_noack = gpio_write_noack,
    .write_burst = gpio_write_burst,
    .set_nreset = gpio_set_nreset,
    .cold_plug = gpio_cold_plug,
};
#endif

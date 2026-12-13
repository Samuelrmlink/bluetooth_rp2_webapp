#include "pex.h"
#include "swd_phy.h"

#ifdef CONFIG_SWD_PHY_PIO
PEX_WEAK_IMPORT(pex_pio_load);
PEX_WEAK_IMPORT(pex_pio_init);
PEX_WEAK_IMPORT(pex_pio_enable);
PEX_WEAK_IMPORT(pex_pio_put);
PEX_WEAK_IMPORT(pex_pio_get);
PEX_WEAK_IMPORT(pex_pio_levels);
PEX_WEAK_IMPORT(pex_pio_release);
PEX_WEAK_IMPORT(pex_board_cpu_hz);
PEX_WEAK_IMPORT(pex_gpio_claim);
PEX_WEAK_IMPORT(pex_gpio_release);
PEX_WEAK_IMPORT(pex_gpio_dir);
PEX_WEAK_IMPORT(pex_gpio_put);
PEX_WEAK_IMPORT(pex_gpio_delay_ns);

/*
 * 14-word PIO SWD transceiver (.side_set 1 on SWCLK; out/set/in on SWDIO):
 *   0: pull block       side 0
 *   1: out x, 8         side 0      ; X = nbits - 1
 *   2: out y, 1         side 0      ; Y = 1 write, 0 read
 *   3: jmp !y, 9        side 0
 *   4: set pindirs, 1   side 0      ; write path
 *   5: pull block       side 0
 *   6: out pins, 1      side 0 [1]
 *   7: jmp x--, 6       side 1 [1]
 *   8: jmp 0            side 0
 *   9: set pindirs, 0   side 0      ; read path
 *  10: nop              side 0 [1]
 *  11: in pins, 1       side 0
 *  12: jmp x--, 10      side 1 [1]
 *  13: push block       side 0
 *
 * pio_res_program() relocates JMP targets (w & 0xe000 == 0) automatically.
 */
static const uint16_t SWD_PIO_PROG[14] = {
    0x80a0, 0x6028, 0x6041, 0x0069,
    0xe081, 0x80a0, 0x6101, 0x1146,
    0x0000, 0xe080, 0xa142, 0x4001,
    0x114a, 0x8020,
};

static int s_handle = -1;
static swd_phy_cfg_t s_cfg;

static uint32_t calc_clkdiv(uint32_t khz) {
    if (khz < 50u) { khz = 50u; }
    if (khz > 10000u) { khz = 10000u; }
    s_cfg.freq_khz = khz;
    uint32_t sys_hz = pex_avail(pex_board_cpu_hz) ? pex_board_cpu_hz() : 150000000u;
    /* 4 PIO cycles per write bit, 5 per read bit -> target 4 * khz * 1000 SM Hz */
    uint64_t target_sm = (uint64_t)khz * 4000ULL;
    uint64_t div256 = (sys_hz * 256ULL + target_sm / 2ULL) / target_sm;
    if (div256 < 256ULL) { div256 = 256ULL; }
    if (div256 > 0x00ffffffULL) { div256 = 0x00ffffffULL; }
    return (uint32_t)div256;
}

static int pio_apply_cfg(uint32_t khz) {
    pex_pio_cfg_t pc;
    memset(&pc, 0, sizeof pc);
    pc.out_base = s_cfg.swdio_pin;
    pc.out_count = 1;
    pc.set_base = s_cfg.swdio_pin;
    pc.set_count = 1;
    pc.sideset_base = s_cfg.swclk_pin;
    pc.sideset_count = 1;
    pc.sideset_opt = 0;
    pc.shift_right = 1;
    pc.in_base = (int16_t)s_cfg.swdio_pin;
    pc.jmp_pin = -1;
    pc.clkdiv = calc_clkdiv(khz);
    return pex_pio_init(s_handle, &pc);
}

static int pio_put_wait(uint32_t word) {
    int rc = pex_pio_put(s_handle, word);
    if (rc == PEX_OK) { return PEX_OK; }
    if (rc != PEX_EAGAIN) { return rc; }
    for (int i = 0; i < 100000; i++) {
        if (pex_avail(pex_pio_levels)) {
            uint32_t tx = 0;
            if (pex_pio_levels(s_handle, &tx, NULL) == PEX_OK && tx >= 4u) { continue; }
        }
        rc = pex_pio_put(s_handle, word);
        if (rc == PEX_OK) { return PEX_OK; }
        if (rc != PEX_EAGAIN) { return rc; }
    }
    return PEX_EIO;
}

static int pio_get_wait(uint32_t *word) {
    for (int i = 0; i < 100000; i++) {
        if (pex_avail(pex_pio_levels)) {
            uint32_t rx = 0;
            if (pex_pio_levels(s_handle, NULL, &rx) == PEX_OK && rx == 0u) { continue; }
        }
        int rc = pex_pio_get(s_handle, word);
        if (rc == PEX_OK) { return PEX_OK; }
        if (rc != PEX_EAGAIN) { return rc; }
    }
    return PEX_EIO;
}

static int pio_shift_out(uint32_t tx, int nbits) {
    if (nbits < 1 || nbits > 32) { return PEX_EINVAL; }
    uint32_t cmd = (uint32_t)(nbits - 1) | (1u << 8);
    int rc = pio_put_wait(cmd);
    if (rc < 0) { return rc; }
    return pio_put_wait(tx);
}

static int pio_shift_in(int nbits, uint32_t *rx) {
    if (nbits < 1 || nbits > 32) { return PEX_EINVAL; }
    uint32_t cmd = (uint32_t)(nbits - 1);
    int rc = pio_put_wait(cmd);
    if (rc < 0) { return rc; }
    uint32_t raw = 0;
    rc = pio_get_wait(&raw);
    if (rc < 0) { return rc; }
    if (rx) { *rx = (nbits < 32) ? (raw >> (32 - nbits)) : raw; }
    return PEX_OK;
}

static int pio_init_phy(const swd_phy_cfg_t *cfg) {
    if (!pex_has(PEX_GROUP_PIO) || !pex_avail(pex_pio_load) || !pex_avail(pex_pio_init)) {
        return PEX_ENOTSUP;
    }
    if (!cfg || cfg->swclk_pin == cfg->swdio_pin) { return PEX_EINVAL; }
    if (cfg->nreset_pin >= 0) {
        if ((uint8_t)cfg->nreset_pin == cfg->swclk_pin || (uint8_t)cfg->nreset_pin == cfg->swdio_pin) {
            return PEX_EINVAL;
        }
        if (!pex_has(PEX_GROUP_GPIO) || !pex_avail(pex_gpio_claim)) { return PEX_ENOTSUP; }
    }

    uint8_t pins[2] = { cfg->swclk_pin, cfg->swdio_pin };
    int h = pex_pio_load(pins, 2, SWD_PIO_PROG, sizeof(SWD_PIO_PROG) / sizeof(SWD_PIO_PROG[0]));
    if (h < 0) { return h; }

    s_handle = h;
    s_cfg = *cfg;
    int rc = pio_apply_cfg(cfg->freq_khz ? cfg->freq_khz : CONFIG_SWD_DEFAULT_CLK_KHZ);
    if (rc < 0) {
        pex_pio_release(s_handle);
        s_handle = -1;
        return rc;
    }
    if (cfg->nreset_pin >= 0) {
        rc = pex_gpio_claim((uint8_t)cfg->nreset_pin, PEX_GPIO_IN | PEX_GPIO_PULL_UP);
        if (rc < 0) {
            pex_pio_release(s_handle);
            s_handle = -1;
            return rc;
        }
    }
    rc = pex_pio_enable(s_handle, 1);
    if (rc < 0) {
        if (cfg->nreset_pin >= 0) { pex_gpio_release((uint8_t)cfg->nreset_pin); }
        pex_pio_release(s_handle);
        s_handle = -1;
        return rc;
    }
    return PEX_OK;
}

static void pio_deinit_phy(void) {
    if (s_handle >= 0) {
        pex_pio_enable(s_handle, 0);
        pex_pio_release(s_handle);
        s_handle = -1;
    }
    if (s_cfg.nreset_pin >= 0 && pex_avail(pex_gpio_release)) {
        pex_gpio_release((uint8_t)s_cfg.nreset_pin);
    }
}

static int pio_set_freq(uint32_t khz) {
    if (s_handle < 0) { return PEX_ESTATE; }
    pex_pio_enable(s_handle, 0);
    int rc = pio_apply_cfg(khz);
    pex_pio_enable(s_handle, 1);
    return rc;
}

static int pio_seq(uint32_t bits, int nbits) {
    if (s_handle < 0) { return PEX_ESTATE; }
    while (nbits > 0) {
        int chunk = nbits > 32 ? 32 : nbits;
        int rc = pio_shift_out(bits, chunk);
        if (rc < 0) { return rc; }
        bits = (chunk == 32) ? 0u : (bits >> chunk);
        nbits -= chunk;
    }
    return PEX_OK;
}

static int pio_line_reset(void) {
    if (s_handle < 0) { return PEX_ESTATE; }
    int rc = pio_shift_out(0xffffffffu, 32);
    if (rc < 0) { return rc; }
    rc = pio_shift_out(0xffffffffu, 24);
    if (rc < 0) { return rc; }
    return pio_shift_out(0u, 8);
}

static int pio_transfer_core(uint8_t req, uint32_t *data, uint8_t *ack_out, int check_ack) {
    if (s_handle < 0) { return PEX_ESTATE; }
    int rnw = (req >> 2) & 1u;
    uint32_t ack = 0;

    int rc = pio_shift_out(req, 8);
    if (rc < 0) { return rc; }
    /* 1-bit turnaround + 3-bit ACK = 4 input clocks */
    rc = pio_shift_in(4, &ack);
    if (rc < 0) { return rc; }
    ack = (ack >> 1) & 7u; /* bit 0 was Trn, bits [3:1] are ACK */
    if (ack_out) { *ack_out = (uint8_t)ack; }

    if (check_ack && ack != SWD_ACK_OK) {
        pio_shift_in(1, NULL);
        pio_shift_out(0u, 2);
        return PEX_EIO;
    }

    if (rnw) {
        uint32_t val = 0, par = 0;
        rc = pio_shift_in(32, &val);
        if (rc < 0) { return rc; }
        rc = pio_shift_in(1, &par);
        if (rc < 0) { return rc; }
        pio_shift_in(1, NULL);
        pio_shift_out(0u, 2);
        if ((par & 1u) != swd_parity32(val)) { return PEX_ECRC; }
        if (data) { *data = val; }
    } else {
        uint32_t val = data ? *data : 0u;
        uint32_t par = swd_parity32(val);
        rc = pio_shift_in(1, NULL);
        if (rc < 0) { return rc; }
        rc = pio_shift_out(val, 32);
        if (rc < 0) { return rc; }
        /* Parity bit + 4 zero idle cycles combined into one 5-bit FIFO command */
        pio_shift_out(par & 1u, 5);
    }
    return PEX_OK;
}

static int pio_transfer(uint8_t req, uint32_t *data, uint8_t *ack_out) {
    return pio_transfer_core(req, data, ack_out, 1);
}

static int pio_write_noack(uint8_t req, uint32_t data) {
    return pio_transfer_core(req, &data, NULL, 0);
}

static int pio_set_nreset(int asserted) {
    if (s_handle < 0) { return PEX_ESTATE; }
    if (s_cfg.nreset_pin < 0) { return PEX_ENOTSUP; }
    uint8_t p = (uint8_t)s_cfg.nreset_pin;
    if (asserted) {
        int rc = pex_gpio_put(p, 0);
        if (rc < 0) { return rc; }
        return pex_gpio_dir(p, 1);
    }
    return pex_gpio_dir(p, 0);
}

static int pio_cold_plug(void) {
    if (s_handle < 0) { return PEX_ESTATE; }
    if (s_cfg.nreset_pin < 0) { return PEX_ENOTSUP; }
    int rc = pio_set_nreset(1);
    if (rc < 0) { return rc; }
    if (pex_avail(pex_gpio_delay_ns)) { pex_gpio_delay_ns(2000000u); }
    rc = pio_set_nreset(0);
    if (pex_avail(pex_gpio_delay_ns)) { pex_gpio_delay_ns(5000000u); }
    return rc;
}

const swd_phy_ops_t swd_phy_pio = {
    .name = "pio",
    .init = pio_init_phy,
    .deinit = pio_deinit_phy,
    .set_freq_khz = pio_set_freq,
    .line_reset = pio_line_reset,
    .swd_seq = pio_seq,
    .transfer = pio_transfer,
    .write_noack = pio_write_noack,
    .set_nreset = pio_set_nreset,
    .cold_plug = pio_cold_plug,
};
#endif

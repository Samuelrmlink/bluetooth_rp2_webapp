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
PEX_WEAK_IMPORT(pex_pio_dma_tx);
PEX_WEAK_IMPORT(pex_pio_dma_idle);
PEX_WEAK_IMPORT(pex_board_cpu_hz);
PEX_WEAK_IMPORT(pex_gpio_claim);
PEX_WEAK_IMPORT(pex_gpio_release);
PEX_WEAK_IMPORT(pex_gpio_dir);
PEX_WEAK_IMPORT(pex_gpio_put);
PEX_WEAK_IMPORT(pex_gpio_delay_ns);

#ifdef PEX_HOST_SIDE
__attribute__((weak)) int pex_pio_dma_tx(int handle, const uint32_t *src, uint32_t nwords) {
    (void)handle; (void)src; (void)nwords; return PEX_ENOTSUP;
}
__attribute__((weak)) int pex_pio_dma_idle(int handle) {
    (void)handle; return PEX_ENOTSUP;
}
#endif

/*
 * 21-word PIO SWD transceiver (.side_set 1 on SWCLK; out/set/in on SWDIO, shift_right=1):
 *   Normal read:   word0 = (nbits - 1)                               -> pushes RX word
 *   Normal write:  word0 = (nbits - 1) | (1 << 8), word1 = tx
 *   Bulk SWD wr:   word0 = 7 | (3 << 8) | (req << 10), word1 = data  (8-bit req + 5-clk float + 32-bit data)
 *                  word2 = 4 | (1 << 8), word3 = parity & 1          (1-bit parity + 4 idle zeros)
 *
 *   0: pull block         side 0      ; pull cmd word
 *   1: out x, 8           side 0      ; X = nbits - 1 (bulk: 7)
 *   2: out y, 1           side 0      ; bit 8: 0 = read (Y=0), 1 = write or bulk
 *   3: jmp !y, 15         side 0      ; -> input path (Y=0 -> pushes RX)
 *   4: out y, 1           side 0      ; bit 9: 0 = normal write (Y=0), 1 = bulk req+float+data (Y=1)
 *   5: set pindirs, 1     side 0      ; SWDIO = output
 *   6: jmp !y, 10         side 0      ; Y==0 -> pull TX word at 10
 *   7: jmp 11             side 0      ; Y==1 -> shift 8-bit req inline from OSR[17:10]
 *   8: set x, 31          side 0      ; [entry from 19 after 5-clk float, Y=0] 32 data bits
 *   9: jmp 5              side 0      ; -> set pindirs,1 -> jmp !y,10 -> pull data -> write 32 bits
 *  10: pull block         side 0      ; pull TX word (normal write, or bulk 32-bit data)
 *  11: out pins, 1        side 0 [1]  ; write loop: SWCLK=0 (2 cyc)
 *  12: jmp x--, 11        side 1 [1]  ; SWCLK=1 (2 cyc), X+1 bits (4 PIO cyc/bit)
 *  13: jmp !y, 0          side 0      ; Y==0 -> done (normal write or bulk 32-bit data)
 *  14: set x, 4           side 0      ; Y==1 -> 5 float clocks (1 Trn + 3 ACK + 1 Trn)
 *  15: set pindirs, 0     side 0      ; input path (Y=0: read+push; Y=1: float no-push)
 *  16: nop                side 0 [1]  ; SWCLK=0 (2 cyc)
 *  17: in pins, 1         side 0      ; SWCLK=0 (3rd cyc low, sample SWDIO)
 *  18: jmp x--, 16        side 1 [1]  ; SWCLK=1 (2 cyc), X+1 bits (5 PIO cyc/bit)
 *  19: jmp y--, 8         side 0      ; Y==1 -> Y=0, jump to 8 (no push); Y==0 -> fall through
 *  20: push block         side 0      ; normal read -> push ISR, wraps to 0
 *
 * pio_res_program() relocates JMP targets (w & 0xe000 == 0) automatically.
 */
static const uint16_t SWD_PIO_PROG[21] = {
    0x80a0, 0x6028, 0x6041, 0x006f,
    0x6041, 0xe081, 0x006a, 0x000b,
    0xe03f, 0x0005, 0x80a0, 0x6101,
    0x114b, 0x0060, 0xe024, 0xe080,
    0xa142, 0x4001, 0x1150, 0x0088,
    0x8020,
};

#define SWD_PIO_BURST_WORDS_PER_XFER 4u
#define SWD_PIO_DMA_MAX_XFERS        64u
/* Static RW/BSS DMA bounce buffer (1024 B): pio_dma_tx requires src inside module rw..rw_end. */
static uint32_t s_dma_buf[SWD_PIO_DMA_MAX_XFERS * SWD_PIO_BURST_WORDS_PER_XFER];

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

static int pio_wait_dma_idle(void) {
    uint32_t t0 = pex_ms();
    for (uint32_t i = 0; i < 10000000u; i++) {
        int idle = pex_pio_dma_idle(s_handle);
        if (idle < 0) { return idle; }
        if (idle == 1) { return PEX_OK; }
        if ((i & 0xFFu) == 0xFFu && (uint32_t)(pex_ms() - t0) > 2000u) {
            return PEX_EIO;
        }
    }
    return PEX_EIO;
}

static int pio_wait_tx_empty(void) {
    if (!pex_avail(pex_pio_levels)) { return PEX_OK; }
    uint32_t t0 = pex_ms();
    for (uint32_t i = 0; i < 10000000u; i++) {
        uint32_t tx = 0;
        int rc = pex_pio_levels(s_handle, &tx, NULL);
        if (rc < 0) { return rc; }
        if (tx == 0u) { return PEX_OK; }
        if ((i & 0xFFu) == 0xFFu && (uint32_t)(pex_ms() - t0) > 2000u) {
            return PEX_EIO;
        }
    }
    return PEX_EIO;
}

static int pio_write_burst(uint8_t req, const uint32_t *words, uint32_t nwords) {
    if (s_handle < 0) { return PEX_ESTATE; }
    if (nwords == 0u) { return PEX_OK; }
    if (!words) { return PEX_EINVAL; }
    if (!pex_avail(pex_pio_dma_tx) || !pex_avail(pex_pio_dma_idle)) {
        return PEX_ENOTSUP;
    }

    const uint32_t hdr_word = 7u | (3u << 8) | ((uint32_t)req << 10);
    const uint32_t par_cmd  = 4u | (1u << 8);

    uint32_t done = 0;
    while (done < nwords) {
        uint32_t batch = nwords - done;
        if (batch > SWD_PIO_DMA_MAX_XFERS) { batch = SWD_PIO_DMA_MAX_XFERS; }
        uint32_t *dst = s_dma_buf;
        for (uint32_t i = 0; i < batch; i++) {
            uint32_t v = words[done + i];
            dst[0] = hdr_word;
            dst[1] = v;
            dst[2] = par_cmd;
            dst[3] = (uint32_t)swd_parity32(v);
            dst += SWD_PIO_BURST_WORDS_PER_XFER;
        }
        int rc = pex_pio_dma_tx(s_handle, s_dma_buf, batch * SWD_PIO_BURST_WORDS_PER_XFER);
        if (rc < 0) { return rc; }
        rc = pio_wait_dma_idle();
        if (rc < 0) { return rc; }
        done += batch;
    }

    /* Wait for TX FIFO to drain, then push 8 trailing idle zero clocks and wait
     * for them to enter OSR and clock out onto SWCLK/SWDIO before DP_CTRL_STAT read. */
    int rc = pio_wait_tx_empty();
    if (rc < 0) { return rc; }
    rc = pio_shift_out(0u, 8);
    if (rc < 0) { return rc; }
    rc = pio_wait_tx_empty();
    if (rc < 0) { return rc; }
    if (pex_avail(pex_gpio_delay_ns)) {
        uint32_t khz = s_cfg.freq_khz ? s_cfg.freq_khz : 1000u;
        pex_gpio_delay_ns(10000000u / khz);
    }
    return PEX_OK;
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

PEX_PTR_TABLE swd_phy_ops_t swd_phy_pio = {
    .name = "pio",
    .init = pio_init_phy,
    .deinit = pio_deinit_phy,
    .set_freq_khz = pio_set_freq,
    .line_reset = pio_line_reset,
    .swd_seq = pio_seq,
    .transfer = pio_transfer,
    .write_noack = pio_write_noack,
    .write_burst = pio_write_burst,
    .set_nreset = pio_set_nreset,
    .cold_plug = pio_cold_plug,
};
#endif

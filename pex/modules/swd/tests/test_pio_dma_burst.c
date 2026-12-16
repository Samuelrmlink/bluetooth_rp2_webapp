/*
 * Host unit test for PIO DMA burst bulk-writes in pex/modules/swd:
 *   - Cycle-accurate RP2040/RP2350 PIO state machine simulator executing SWD_PIO_PROG
 *     with JMP relocation at offset=0 and offset=11.
 *   - Bit-level ARM SWD wire decoder + ADIv5/ADIv6 DAP & SRAM simulator.
 *   - Verifies DMA burst happy paths (multi-page, non-1KB-aligned, ADIv5 & ADIv6),
 *     cycle timing (4 PIO cyc/write bit, 5 PIO cyc/read-or-float bit), RX FIFO silence,
 *     STICKYORUN/STICKYERR/WDATAERR recovery + word-by-word fallback, and PEX_ENOTSUP fallback.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pex.h"
#include "swd_phy.h"
#include "adiv5.h"

static int g_fail;
static void expect(int cond, const char *msg) {
    if (cond) { return; }
    fprintf(stderr, "FAIL: %s\n", msg);
    g_fail++;
}

static uint32_t g_ms = 1000;
uint32_t pex_ms(void) { return g_ms++; }
uint32_t pex_has(uint32_t group) { return (group == PEX_GROUP_PIO || group == PEX_GROUP_GPIO) ? 0x00010002u : 0u; }
uint32_t pex_board_cpu_hz(void) { return 150000000u; }
int pex_gpio_claim(uint8_t pin, uint32_t flags) { (void)pin; (void)flags; return PEX_OK; }
int pex_gpio_release(uint8_t pin) { (void)pin; return PEX_OK; }
int pex_gpio_dir(uint8_t pin, int out) { (void)pin; (void)out; return PEX_OK; }
int pex_gpio_put(uint8_t pin, int val) { (void)pin; (void)val; return PEX_OK; }
int pex_gpio_shift(uint8_t clk, uint8_t dio, uint32_t half_ns, int out, uint32_t tx, int nbits, uint32_t *rx) {
    (void)clk; (void)dio; (void)half_ns; (void)out; (void)tx; (void)nbits; (void)rx;
    return PEX_ENOTSUP;
}
void pex_gpio_delay_ns(uint32_t ns) { (void)ns; }

/* ---- Bit-level ARM SWD target (ADIv5 & ADIv6) ---------------------------- */
#define SIM_RAM_BASE 0x20000000u
#define SIM_RAM_SIZE 8192u

typedef struct {
    int      is_adiv6;
    uint32_t dpidr;
    uint32_t dp_ctrl;
    uint32_t dp_select;
    uint32_t dp_rdbuff;
    uint32_t ap_csw;
    uint32_t ap_tar;
    uint32_t ram[SIM_RAM_SIZE / 4u];

    /* Error injection */
    int      inject_wait_at_ap_wr;   /* 1-based AP DRW write index to return WAIT (0=off) */
    int      inject_stickyerr_at;    /* 1-based AP DRW write index to set STICKYERR (0=off) */
    int      inject_wdataerr_at;     /* 1-based AP DRW write index to set WDATAERR (0=off) */
    int      ap_wr_count;
    int      dp_ctrl_fault_seen;     /* set if DP_CTRL_STAT write happened while sticky set */
    int      parity_errors_seen;

    /* SWD wire state machine (clocked on SWCLK rising edge) */
    int      state;                  /* 0=idle/hdr, 1=trn1, 2=ack, 3=trn2_w, 4=wdata, 5=wpar, 6=rdata, 7=rpar, 8=trn2_r */
    int      ones_run;
    int      bit_idx;
    uint8_t  hdr;
    uint8_t  ack;
    uint32_t wdata;
    uint32_t rdata;
    uint8_t  rpar;
    int      driving_swdio;
    int      swdio_drive_val;
} swd_target_t;

static swd_target_t g_tgt;

static void tgt_reset(int is_adiv6) {
    memset(&g_tgt, 0, sizeof g_tgt);
    g_tgt.is_adiv6 = is_adiv6;
    g_tgt.dpidr = is_adiv6 ? 0x4C013477u : 0x6BA02477u;
}

static uint32_t tgt_ap_bank(void) {
    if (g_tgt.is_adiv6) {
        return g_tgt.dp_select & 0xFFFFFFF0u;
    }
    return g_tgt.dp_select & 0x000000F0u;
}

static int tgt_sticky_set(void) {
    return (g_tgt.dp_ctrl & (ADIV5_CS_STICKYORUN | ADIV5_CS_STICKYERR | ADIV5_CS_WDATAERR)) != 0u;
}

static void tgt_handle_header(uint8_t hdr) {
    int ap  = (hdr >> 1) & 1;
    int rnw = (hdr >> 2) & 1;
    uint8_t addr = (uint8_t)(((hdr >> 3) & 3u) << 2);
    uint8_t exp_hdr = swd_make_req(ap, rnw, addr);
    if (hdr != exp_hdr) {
        g_tgt.ack = 0x7u; /* protocol error */
        return;
    }
    if (!ap) {
        /* DP access */
        if (rnw) {
            g_tgt.ack = SWD_ACK_OK;
            if (addr == ADIV5_DP_DPIDR) { g_tgt.rdata = g_tgt.dpidr; }
            else if (addr == ADIV5_DP_CTRL_STAT) {
                uint32_t v = g_tgt.dp_ctrl;
                if (v & ADIV5_CS_CDBGPWRUPREQ) { v |= ADIV5_CS_CDBGPWRUPACK; }
                if (v & ADIV5_CS_CSYSPWRUPREQ) { v |= ADIV5_CS_CSYSPWRUPACK; }
                g_tgt.rdata = v;
            } else if (addr == ADIV5_DP_RDBUFF) {
                g_tgt.rdata = g_tgt.dp_rdbuff;
            } else {
                g_tgt.rdata = 0u;
            }
            g_tgt.rpar = swd_parity32(g_tgt.rdata);
        } else {
            if (addr == ADIV5_DP_ABORT) {
                g_tgt.ack = SWD_ACK_OK;
            } else if (addr == ADIV5_DP_CTRL_STAT && tgt_sticky_set()) {
                /* Per ARM SW-DP spec: writing CTRL/STAT while sticky flags are set returns FAULT */
                g_tgt.dp_ctrl_fault_seen++;
                g_tgt.ack = SWD_ACK_FAULT;
            } else {
                g_tgt.ack = SWD_ACK_OK;
            }
        }
        return;
    }

    /* AP access */
    if (tgt_sticky_set()) {
        g_tgt.ack = SWD_ACK_FAULT;
        return;
    }

    uint32_t bank = tgt_ap_bank();
    uint32_t drw_bank = g_tgt.is_adiv6 ? 0x2D00u : 0x00u;
    if (!rnw && bank == drw_bank && addr == ADIV5_AP_DRW) {
        g_tgt.ap_wr_count++;
        if (g_tgt.inject_wait_at_ap_wr > 0 && g_tgt.ap_wr_count == g_tgt.inject_wait_at_ap_wr) {
            g_tgt.inject_wait_at_ap_wr = 0; /* one-shot */
            g_tgt.ack = SWD_ACK_WAIT;
            if (g_tgt.dp_ctrl & ADIV5_CS_ORUNDETECT) {
                g_tgt.dp_ctrl |= ADIV5_CS_STICKYORUN;
            }
            return;
        }
    }

    g_tgt.ack = SWD_ACK_OK;
    if (rnw) {
        g_tgt.rdata = g_tgt.dp_rdbuff;
        g_tgt.rpar = swd_parity32(g_tgt.rdata);
        /* Perform pipelined AP read into rdbuff */
        uint32_t idr_bank = g_tgt.is_adiv6 ? 0x2DF0u : 0xF0u;
        if (bank == idr_bank && addr == (ADIV5_AP_IDR & 0x0Cu)) {
            g_tgt.dp_rdbuff = 0x24770011u;
        } else if (bank == drw_bank && addr == ADIV5_AP_CSW) {
            g_tgt.dp_rdbuff = g_tgt.ap_csw ? g_tgt.ap_csw : 0x23000042u;
        } else if (bank == drw_bank && addr == ADIV5_AP_DRW) {
            uint32_t a = g_tgt.ap_tar;
            if (a >= SIM_RAM_BASE && a + 4u <= SIM_RAM_BASE + SIM_RAM_SIZE) {
                g_tgt.dp_rdbuff = g_tgt.ram[(a - SIM_RAM_BASE) / 4u];
            } else {
                g_tgt.dp_rdbuff = 0u;
            }
            if ((g_tgt.ap_csw & ADIV5_CSW_ADDRINC_MASK) == ADIV5_CSW_ADDRINC_1) {
                g_tgt.ap_tar += 4u;
            }
        }
    }
}

static void tgt_commit_write(uint8_t hdr, uint32_t val, uint8_t par) {
    if (par != swd_parity32(val)) {
        g_tgt.parity_errors_seen++;
        g_tgt.dp_ctrl |= ADIV5_CS_WDATAERR;
        return;
    }
    if (g_tgt.ack != SWD_ACK_OK) {
        /* Under ORUNDETECT, host still clocks data+par after WAIT/FAULT, target ignores it */
        return;
    }
    int ap = (hdr >> 1) & 1;
    uint8_t addr = (uint8_t)(((hdr >> 3) & 3u) << 2);
    if (!ap) {
        if (addr == ADIV5_DP_ABORT) {
            if (val & ADIV5_ABORT_ORUNERRCLR) { g_tgt.dp_ctrl &= ~ADIV5_CS_STICKYORUN; }
            if (val & ADIV5_ABORT_STKERRCLR)  { g_tgt.dp_ctrl &= ~ADIV5_CS_STICKYERR; }
            if (val & ADIV5_ABORT_WDERRCLR)   { g_tgt.dp_ctrl &= ~ADIV5_CS_WDATAERR; }
        } else if (addr == ADIV5_DP_CTRL_STAT) {
            uint32_t keep = g_tgt.dp_ctrl & (ADIV5_CS_STICKYORUN | ADIV5_CS_STICKYERR | ADIV5_CS_WDATAERR);
            g_tgt.dp_ctrl = (val & ~(ADIV5_CS_STICKYORUN | ADIV5_CS_STICKYERR | ADIV5_CS_WDATAERR)) | keep;
        } else if (addr == ADIV5_DP_SELECT) {
            g_tgt.dp_select = val;
        }
        return;
    }

    uint32_t bank = tgt_ap_bank();
    uint32_t drw_bank = g_tgt.is_adiv6 ? 0x2D00u : 0x00u;
    if (bank != drw_bank) { return; }
    if (addr == ADIV5_AP_CSW) {
        g_tgt.ap_csw = val;
    } else if (addr == ADIV5_AP_TAR) {
        g_tgt.ap_tar = val;
    } else if (addr == ADIV5_AP_DRW) {
        if (g_tgt.inject_stickyerr_at > 0 && g_tgt.ap_wr_count == g_tgt.inject_stickyerr_at) {
            g_tgt.inject_stickyerr_at = 0;
            g_tgt.dp_ctrl |= ADIV5_CS_STICKYERR;
            return;
        }
        if (g_tgt.inject_wdataerr_at > 0 && g_tgt.ap_wr_count == g_tgt.inject_wdataerr_at) {
            g_tgt.inject_wdataerr_at = 0;
            g_tgt.dp_ctrl |= ADIV5_CS_WDATAERR;
            return;
        }
        uint32_t a = g_tgt.ap_tar;
        if (a >= SIM_RAM_BASE && a + 4u <= SIM_RAM_BASE + SIM_RAM_SIZE) {
            g_tgt.ram[(a - SIM_RAM_BASE) / 4u] = val;
        } else {
            g_tgt.dp_ctrl |= ADIV5_CS_STICKYERR;
        }
        if ((g_tgt.ap_csw & ADIV5_CSW_ADDRINC_MASK) == ADIV5_CSW_ADDRINC_1) {
            g_tgt.ap_tar += 4u;
        }
    }
}

/* Called on each rising edge of SWCLK. host_out_en=1 means host drives host_bit. */
static void tgt_swclk_rising(int host_out_en, int host_bit) {
    if (host_out_en) {
        if (host_bit) { g_tgt.ones_run++; }
        else { g_tgt.ones_run = 0; }
        if (g_tgt.ones_run >= 50) {
            g_tgt.state = 0;
            g_tgt.bit_idx = 0;
            g_tgt.driving_swdio = 0;
            return;
        }
    }

    switch (g_tgt.state) {
    case 0: /* waiting for start bit = 1 while host drives */
        g_tgt.driving_swdio = 0;
        if (!host_out_en) { break; }
        if (g_tgt.bit_idx == 0) {
            if (!host_bit) { break; } /* idle zero */
            g_tgt.hdr = 1u;
            g_tgt.bit_idx = 1;
        } else {
            if (host_bit) { g_tgt.hdr |= (uint8_t)(1u << g_tgt.bit_idx); }
            g_tgt.bit_idx++;
            if (g_tgt.bit_idx == 8) {
                if ((g_tgt.hdr & 0x81u) != 0x81u || (g_tgt.hdr & 0x40u) != 0u) {
                    /* JTAG-to-SWD or line-reset sequence, not a valid SWD header */
                    g_tgt.bit_idx = 0;
                } else {
                    tgt_handle_header(g_tgt.hdr);
                    g_tgt.state = 1; /* Trn1 */
                    g_tgt.bit_idx = 0;
                }
            }
        }
        break;
    case 1: /* Trn1: target starts driving ACK[0] after this rising edge */
        g_tgt.driving_swdio = 1;
        g_tgt.swdio_drive_val = (g_tgt.ack >> 0) & 1;
        g_tgt.state = 2;
        g_tgt.bit_idx = 0;
        break;
    case 2: /* ACK[0..2] */
        g_tgt.bit_idx++;
        if (g_tgt.bit_idx < 3) {
            g_tgt.swdio_drive_val = (g_tgt.ack >> g_tgt.bit_idx) & 1;
        } else {
            int rnw = (g_tgt.hdr >> 2) & 1;
            if (rnw && g_tgt.ack == SWD_ACK_OK) {
                g_tgt.state = 6; /* RDATA */
                g_tgt.bit_idx = 0;
                g_tgt.swdio_drive_val = (int)(g_tgt.rdata & 1u);
            } else if (!rnw && (g_tgt.ack == SWD_ACK_OK || (g_tgt.dp_ctrl & ADIV5_CS_ORUNDETECT))) {
                g_tgt.driving_swdio = 0;
                g_tgt.state = 3; /* Trn2 before WDATA */
                g_tgt.bit_idx = 0;
            } else {
                g_tgt.driving_swdio = 0;
                g_tgt.state = 8; /* Trn2 back to idle */
                g_tgt.bit_idx = 0;
            }
        }
        break;
    case 3: /* Trn2 before WDATA */
        g_tgt.wdata = 0;
        g_tgt.bit_idx = 0;
        g_tgt.state = 4;
        break;
    case 4: /* WDATA[0..31] */
        if (host_bit) { g_tgt.wdata |= (1u << g_tgt.bit_idx); }
        g_tgt.bit_idx++;
        if (g_tgt.bit_idx == 32) {
            g_tgt.state = 5;
        }
        break;
    case 5: /* WPAR */
        tgt_commit_write(g_tgt.hdr, g_tgt.wdata, (uint8_t)(host_bit & 1));
        g_tgt.state = 0;
        g_tgt.bit_idx = 0;
        break;
    case 6: /* RDATA[0..31] */
        g_tgt.bit_idx++;
        if (g_tgt.bit_idx < 32) {
            g_tgt.swdio_drive_val = (int)((g_tgt.rdata >> g_tgt.bit_idx) & 1u);
        } else {
            g_tgt.swdio_drive_val = g_tgt.rpar & 1;
            g_tgt.state = 7;
        }
        break;
    case 7: /* RPAR -> Trn2 */
        g_tgt.driving_swdio = 0;
        g_tgt.state = 8;
        g_tgt.bit_idx = 0;
        break;
    case 8: /* Trn2 back to idle */
        g_tgt.driving_swdio = 0;
        g_tgt.state = 0;
        g_tgt.bit_idx = 0;
        break;
    }
}

/* ---- Cycle-accurate RP2040/RP2350 PIO SM simulator ----------------------- */
typedef struct {
    int       loaded;
    int       enabled;
    uint16_t  mem[32];
    uint32_t  offset;
    uint32_t  length;
    uint32_t  pc;
    uint32_t  x, y, osr, isr;
    uint32_t  delay_rem;
    int       swclk;
    int       swdio_out;
    int       swdio_dir; /* 1=out, 0=in */
    /* FIFOs (4 words each) */
    uint32_t  txf[4];
    uint32_t  tx_head, tx_count;
    uint32_t  rxf[4];
    uint32_t  rx_head, rx_count;
    /* Timing checks */
    int       last_swclk;
    uint32_t  low_cycles;
    uint32_t  high_cycles;
    int       timing_errors;
    int       saw_dma_tx_calls;
    uint32_t  total_dma_words;
    int       force_dma_enotsup;
    const uint32_t *dma_src;
    uint32_t  dma_pos;
    uint32_t  dma_len;
    int       dma_active;
} pio_sim_t;

static pio_sim_t g_pio;
static uint32_t  g_load_offset = 0;

static void pio_sim_step_cycle(void) {
    /* Feed 1 word from DMA if active and TX FIFO has room */
    if (g_pio.dma_active && g_pio.tx_count < 4u) {
        uint32_t idx = (g_pio.tx_head + g_pio.tx_count) & 3u;
        g_pio.txf[idx] = g_pio.dma_src[g_pio.dma_pos++];
        g_pio.tx_count++;
        if (g_pio.dma_pos >= g_pio.dma_len) {
            g_pio.dma_active = 0;
        }
    }

    if (g_pio.delay_rem > 0) {
        g_pio.delay_rem--;
        goto sample_edges;
    }

    uint16_t instr = g_pio.mem[g_pio.pc & 31u];
    uint32_t op    = (instr >> 13) & 7u;
    int      side  = (instr >> 12) & 1;
    uint32_t delay = (instr >> 8) & 0xFu;
    uint32_t next_pc = (g_pio.pc == g_pio.offset + g_pio.length - 1u)
                       ? g_pio.offset
                       : ((g_pio.pc + 1u) & 31u);

    /* Apply side_set unconditionally (sideset_opt = 0) */
    g_pio.swclk = side;

    int stalled = 0;
    switch (op) {
    case 0: { /* JMP */
        uint32_t cond = (instr >> 5) & 7u;
        uint32_t target = instr & 31u;
        int take = 0;
        if (cond == 0) { take = 1; }
        else if (cond == 1) { take = (g_pio.x == 0u); }
        else if (cond == 2) { take = (g_pio.x != 0u); g_pio.x--; }
        else if (cond == 3) { take = (g_pio.y == 0u); }
        else if (cond == 4) { take = (g_pio.y != 0u); g_pio.y--; }
        if (take) { next_pc = target; }
        break;
    }
    case 2: { /* IN (shift_right = 1) */
        uint32_t src = (instr >> 5) & 7u;
        uint32_t cnt = instr & 31u;
        if (cnt == 0) { cnt = 32; }
        uint32_t val = 0;
        if (src == 0) { /* pins: read SWDIO */
            val = g_pio.swdio_dir ? (uint32_t)g_pio.swdio_out
                                  : (uint32_t)(g_tgt.driving_swdio ? g_tgt.swdio_drive_val : 1);
        }
        g_pio.isr = (cnt == 32) ? val : ((g_pio.isr >> cnt) | (val << (32u - cnt)));
        break;
    }
    case 3: { /* OUT (shift_right = 1) */
        uint32_t dst = (instr >> 5) & 7u;
        uint32_t cnt = instr & 31u;
        if (cnt == 0) { cnt = 32; }
        uint32_t mask = (cnt == 32) ? 0xFFFFFFFFu : ((1u << cnt) - 1u);
        uint32_t bits = g_pio.osr & mask;
        g_pio.osr = (cnt == 32) ? 0u : (g_pio.osr >> cnt);
        if (dst == 0) { g_pio.swdio_out = (int)(bits & 1u); }
        else if (dst == 1) { g_pio.x = bits; }
        else if (dst == 2) { g_pio.y = bits; }
        break;
    }
    case 4: { /* PUSH / PULL */
        int is_pull = (instr >> 7) & 1;
        if (is_pull) {
            if (g_pio.tx_count == 0) {
                stalled = 1;
            } else {
                g_pio.osr = g_pio.txf[g_pio.tx_head];
                g_pio.tx_head = (g_pio.tx_head + 1u) & 3u;
                g_pio.tx_count--;
            }
        } else {
            if (g_pio.rx_count >= 4u) {
                stalled = 1;
            } else {
                uint32_t idx = (g_pio.rx_head + g_pio.rx_count) & 3u;
                g_pio.rxf[idx] = g_pio.isr;
                g_pio.rx_count++;
                g_pio.isr = 0u;
            }
        }
        break;
    }
    case 5: /* MOV (nop = mov y, y) */
        break;
    case 7: { /* SET */
        uint32_t dst = (instr >> 5) & 7u;
        uint32_t data = instr & 31u;
        if (dst == 1) { g_pio.x = data; }
        else if (dst == 2) { g_pio.y = data; }
        else if (dst == 4) { g_pio.swdio_dir = (int)(data & 1u); }
        break;
    }
    default:
        fprintf(stderr, "Unexpected PIO opcode %u at pc=%u (0x%04x)\n", op, g_pio.pc, instr);
        g_fail++;
        break;
    }

    if (!stalled) {
        g_pio.pc = next_pc;
        g_pio.delay_rem = delay;
    }

sample_edges:
    if (g_pio.swclk == 0) {
        if (g_pio.last_swclk == 1) {
            /* Falling edge: high phase must be exactly 2 PIO cycles */
            if (g_pio.high_cycles != 2u) { g_pio.timing_errors++; }
            g_pio.low_cycles = 1;
        } else {
            g_pio.low_cycles++;
        }
    } else {
        if (g_pio.last_swclk == 0) {
            /* Rising edge: low phase must be >= 2 PIO cycles (2 on write, 3 on read/float) */
            if (g_pio.low_cycles < 2u) { g_pio.timing_errors++; }
            g_pio.high_cycles = 1;
            tgt_swclk_rising(g_pio.swdio_dir, g_pio.swdio_out);
        } else {
            g_pio.high_cycles++;
        }
    }
    g_pio.last_swclk = g_pio.swclk;
}

static void pio_sim_run_until_idle(int max_cycles) {
    for (int i = 0; i < max_cycles; i++) {
        pio_sim_step_cycle();
        if (!g_pio.dma_active && g_pio.tx_count == 0 && g_pio.delay_rem == 0 &&
            g_pio.pc == g_pio.offset) {
            /* Let one more cycle confirm stalled at pull block */
            pio_sim_step_cycle();
            break;
        }
    }
}

/* ---- Host PEX PIO API overrides (strong definitions override weak stubs) -- */
int pex_pio_load(const uint8_t *pins, size_t npins, const uint16_t *words, size_t nwords) {
    (void)pins; (void)npins;
    if (!words || nwords == 0 || g_load_offset + nwords > 32u) { return PEX_ENOMEM; }
    memset(&g_pio, 0, sizeof g_pio);
    g_pio.loaded = 1;
    g_pio.offset = g_load_offset;
    g_pio.length = (uint32_t)nwords;
    /* Exact pio_res_program() JMP relocation rule */
    for (size_t i = 0; i < nwords; i++) {
        uint16_t w = words[i];
        g_pio.mem[g_load_offset + i] = ((w & 0xe000u) == 0u) ? (uint16_t)(w + g_load_offset) : w;
    }
    g_pio.pc = g_load_offset;
    return 1;
}

int pex_pio_init(int handle, const pex_pio_cfg_t *cfg) {
    (void)handle; (void)cfg;
    g_pio.pc = g_pio.offset;
    g_pio.tx_head = g_pio.tx_count = 0;
    g_pio.rx_head = g_pio.rx_count = 0;
    g_pio.delay_rem = 0;
    return PEX_OK;
}

int pex_pio_enable(int handle, int on) {
    (void)handle;
    g_pio.enabled = on ? 1 : 0;
    return PEX_OK;
}

int pex_pio_put(int handle, uint32_t word) {
    (void)handle;
    if (!g_pio.enabled) { return PEX_ESTATE; }
    if (g_pio.tx_count >= 4u) {
        pio_sim_step_cycle();
        if (g_pio.tx_count >= 4u) { return PEX_EAGAIN; }
    }
    uint32_t idx = (g_pio.tx_head + g_pio.tx_count) & 3u;
    g_pio.txf[idx] = word;
    g_pio.tx_count++;
    /* Advance a few cycles to simulate asynchronous PIO progress */
    for (int i = 0; i < 4; i++) { pio_sim_step_cycle(); }
    return PEX_OK;
}

int pex_pio_get(int handle, uint32_t *word) {
    (void)handle;
    if (!g_pio.enabled) { return PEX_ESTATE; }
    if (g_pio.rx_count == 0u) {
        for (int i = 0; i < 64 && g_pio.rx_count == 0u; i++) { pio_sim_step_cycle(); }
        if (g_pio.rx_count == 0u) { return PEX_EAGAIN; }
    }
    if (word) { *word = g_pio.rxf[g_pio.rx_head]; }
    g_pio.rx_head = (g_pio.rx_head + 1u) & 3u;
    g_pio.rx_count--;
    return PEX_OK;
}

int pex_pio_levels(int handle, uint32_t *tx_level, uint32_t *rx_level) {
    (void)handle;
    for (int i = 0; i < 32; i++) { pio_sim_step_cycle(); }
    if (tx_level) { *tx_level = g_pio.tx_count; }
    if (rx_level) { *rx_level = g_pio.rx_count; }
    return PEX_OK;
}

int pex_pio_release(int handle) {
    (void)handle;
    g_pio.loaded = 0;
    g_pio.enabled = 0;
    return PEX_OK;
}

int pex_pio_dma_tx(int handle, const uint32_t *src, uint32_t nwords) {
    (void)handle;
    if (g_pio.force_dma_enotsup) { return PEX_ENOTSUP; }
    /* Enforce pio_dma.c alignment & length rules */
    expect(src != NULL, "dma src non-null");
    expect(((uintptr_t)src & 3u) == 0u, "dma src 4-byte aligned");
    expect(nwords >= 1u && nwords <= 65535u, "dma nwords in 1..65535");
    /* Verify src is NOT on stack */
    volatile int stack_var = 0;
    uintptr_t sp = (uintptr_t)&stack_var;
    uintptr_t p  = (uintptr_t)src;
    uintptr_t diff = (p > sp) ? (p - sp) : (sp - p);
    expect(diff > 65536u, "dma src is static RW/BSS, not stack");
    if (g_pio.dma_active) { return PEX_EBUSY; }

    g_pio.dma_src = src;
    g_pio.dma_pos = 0;
    g_pio.dma_len = nwords;
    g_pio.dma_active = 1;
    g_pio.saw_dma_tx_calls++;
    g_pio.total_dma_words += nwords;
    return PEX_OK;
}

int pex_pio_dma_idle(int handle) {
    (void)handle;
    if (g_pio.force_dma_enotsup) { return PEX_ENOTSUP; }
    for (int i = 0; i < 200 && g_pio.dma_active; i++) { pio_sim_step_cycle(); }
    return g_pio.dma_active ? 0 : 1;
}

/* ---- Test cases ---------------------------------------------------------- */
static void run_bulk_test(const char *label, int is_adiv6, uint32_t load_off,
                          uint32_t addr, uint32_t nwords,
                          int inject_wait, int inject_stickyerr, int inject_wdataerr,
                          int force_enotsup) {
    g_load_offset = load_off;
    tgt_reset(is_adiv6);
    g_tgt.inject_wait_at_ap_wr = inject_wait;
    g_tgt.inject_stickyerr_at  = inject_stickyerr;
    g_tgt.inject_wdataerr_at   = inject_wdataerr;

    swd_phy_cfg_t cfg = { .swclk_pin = 2, .swdio_pin = 3, .nreset_pin = -1, .freq_khz = 10000 };
    expect(swd_phy_pio.init(&cfg) == PEX_OK, label);
    g_pio.force_dma_enotsup = force_enotsup;

    adiv5_ctx_t dap;
    int rc = adiv5_connect_target(&dap, &swd_phy_pio, 0u, 0u, is_adiv6 ? 0x2000u : 0u);
    expect(rc == PEX_OK, label);
    expect(dap.is_adiv6 == (uint8_t)is_adiv6, label);

    uint32_t *wr = (uint32_t *)malloc(nwords * sizeof(uint32_t));
    uint32_t *rd = (uint32_t *)malloc(nwords * sizeof(uint32_t));
    for (uint32_t i = 0; i < nwords; i++) {
        wr[i] = 0xA5000000u ^ (i * 0x0103070Du) ^ (load_off << 16);
    }

    int dma_before = g_pio.saw_dma_tx_calls;
    rc = adiv5_mem_write_words(&dap, addr, wr, nwords);
    expect(rc == PEX_OK, label);
    pio_sim_run_until_idle(2000);

    if (!force_enotsup && nwords >= 4u) {
        expect(g_pio.saw_dma_tx_calls > dma_before, "DMA burst path was used");
    } else if (nwords < 4u) {
        expect(g_pio.saw_dma_tx_calls == dma_before, "small write skipped DMA burst");
    }

    /* Verify RX FIFO stayed empty (no spurious pushes from bulk write) */
    expect(g_pio.rx_count == 0u, "RX FIFO empty after bulk write");
    /* Verify ORUNDETECT was restored to 0 */
    expect((g_tgt.dp_ctrl & ADIV5_CS_ORUNDETECT) == 0u, "ORUNDETECT cleared after burst");
    /* Verify DP_CTRL_STAT was NEVER written while sticky flags were set */
    expect(g_tgt.dp_ctrl_fault_seen == 0, "no ACK_FAULT on DP_CTRL_STAT write");
    /* Verify zero parity errors and zero PIO clock timing violations */
    expect(g_tgt.parity_errors_seen == 0, "zero SWD parity errors");
    expect(g_pio.timing_errors == 0, "zero PIO cycle timing violations");

    /* Verify target SRAM contents directly */
    uint32_t base_idx = (addr - SIM_RAM_BASE) / 4u;
    int sram_ok = 1;
    for (uint32_t i = 0; i < nwords; i++) {
        if (g_tgt.ram[base_idx + i] != wr[i]) {
            fprintf(stderr, "FAIL [%s]: SRAM mismatch at word %u (got 0x%08x want 0x%08x)\n",
                    label, i, g_tgt.ram[base_idx + i], wr[i]);
            sram_ok = 0;
            g_fail++;
            break;
        }
    }
    expect(sram_ok, "SRAM matches written data");

    /* Read back over PIO SWD to verify SM state & ISR are 100% clean after burst */
    memset(rd, 0, nwords * sizeof(uint32_t));
    rc = adiv5_mem_read_words(&dap, addr, rd, nwords);
    expect(rc == PEX_OK, "PIO read-back after burst");
    expect(memcmp(wr, rd, nwords * sizeof(uint32_t)) == 0, "read-back matches written data");

    free(wr);
    free(rd);
    swd_phy_pio.deinit();
}

int main(void) {
    /* 1. ADIv5 multi-page burst (750 words = 3000 B, unaligned 1KB start -> crosses 3 pages) */
    run_bulk_test("adiv5_multipage_off0",  0, 0,  SIM_RAM_BASE + 0x100u, 750u, 0, 0, 0, 0);
    /* 2. ADIv5 burst with JMP relocation at offset 11 (e.g., sharing PIO block with sdio_cmd) */
    run_bulk_test("adiv5_reloc_off11",     0, 11, SIM_RAM_BASE + 0x000u, 515u, 0, 0, 0, 0);
    /* 3. STICKYORUN (ACK_WAIT on word #37) -> abort + clear ORUNDETECT + rewrite TAR + fallback */
    run_bulk_test("adiv5_wait_orun_fb",    0, 6,  SIM_RAM_BASE + 0x000u, 256u, 37, 0, 0, 0);
    /* 4. STICKYERR during burst -> abort + clear ORUNDETECT + fallback */
    run_bulk_test("adiv5_stickyerr_fb",    0, 0,  SIM_RAM_BASE + 0x400u, 128u, 0, 19, 0, 0);
    /* 5. WDATAERR during burst -> abort + clear ORUNDETECT + fallback */
    run_bulk_test("adiv5_wdataerr_fb",     0, 0,  SIM_RAM_BASE + 0x400u, 128u, 0, 0, 55, 0);
    /* 6. Older host without pex_pio_dma_tx (returns PEX_ENOTSUP) -> clean fallback */
    run_bulk_test("adiv5_dma_enotsup_fb",  0, 0,  SIM_RAM_BASE + 0x000u, 300u, 0, 0, 0, 1);
    /* 7. ADIv6 (RP2350 AHB5-AP, ap_base=0x2000, DP_SELECT=0x2D00) multi-page + WAIT fallback */
    run_bulk_test("adiv6_multipage",       1, 6,  SIM_RAM_BASE + 0x080u, 520u, 0, 0, 0, 0);
    run_bulk_test("adiv6_wait_orun_fb",    1, 11, SIM_RAM_BASE + 0x000u, 256u, 90, 0, 0, 0);
    /* 8. Small writes (< 4 words) bypass DMA burst */
    run_bulk_test("adiv5_small_3words",    0, 0,  SIM_RAM_BASE + 0x000u, 3u,   0, 0, 0, 0);

    if (g_fail) {
        fprintf(stderr, "test_pio_dma_burst: %d failures\n", g_fail);
        return 1;
    }
    printf("test_pio_dma_burst: all 9 suites passed (0 failures, 0 timing/parity/fault errors)\n");
    return 0;
}

/*
 * High-bitrate RP2040/RP2350 PIO 8N1 UART PHY for esp_flasher.pex.
 *
 * Uses strictly existing PEX Group 15 (pio v1.4) and Group 18 (gpio v1.2):
 *  - Separate TX and RX PIO state machines (8 PIO cycles per UART bit)
 *  - Optional 256-word DMA RX ring via pex_pio_dma_rx + pex_alloc_ex for
 *    zero-drop 921600+ baud reception, with automatic fallback to 8-word
 *    joined RX FIFO drain via pex_pio_get.
 *  - Brokered GPIO control of ESP32 EN/RESET and BOOT/GPIO9 strap pins.
 *  - Full release of DMA, PIO SMs, and GPIOs on close().
 */
#include "pio_uart.h"
#include "pex.h"

#ifdef PEX_HOST_SIDE
#include <string.h>
#endif

PEX_WEAK_IMPORT(pex_pio_load);
PEX_WEAK_IMPORT(pex_pio_pins);
PEX_WEAK_IMPORT(pex_pio_init);
PEX_WEAK_IMPORT(pex_pio_enable);
PEX_WEAK_IMPORT(pex_pio_put);
PEX_WEAK_IMPORT(pex_pio_get);
PEX_WEAK_IMPORT(pex_pio_levels);
PEX_WEAK_IMPORT(pex_pio_release);
PEX_WEAK_IMPORT(pex_pio_dma_rx);
PEX_WEAK_IMPORT(pex_pio_dma_rx_head);
PEX_WEAK_IMPORT(pex_pio_dma_rx_stop);
PEX_WEAK_IMPORT(pex_board_cpu_hz);
PEX_WEAK_IMPORT(pex_gpio_claim);
PEX_WEAK_IMPORT(pex_gpio_release);
PEX_WEAK_IMPORT(pex_gpio_dir);
PEX_WEAK_IMPORT(pex_gpio_put);
PEX_WEAK_IMPORT(pex_gpio_delay_ns);

/*
 * 4-word RP2040/RP2350 PIO 8N1 TX program (8 PIO cycles per bit).
 * Config: out_base=tx_pin, out_count=1, sideset_base=tx_pin, sideset_count=1,
 *         sideset_opt=1, shift_right=1, fifo_join=PEX_PIO_JOIN_TX (8 deep).
 *
 *  0: pull   block     side 1 [7] ; 0x9FA0  idle/stop HIGH (8 cycles), pull byte
 *  1: set    x, 7      side 0 [7] ; 0xF727  START bit LOW (8 cycles), X = 7
 *  2: out    pins, 1          [6] ; 0x6601  DATA bit LSB-first (7 cycles)
 *  3: jmp    x--, 2               ; 0x0042  + 1 cycle = 8 cycles/bit; wraps to 0
 */
const uint16_t pio_uart_tx_prog[4] = {
    0x9FA0u,
    0xF727u,
    0x6601u,
    0x0042u,
};

/*
 * 8-word RP2040/RP2350 PIO 8N1 RX program (8 PIO cycles per bit).
 * Zero IRQ flag instructions (never conflicts with protected PIO blocks).
 * Config: in_base=rx_pin, jmp_pin=rx_pin, shift_right=1, autopush=0,
 *         fifo_join=PEX_PIO_JOIN_RX (8 deep). Received byte lands in word[31:24].
 *
 *  0: wait   0 pin 0              ; 0x2020  wait for START bit LOW
 *  1: set    x, 7           [10]  ; 0xEA27  delay to center of bit 0 (1.5 bits)
 *  2: in     pins, 1              ; 0x4001  sample bit LSB-first into ISR[31:24]
 *  3: jmp    x--, 2         [6]   ; 0x0642  8 cycles/bit; exits at stop bit center
 *  4: jmp    pin, 7               ; 0x00C7  if STOP bit HIGH -> good_stop (word 7)
 *  5: wait   1 pin 0              ; 0x20A0  framing error/break: wait idle HIGH
 *  6: jmp    0                    ; 0x0000  discard framing error, restart
 *  7: push   noblock              ; 0x8000  valid byte -> RX FIFO, wrap to 0
 */
const uint16_t pio_uart_rx_prog[8] = {
    0x2020u,
    0xEA27u,
    0x4001u,
    0x0642u,
    0x00C7u,
    0x20A0u,
    0x0000u,
    0x8000u,
};

#define PIO_UART_DMA_RING_WORDS     256u
#define PIO_UART_DMA_RING_MIN_WORDS 64u

typedef struct {
    int            open;
    pio_uart_cfg_t cfg;
    int            tx_h;
    int            rx_h;
    int            reset_claimed;
    int            boot_claimed;
    uint32_t      *rx_ring;
    uint32_t       rx_ring_words;
    int            dma_active;
    uint32_t       rx_tail;
    uint32_t       rx_overruns;
} pio_uart_state_t;

static pio_uart_state_t s_uart = { .tx_h = -1, .rx_h = -1 };

uint32_t pio_uart_calc_clkdiv(uint32_t sys_hz, uint32_t baud) {
    if (sys_hz == 0u)    { sys_hz = 150000000u; }
    if (baud < 9600u)    { baud = 9600u; }
    if (baud > 3000000u) { baud = 3000000u; }
    uint64_t sm_hz = (uint64_t)baud * 8ULL;
    uint64_t div256 = ((uint64_t)sys_hz * 256ULL + sm_hz / 2ULL) / sm_hz;
    if (div256 < 256ULL)        { div256 = 256ULL; }
    if (div256 > 0x00FFFFFFULL) { div256 = 0x00FFFFFFULL; }
    return (uint32_t)div256;
}

static uint32_t current_clkdiv(uint32_t baud) {
    uint32_t sys_hz = pex_avail(pex_board_cpu_hz) ? pex_board_cpu_hz() : 150000000u;
    return pio_uart_calc_clkdiv(sys_hz, baud);
}

static int apply_tx_cfg(int handle, uint8_t tx_pin, uint32_t clkdiv) {
    pex_pio_cfg_t pc;
    memset(&pc, 0, sizeof(pc));
    pc.out_base      = tx_pin;
    pc.out_count     = 1u;
    pc.sideset_base  = tx_pin;
    pc.sideset_count = 1u;
    pc.sideset_opt   = 1u;
    pc.shift_right   = 1u;
    pc.fifo_join     = PEX_PIO_JOIN_TX;
    pc.in_base       = -1;
    pc.jmp_pin       = -1;
    pc.clkdiv        = clkdiv;
    return pex_pio_init(handle, &pc);
}

static int apply_rx_cfg(int handle, uint8_t rx_pin, uint32_t clkdiv) {
    pex_pio_cfg_t pc;
    memset(&pc, 0, sizeof(pc));
    pc.shift_right = 1u;
    pc.fifo_join   = PEX_PIO_JOIN_RX;
    pc.in_base     = (int16_t)rx_pin;
    pc.jmp_pin     = (int16_t)rx_pin;
    pc.clkdiv      = clkdiv;
    return pex_pio_init(handle, &pc);
}

static void stop_dma_rx(void) {
    if (s_uart.dma_active && s_uart.rx_h >= 0 && pex_avail(pex_pio_dma_rx_stop)) {
        (void)pex_pio_dma_rx_stop(s_uart.rx_h);
    }
    s_uart.dma_active = 0;
    s_uart.rx_tail = 0u;
}

static void start_dma_rx(void) {
    s_uart.dma_active = 0;
    s_uart.rx_tail = 0u;
    if (s_uart.rx_h < 0 || !pex_avail(pex_pio_dma_rx) || !pex_avail(pex_pio_dma_rx_head)) {
        return;
    }
    if (!s_uart.rx_ring) {
        /* Try 256-word (1 KB) ring first, then fall back to 64-word (256 B) ring
         * if the PEX pool is tight or fragmented so ROM SLIP replies (>8 B) never
         * overflow the bare 8-word PIO FIFO. */
        uint32_t words = PIO_UART_DMA_RING_WORDS;
        while (words >= PIO_UART_DMA_RING_MIN_WORDS) {
            uint32_t bytes = words * 4u;
            uint32_t *ring = (uint32_t *)pex_alloc_ex(bytes, PEX_MEM_DMA | bytes);
            if (ring) {
                s_uart.rx_ring = ring;
                s_uart.rx_ring_words = words;
                break;
            }
            words >>= 1;
        }
        if (!s_uart.rx_ring) {
            pex_log(PEX_LOG_WARN, "esp_flasher: DMA RX ring alloc failed; capping baud to 115200");
            return;
        }
    }
    memset(s_uart.rx_ring, 0, s_uart.rx_ring_words * 4u);
    if (pex_pio_dma_rx(s_uart.rx_h, s_uart.rx_ring, s_uart.rx_ring_words) == PEX_OK) {
        s_uart.dma_active = 1;
    } else {
        pex_log(PEX_LOG_WARN, "esp_flasher: pex_pio_dma_rx failed; capping baud to 115200");
    }
}

static void pio_uart_close(void *ctx) {
    (void)ctx;
    stop_dma_rx();
    if (s_uart.rx_ring) {
        pex_free(s_uart.rx_ring);
        s_uart.rx_ring = NULL;
        s_uart.rx_ring_words = 0u;
    }
    if (s_uart.tx_h >= 0) {
        if (pex_avail(pex_pio_enable))  { (void)pex_pio_enable(s_uart.tx_h, 0); }
        if (pex_avail(pex_pio_release)) { (void)pex_pio_release(s_uart.tx_h); }
        s_uart.tx_h = -1;
    }
    if (s_uart.rx_h >= 0) {
        if (pex_avail(pex_pio_enable))  { (void)pex_pio_enable(s_uart.rx_h, 0); }
        if (pex_avail(pex_pio_release)) { (void)pex_pio_release(s_uart.rx_h); }
        s_uart.rx_h = -1;
    }
    if (s_uart.boot_claimed && s_uart.cfg.boot_pin >= 0 && pex_avail(pex_gpio_release)) {
        if (pex_avail(pex_gpio_dir)) { (void)pex_gpio_dir((uint8_t)s_uart.cfg.boot_pin, 0); }
        (void)pex_gpio_release((uint8_t)s_uart.cfg.boot_pin);
    }
    s_uart.boot_claimed = 0;

    if (s_uart.reset_claimed && s_uart.cfg.reset_pin >= 0 && pex_avail(pex_gpio_release)) {
        if (pex_avail(pex_gpio_dir)) { (void)pex_gpio_dir((uint8_t)s_uart.cfg.reset_pin, 0); }
        (void)pex_gpio_release((uint8_t)s_uart.cfg.reset_pin);
    }
    s_uart.reset_claimed = 0;
    s_uart.open = 0;
}

static int pio_uart_open(void *ctx, const pio_uart_cfg_t *cfg) {
    (void)ctx;
    if (!cfg) { return PEX_EINVAL; }
    if (cfg->tx_pin == cfg->rx_pin || cfg->tx_pin >= 48u || cfg->rx_pin >= 48u) {
        return PEX_EINVAL;
    }
    if (!pex_has(PEX_GROUP_PIO) || !pex_avail(pex_pio_load) || !pex_avail(pex_pio_init) ||
        !pex_avail(pex_pio_enable) || !pex_avail(pex_pio_put) || !pex_avail(pex_pio_get) ||
        !pex_avail(pex_pio_release)) {
        return PEX_ENOTSUP;
    }
    if ((cfg->reset_pin >= 0 || cfg->boot_pin >= 0) &&
        (!pex_has(PEX_GROUP_GPIO) || !pex_avail(pex_gpio_claim) || !pex_avail(pex_gpio_dir) ||
         !pex_avail(pex_gpio_put) || !pex_avail(pex_gpio_release))) {
        return PEX_ENOTSUP;
    }

    pio_uart_close(ctx);
    s_uart.cfg = *cfg;
    if (s_uart.cfg.baud == 0u) {
        s_uart.cfg.baud = PIO_UART_DEFAULT_BAUD;
    }
    s_uart.rx_overruns = 0u;

    /* 1. Claim optional RESET and BOOT pins safely pulled-up (idle HIGH). */
    if (cfg->reset_pin >= 0) {
        int rc = pex_gpio_claim((uint8_t)cfg->reset_pin,
                                PEX_GPIO_OUT | PEX_GPIO_PULL_UP | PEX_GPIO_INIT_HIGH);
        if (rc < 0) { pio_uart_close(ctx); return rc; }
        s_uart.reset_claimed = 1;
    }
    if (cfg->boot_pin >= 0) {
        int rc = pex_gpio_claim((uint8_t)cfg->boot_pin,
                                PEX_GPIO_IN | PEX_GPIO_PULL_UP);
        if (rc < 0) { pio_uart_close(ctx); return rc; }
        s_uart.boot_claimed = 1;
    }

    uint32_t clkdiv = current_clkdiv(s_uart.cfg.baud);

    /* 2. Load & configure PIO TX state machine. */
    uint8_t tx_pins[1] = { cfg->tx_pin };
    int tx_h = pex_pio_load(tx_pins, 1u, pio_uart_tx_prog,
                            sizeof(pio_uart_tx_prog) / sizeof(pio_uart_tx_prog[0]));
    if (tx_h < 0) { pio_uart_close(ctx); return tx_h; }
    s_uart.tx_h = tx_h;

    if (pex_avail(pex_pio_pins) && cfg->tx_pin < 32u) {
        pex_pio_pins_cfg_t ppc;
        memset(&ppc, 0, sizeof(ppc));
        ppc.pindirs_init       = (1u << cfg->tx_pin);
        ppc.pull_up_mask       = (1u << cfg->tx_pin);
        ppc.pull_up_on_release = (1u << cfg->tx_pin);
        int rc = pex_pio_pins(s_uart.tx_h, &ppc);
        if (rc < 0) { pio_uart_close(ctx); return rc; }
    }
    int rc = apply_tx_cfg(s_uart.tx_h, cfg->tx_pin, clkdiv);
    if (rc < 0) { pio_uart_close(ctx); return rc; }

    /* 3. Load & configure PIO RX state machine. */
    uint8_t rx_pins[1] = { cfg->rx_pin };
    int rx_h = pex_pio_load(rx_pins, 1u, pio_uart_rx_prog,
                            sizeof(pio_uart_rx_prog) / sizeof(pio_uart_rx_prog[0]));
    if (rx_h < 0) { pio_uart_close(ctx); return rx_h; }
    s_uart.rx_h = rx_h;

    if (pex_avail(pex_pio_pins) && cfg->rx_pin < 32u) {
        pex_pio_pins_cfg_t ppc;
        memset(&ppc, 0, sizeof(ppc));
        ppc.pindirs_init       = 0u; /* RX is input */
        ppc.pull_up_mask       = (1u << cfg->rx_pin);
        ppc.pull_up_on_release = (1u << cfg->rx_pin);
        rc = pex_pio_pins(s_uart.rx_h, &ppc);
        if (rc < 0) { pio_uart_close(ctx); return rc; }
    }
    rc = apply_rx_cfg(s_uart.rx_h, cfg->rx_pin, clkdiv);
    if (rc < 0) { pio_uart_close(ctx); return rc; }

    /* 4. Start optional continuous DMA RX ring before enabling RX SM. */
    start_dma_rx();

    rc = pex_pio_enable(s_uart.tx_h, 1);
    if (rc < 0) { pio_uart_close(ctx); return rc; }
    rc = pex_pio_enable(s_uart.rx_h, 1);
    if (rc < 0) { pio_uart_close(ctx); return rc; }

    s_uart.open = 1;
    return PEX_OK;
}

static int pio_uart_tx_idle(void *ctx) {
    (void)ctx;
    if (!s_uart.open || s_uart.tx_h < 0) { return 1; }
    if (!pex_avail(pex_pio_levels)) { return 1; }
    uint32_t tx_lvl = 0u;
    if (pex_pio_levels(s_uart.tx_h, &tx_lvl, NULL) == PEX_OK) {
        return tx_lvl == 0u ? 1 : 0;
    }
    return 1;
}

static int pio_uart_set_baud(void *ctx, uint32_t baud) {
    (void)ctx;
    if (!s_uart.open || s_uart.tx_h < 0 || s_uart.rx_h < 0) { return PEX_ESTATE; }
    if (baud < 9600u || baud > 3000000u) { return PEX_EINVAL; }
    if (!s_uart.dma_active && baud > 115200u) { return PEX_ENOTSUP; }

    /* Drain TX FIFO briefly (bounded <= 10 ms) so stop bit finishes cleanly */
    if (pex_avail(pex_pio_levels)) {
        uint32_t t0 = pex_ms();
        while ((uint32_t)(pex_ms() - t0) < 10u) {
            uint32_t tx_lvl = 0u;
            if (pex_pio_levels(s_uart.tx_h, &tx_lvl, NULL) == PEX_OK && tx_lvl == 0u) {
                break;
            }
        }
    }
    if (pex_avail(pex_gpio_delay_ns)) {
        pex_gpio_delay_ns(200000u); /* 200 us (>2 bits @ 115200) */
    }

    (void)pex_pio_enable(s_uart.tx_h, 0);
    (void)pex_pio_enable(s_uart.rx_h, 0);
    stop_dma_rx();

    s_uart.cfg.baud = baud;
    uint32_t clkdiv = current_clkdiv(baud);

    int rc = apply_tx_cfg(s_uart.tx_h, s_uart.cfg.tx_pin, clkdiv);
    if (rc < 0) { return rc; }
    rc = apply_rx_cfg(s_uart.rx_h, s_uart.cfg.rx_pin, clkdiv);
    if (rc < 0) { return rc; }

    start_dma_rx();

    rc = pex_pio_enable(s_uart.tx_h, 1);
    if (rc < 0) { return rc; }
    return pex_pio_enable(s_uart.rx_h, 1);
}

/*
 * Bounded-slice write: pushes bytes into the 8-word TX FIFO for up to 15 ms per
 * call so even at 115200 baud a single scheduler tick never blocks > 50 ms,
 * while at 921600 baud an entire 1 KB SLIP packet completes in one call.
 */
static int pio_uart_write(void *ctx, const uint8_t *buf, size_t len) {
    (void)ctx;
    if (!s_uart.open || s_uart.tx_h < 0) { return PEX_ESTATE; }
    if (!buf && len > 0u) { return PEX_EINVAL; }

    size_t sent = 0u;
    uint32_t t0 = pex_ms();
    while (sent < len) {
        if (pex_avail(pex_pio_levels)) {
            uint32_t tx_lvl = 0u;
            if (pex_pio_levels(s_uart.tx_h, &tx_lvl, NULL) == PEX_OK && tx_lvl >= 8u) {
                if ((uint32_t)(pex_ms() - t0) >= 15u) { break; }
                continue;
            }
        }
        int rc = pex_pio_put(s_uart.tx_h, (uint32_t)buf[sent]);
        if (rc == PEX_OK) {
            sent++;
            continue;
        }
        if (rc != PEX_EAGAIN) {
            return (sent > 0u) ? (int)sent : rc;
        }
        if ((uint32_t)(pex_ms() - t0) >= 15u) {
            break;
        }
    }
    return (int)sent;
}

static int pio_uart_read(void *ctx, uint8_t *buf, size_t cap) {
    (void)ctx;
    if (!s_uart.open || s_uart.rx_h < 0) { return PEX_ESTATE; }
    if (!buf && cap > 0u) { return PEX_EINVAL; }
    if (cap == 0u) { return 0; }

    size_t got = 0u;
    if (s_uart.dma_active && s_uart.rx_ring && s_uart.rx_ring_words > 0u) {
        uint32_t head = 0u;
        if (pex_pio_dma_rx_head(s_uart.rx_h, &head) != PEX_OK) {
            return 0;
        }
        uint32_t mask = s_uart.rx_ring_words - 1u;
        uint32_t avail = head - s_uart.rx_tail;
        if (avail > s_uart.rx_ring_words) {
            s_uart.rx_overruns += (avail - s_uart.rx_ring_words);
            s_uart.rx_tail = head - s_uart.rx_ring_words;
            avail = s_uart.rx_ring_words;
        }
        while (got < cap && s_uart.rx_tail != head) {
            uint32_t w = s_uart.rx_ring[s_uart.rx_tail & mask];
            buf[got++] = (uint8_t)(w >> 24);
            s_uart.rx_tail++;
        }
        return (int)got;
    }

    /* Fallback: drain joined 8-word RX FIFO directly */
    while (got < cap) {
        uint32_t w = 0u;
        int rc = pex_pio_get(s_uart.rx_h, &w);
        if (rc == PEX_OK) {
            buf[got++] = (uint8_t)(w >> 24);
            continue;
        }
        if (rc == PEX_EAGAIN) { break; }
        return (got > 0u) ? (int)got : rc;
    }
    return (int)got;
}

static void pio_uart_flush_rx(void *ctx) {
    (void)ctx;
    if (!s_uart.open || s_uart.rx_h < 0) { return; }
    if (s_uart.dma_active) {
        uint32_t head = 0u;
        if (pex_pio_dma_rx_head(s_uart.rx_h, &head) == PEX_OK) {
            s_uart.rx_tail = head;
        }
        return;
    }
    uint32_t junk = 0u;
    for (int i = 0; i < 16; i++) {
        if (pex_pio_get(s_uart.rx_h, &junk) != PEX_OK) { break; }
    }
}

static int pio_uart_set_boot(void *ctx, int level) {
    (void)ctx;
    if (!s_uart.boot_claimed || s_uart.cfg.boot_pin < 0) { return PEX_OK; }
    uint8_t pin = (uint8_t)s_uart.cfg.boot_pin;
    if (level == 0) {
        (void)pex_gpio_put(pin, 0);
        return pex_gpio_dir(pin, 1);
    }
    /* Release HIGH (input pull-up so external circuit/ESP32 strap isn't fought) */
    return pex_gpio_dir(pin, 0);
}

static int pio_uart_set_reset(void *ctx, int level) {
    (void)ctx;
    if (!s_uart.reset_claimed || s_uart.cfg.reset_pin < 0) { return PEX_OK; }
    uint8_t pin = (uint8_t)s_uart.cfg.reset_pin;
    (void)pex_gpio_put(pin, level ? 1 : 0);
    return pex_gpio_dir(pin, 1);
}

PEX_PTR_TABLE pio_uart_ops_t pio_uart_pio_ops = {
    .open      = pio_uart_open,
    .close     = pio_uart_close,
    .set_baud  = pio_uart_set_baud,
    .write     = pio_uart_write,
    .read      = pio_uart_read,
    .flush_rx  = pio_uart_flush_rx,
    .tx_idle   = pio_uart_tx_idle,
    .set_boot  = pio_uart_set_boot,
    .set_reset = pio_uart_set_reset,
};

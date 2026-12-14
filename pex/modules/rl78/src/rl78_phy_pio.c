#include "pex.h"
#include "rl78_phy.h"
#include <string.h>

PEX_WEAK_IMPORT(pex_pio_load);
PEX_WEAK_IMPORT(pex_pio_pins);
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
 * 20-word RP2040/RP2350 PIO half-duplex 1-wire UART on a single pin (TOOL0).
 * 8 PIO clock cycles per bit, shift_right=1, out/set/in/jmp_pin = TOOL0.
 * TX: 8N2 (host pushes 0x100u | byte). RX: 8N1 (host reads word >> 24).
 * Idle: TOOL0 is input (pindirs=0) with internal pull-up -> HIGH.
 * Zero echo: PIO never samples while transmitting; turnaround to RX is 4 PIO
 * cycles (0.5 bit) after releasing TOOL0.
 *
 *  0: set x, 0            ; 0xE020  X = 0 for non-blocking empty pull
 *  1: pull noblock        ; 0x8080  OSR = TX word, or X (0) if TX FIFO empty
 *  2: mov y, osr          ; 0xA047  Y = OSR
 *  3: jmp !y, 14          ; 0x006E  if TX FIFO empty -> check RX start bit
 *  4: set pins, 1         ; 0xE001  preload output latch HIGH (glitch-free)
 *  5: set pindirs, 1      ; 0xE081  TOOL0 output enable
 *  6: set x, 7            ; 0xE027  8 data bits
 *  7: set pins, 0     [7] ; 0xE700  START bit = LOW (8 cycles)
 *  8: out pins, 1     [6] ; 0x6601  DATA bit LSB-first (7 cycles)
 *  9: jmp x--, 8          ; 0x0048  + 1 cycle = 8 cycles/bit
 * 10: set pins, 1     [7] ; 0xE701  STOP bit 1 = HIGH (8 cycles)
 * 11: nop             [5] ; 0xA542  STOP bit 2 = HIGH (6 cycles active...)
 * 12: set pindirs, 0      ; 0xE080  ...release TOOL0 to input pull-up HIGH
 * 13: jmp 0               ; 0x0000  return to idle / next TX byte
 * 14: jmp pin, 1          ; 0x00C1  if TOOL0 HIGH -> stay in 4-cycle idle poll
 * 15: set x, 7        [7] ; 0xE727  START edge seen -> delay to bit-0 center
 * 16: in pins, 1      [6] ; 0x4601  sample bit LSB-first (7 cycles)
 * 17: jmp x--, 16         ; 0x0050  + 1 cycle = 8 cycles/bit
 * 18: push noblock    [1] ; 0x8100  push RX byte in [31:24], enter stop bit
 * 19: wait 1 pin 0        ; 0x20A0  confirm stop bit HIGH, wrap to 0
 *
 * pio_res_program() relocates all JMP targets (w & 0xE000 == 0) automatically.
 */
const uint16_t rl78_pio_prog_words[20] = {
    0xE020u, 0x8080u, 0xA047u, 0x006Eu,
    0xE001u, 0xE081u, 0xE027u, 0xE700u,
    0x6601u, 0x0048u, 0xE701u, 0xA542u,
    0xE080u, 0x0000u, 0x00C1u, 0xE727u,
    0x4601u, 0x0050u, 0x8100u, 0x20A0u,
};

static int            s_pio_handle = -1;
static rl78_phy_cfg_t s_cfg;
static int            s_reset_claimed;

static void delay_ms_busy(uint32_t ms) {
    uint32_t t0 = pex_ms();
    while ((uint32_t)(pex_ms() - t0) < ms) {
        if (pex_avail(pex_gpio_delay_ns)) {
            pex_gpio_delay_ns(100000u); /* 100 us */
        }
    }
}

static void delay_us_busy(uint32_t us) {
    if (pex_avail(pex_gpio_delay_ns)) {
        while (us >= 500u) {
            pex_gpio_delay_ns(500000u);
            us -= 500u;
        }
        if (us > 0u) {
            pex_gpio_delay_ns(us * 1000u);
        }
    } else if (us >= 1000u) {
        delay_ms_busy(us / 1000u);
    }
}

static uint32_t calc_uart_clkdiv(uint32_t baud) {
    if (baud < 9600u)    { baud = 9600u; }
    if (baud > 2000000u) { baud = 2000000u; }
    s_cfg.baud = baud;
    uint32_t sys_hz = pex_avail(pex_board_cpu_hz) ? pex_board_cpu_hz() : 150000000u;
    /* 8 PIO cycles per UART bit; 16.8 fixed point */
    uint64_t sm_hz = (uint64_t)baud * 8ULL;
    uint64_t div256 = ((uint64_t)sys_hz * 256ULL + sm_hz / 2ULL) / sm_hz;
    if (div256 < 256ULL)       { div256 = 256ULL; }
    if (div256 > 0x00FFFFFFULL){ div256 = 0x00FFFFFFULL; }
    return (uint32_t)div256;
}

static void release_pio_only(void) {
    if (s_pio_handle >= 0) {
        if (pex_avail(pex_pio_enable))  { pex_pio_enable(s_pio_handle, 0); }
        if (pex_avail(pex_pio_release)) { pex_pio_release(s_pio_handle); }
        s_pio_handle = -1;
    }
}

static void reset_drive_low(const rl78_phy_cfg_t *cfg) {
    if (cfg->reset_pin < 0 || !s_reset_claimed) { return; }
    pex_gpio_dir((uint8_t)cfg->reset_pin, 1);
    pex_gpio_put((uint8_t)cfg->reset_pin, 0);
}

static void reset_release_high(const rl78_phy_cfg_t *cfg) {
    if (cfg->reset_pin < 0 || !s_reset_claimed) { return; }
    if (cfg->reset_od) {
        pex_gpio_dir((uint8_t)cfg->reset_pin, 0); /* input with pull-up */
    } else {
        pex_gpio_put((uint8_t)cfg->reset_pin, 1);
        pex_gpio_dir((uint8_t)cfg->reset_pin, 1);
    }
}

static int pio_start_uart(uint8_t tool0_pin, uint32_t baud) {
    uint8_t pins[1] = { tool0_pin };
    int h = pex_pio_load(pins, 1u, rl78_pio_prog_words,
                         sizeof(rl78_pio_prog_words) / sizeof(rl78_pio_prog_words[0]));
    if (h < 0) { return h; }
    s_pio_handle = h;

    if (pex_avail(pex_pio_pins) && tool0_pin < 32u) {
        pex_pio_pins_cfg_t ppc;
        memset(&ppc, 0, sizeof ppc);
        ppc.pindirs_init = 0u; /* start as INPUT so TOOL0 stays pulled-up HIGH */
        ppc.pull_up_mask = (1u << tool0_pin);
        ppc.pull_up_on_release = (1u << tool0_pin);
        int prc = pex_pio_pins(s_pio_handle, &ppc);
        if (prc < 0) {
            release_pio_only();
            return prc;
        }
    }

    pex_pio_cfg_t pc;
    memset(&pc, 0, sizeof pc);
    pc.out_base    = tool0_pin;
    pc.out_count   = 1u;
    pc.set_base    = tool0_pin;
    pc.set_count   = 1u;
    pc.in_base     = (int16_t)tool0_pin;
    pc.jmp_pin     = (int16_t)tool0_pin;
    pc.shift_right = 1u;
    pc.clkdiv      = calc_uart_clkdiv(baud);

    int rc = pex_pio_init(s_pio_handle, &pc);
    if (rc < 0) {
        release_pio_only();
        return rc;
    }
    rc = pex_pio_enable(s_pio_handle, 1);
    if (rc < 0) {
        release_pio_only();
        return rc;
    }
    return PEX_OK;
}

static void pio_deinit(void) {
    release_pio_only();
    if (s_reset_claimed && s_cfg.reset_pin >= 0 && pex_avail(pex_gpio_release)) {
        reset_release_high(&s_cfg);
        pex_gpio_release((uint8_t)s_cfg.reset_pin);
    }
    s_reset_claimed = 0;
}

static int pio_enter_mode(const rl78_phy_cfg_t *cfg) {
    if (!cfg) { return PEX_EINVAL; }
    if (!pex_has(PEX_GROUP_PIO) || !pex_avail(pex_pio_load) || !pex_avail(pex_pio_init) ||
        !pex_has(PEX_GROUP_GPIO) || !pex_avail(pex_gpio_claim)) {
        return PEX_ENOTSUP;
    }
    if (cfg->reset_pin >= 0 && (uint8_t)cfg->reset_pin == cfg->tool0_pin) {
        return PEX_EINVAL;
    }

    pio_deinit();
    s_cfg = *cfg;

    /* Claim RESET pin if provided */
    if (cfg->reset_pin >= 0) {
        int rrc = pex_gpio_claim((uint8_t)cfg->reset_pin, PEX_GPIO_IN | PEX_GPIO_PULL_UP);
        if (rrc < 0) { return rrc; }
        s_reset_claimed = 1;
    }

    /* Claim TOOL0 temporarily via GPIO to generate the clean RL78 entry sequence:
     *   1. RESET = LOW, TOOL0 = LOW (>= 5 ms)
     *   2. RESET = HIGH while TOOL0 = LOW (t_SUINIT >= 2 ms)
     *   3. Release TOOL0 to INPUT pull-up HIGH (t_HD >= 2 ms)
     *   4. Hand TOOL0 cleanly to PIO UART at 115200 bps (still pulled-up HIGH) */
    int trc = pex_gpio_claim(cfg->tool0_pin, PEX_GPIO_IN | PEX_GPIO_PULL_UP);
    if (trc < 0) {
        pio_deinit();
        return trc;
    }

    reset_drive_low(cfg);
    pex_gpio_dir(cfg->tool0_pin, 1);
    pex_gpio_put(cfg->tool0_pin, 0);
    delay_ms_busy(5u);

    reset_release_high(cfg);
    delay_ms_busy(2u);

    pex_gpio_dir(cfg->tool0_pin, 0); /* release TOOL0 -> pull-up holds HIGH */
    delay_ms_busy(2u);

    pex_gpio_release(cfg->tool0_pin);

    int prc = pio_start_uart(cfg->tool0_pin, 115200u);
    if (prc < 0) {
        pio_deinit();
        return prc;
    }
    return PEX_OK;
}

static int pio_set_baud(uint32_t baud) {
    if (s_pio_handle < 0) { return PEX_ESTATE; }
    /* Wait for any pending TX word to leave the shift register */
    if (pex_avail(pex_pio_levels)) {
        uint32_t t0 = pex_ms();
        while ((uint32_t)(pex_ms() - t0) < 20u) {
            uint32_t tx = 0;
            if (pex_pio_levels(s_pio_handle, &tx, NULL) == PEX_OK && tx == 0u) { break; }
        }
    }
    delay_us_busy(200u);
    pex_pio_enable(s_pio_handle, 0);

    pex_pio_cfg_t pc;
    memset(&pc, 0, sizeof pc);
    pc.out_base    = s_cfg.tool0_pin;
    pc.out_count   = 1u;
    pc.set_base    = s_cfg.tool0_pin;
    pc.set_count   = 1u;
    pc.in_base     = (int16_t)s_cfg.tool0_pin;
    pc.jmp_pin     = (int16_t)s_cfg.tool0_pin;
    pc.shift_right = 1u;
    pc.clkdiv      = calc_uart_clkdiv(baud);

    int rc = pex_pio_init(s_pio_handle, &pc);
    if (rc < 0) { return rc; }
    return pex_pio_enable(s_pio_handle, 1);
}

static int pio_reset_run(const rl78_phy_cfg_t *cfg) {
    if (!cfg || cfg->reset_pin < 0) { return PEX_ENOTSUP; }
    /* Ensure TOOL0 is idle HIGH (input pull-up), then pulse RESET LOW -> HIGH */
    release_pio_only();
    int owned_reset = s_reset_claimed;
    if (!owned_reset) {
        int rrc = pex_gpio_claim((uint8_t)cfg->reset_pin, PEX_GPIO_IN | PEX_GPIO_PULL_UP);
        if (rrc < 0) { return rrc; }
        s_reset_claimed = 1;
    }
    reset_drive_low(cfg);
    delay_ms_busy(5u);
    reset_release_high(cfg);
    delay_ms_busy(2u);
    if (!owned_reset) {
        pex_gpio_release((uint8_t)cfg->reset_pin);
        s_reset_claimed = 0;
    }
    return PEX_OK;
}

static void pio_rx_flush(void) {
    if (s_pio_handle < 0) { return; }
    uint32_t junk = 0;
    for (int i = 0; i < 16; i++) {
        if (pex_pio_get(s_pio_handle, &junk) != PEX_OK) { break; }
    }
}

static int pio_tx(const uint8_t *buf, size_t len) {
    if (s_pio_handle < 0) { return PEX_ESTATE; }
    if (!buf && len > 0u) { return PEX_EINVAL; }
    for (size_t i = 0; i < len; i++) {
        uint32_t word = 0x100u | (uint32_t)buf[i];
        uint32_t t0 = pex_ms();
        for (;;) {
            int rc = pex_pio_put(s_pio_handle, word);
            if (rc == PEX_OK) { break; }
            if (rc != PEX_EAGAIN) { return rc; }
            if ((uint32_t)(pex_ms() - t0) > 100u) { return PEX_EIO; }
        }
    }
    /* Wait until TX FIFO drains so callers measuring RX timeout start cleanly */
    if (pex_avail(pex_pio_levels)) {
        uint32_t t0 = pex_ms();
        while ((uint32_t)(pex_ms() - t0) < 100u) {
            uint32_t tx = 0;
            if (pex_pio_levels(s_pio_handle, &tx, NULL) == PEX_OK && tx == 0u) { break; }
        }
    }
    return PEX_OK;
}

static int pio_rx(uint8_t *buf, size_t len, uint32_t timeout_ms) {
    if (s_pio_handle < 0) { return PEX_ESTATE; }
    if (!buf && len > 0u) { return PEX_EINVAL; }
    size_t got = 0;
    uint32_t t0 = pex_ms();
    while (got < len) {
        uint32_t w = 0;
        int rc = pex_pio_get(s_pio_handle, &w);
        if (rc == PEX_OK) {
            buf[got++] = (uint8_t)(w >> 24);
            t0 = pex_ms();
            continue;
        }
        if (rc != PEX_EAGAIN) { return rc; }
        if ((uint32_t)(pex_ms() - t0) >= timeout_ms) {
            return (got > 0u) ? (int)got : PEX_EAGAIN;
        }
    }
    return (int)got;
}

const rl78_phy_ops_t rl78_phy_pio = {
    .name       = "pio",
    .enter_mode = pio_enter_mode,
    .set_baud   = pio_set_baud,
    .reset_run  = pio_reset_run,
    .deinit     = pio_deinit,
    .tx         = pio_tx,
    .rx         = pio_rx,
    .rx_flush   = pio_rx_flush,
};

/*
 * Portable GPIO bit-bang 1-wire TOOL0 UART PHY for Renesas RL78 Protocol A.
 *
 * Uses PEX Group 18 (gpio) exclusively so rl78_tool0 works on ESP32-C5/C6 and
 * any PEX host without RP2040/RP2350 PIO hardware.
 *
 * Line idle state: TOOL0 is INPUT with pull-up enabled (HIGH).
 * TX framing: 8N2 LSB-first; releases TOOL0 to input pull-up HIGH after the
 * last byte's first stop bit so the target's turnaround reply is never missed.
 * RX framing: 8N1 LSB-first; falling-edge start-bit detect with half-bit
 * glitch filter, mid-bit sampling, and bounded stop-bit resync.
 */
#include "pex.h"
#include "rl78_phy.h"

#include <stddef.h>
#include <stdint.h>

PEX_WEAK_IMPORT(pex_gpio_claim);
PEX_WEAK_IMPORT(pex_gpio_release);
PEX_WEAK_IMPORT(pex_gpio_dir);
PEX_WEAK_IMPORT(pex_gpio_pulls);
PEX_WEAK_IMPORT(pex_gpio_put);
PEX_WEAK_IMPORT(pex_gpio_get);
PEX_WEAK_IMPORT(pex_gpio_delay_ns);

static rl78_phy_cfg_t s_cfg;
static int            s_tool0_claimed;
static int            s_reset_claimed;
static int            s_tool0_out;
static uint32_t       s_bit_ns      = 8680u; /* 115200 bps default */
static uint32_t       s_half_bit_ns = 4340u;

static void delay_ms_busy(uint32_t ms) {
    uint32_t t0 = pex_ms();
    while ((uint32_t)(pex_ms() - t0) < ms) {
        if (pex_avail(pex_gpio_delay_ns)) {
            pex_gpio_delay_ns(100000u); /* 100 us */
        }
    }
}

static void reset_drive_low(const rl78_phy_cfg_t *cfg) {
    if (cfg->reset_pin < 0 || !s_reset_claimed) { return; }
    pex_gpio_put((uint8_t)cfg->reset_pin, 0);
    pex_gpio_dir((uint8_t)cfg->reset_pin, 1);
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

static int gpio_set_baud_internal(uint32_t baud) {
    if (baud != 115200u && baud != 250000u && baud != 500000u && baud != 1000000u) {
        return PEX_EINVAL;
    }
    s_cfg.baud    = baud;
    s_bit_ns      = (uint32_t)(1000000000ULL / (uint64_t)baud);
    s_half_bit_ns = s_bit_ns / 2u;
    return PEX_OK;
}

static void gpio_deinit(void) {
    if (s_tool0_claimed && pex_avail(pex_gpio_release)) {
        if (pex_avail(pex_gpio_dir)) {
            pex_gpio_dir(s_cfg.tool0_pin, 0);
        }
        pex_gpio_release(s_cfg.tool0_pin);
    }
    s_tool0_claimed = 0;
    s_tool0_out     = 0;

    if (s_reset_claimed && s_cfg.reset_pin >= 0 && pex_avail(pex_gpio_release)) {
        reset_release_high(&s_cfg);
        pex_gpio_release((uint8_t)s_cfg.reset_pin);
    }
    s_reset_claimed = 0;
}

static int gpio_enter_mode(const rl78_phy_cfg_t *cfg) {
    if (!cfg) { return PEX_EINVAL; }
    if (!pex_has(PEX_GROUP_GPIO) || !pex_avail(pex_gpio_claim) || !pex_avail(pex_gpio_release) ||
        !pex_avail(pex_gpio_dir) || !pex_avail(pex_gpio_put) || !pex_avail(pex_gpio_get) ||
        !pex_avail(pex_gpio_delay_ns)) {
        return PEX_ENOTSUP;
    }
    if (cfg->reset_pin >= 0 && (uint8_t)cfg->reset_pin == cfg->tool0_pin) {
        return PEX_EINVAL;
    }

    gpio_deinit();
    s_cfg = *cfg;

    /* Claim RESET pin if provided */
    if (cfg->reset_pin >= 0) {
        int rrc = pex_gpio_claim((uint8_t)cfg->reset_pin, PEX_GPIO_IN | PEX_GPIO_PULL_UP);
        if (rrc < 0) { return rrc; }
        s_reset_claimed = 1;
    }

    /* Claim TOOL0 as input with pull-up enabled (idle HIGH) */
    int trc = pex_gpio_claim(cfg->tool0_pin, PEX_GPIO_IN | PEX_GPIO_PULL_UP);
    if (trc < 0) {
        gpio_deinit();
        return trc;
    }
    s_tool0_claimed = 1;
    s_tool0_out     = 0;
    if (pex_avail(pex_gpio_pulls)) {
        pex_gpio_pulls(cfg->tool0_pin, 1, 0);
    }

    /* Hardware RL78 1-wire TOOL0 entry sequence (matches rl78_phy_pio.c):
     *   1. RESET = LOW, TOOL0 = LOW (>= 5 ms)
     *   2. RESET = HIGH while TOOL0 = LOW (t_SUINIT >= 2 ms)
     *   3. Release TOOL0 to INPUT pull-up HIGH (t_HD >= 2 ms)
     *   4. Start 1-wire bit-bang UART at initial 115200 bps */
    reset_drive_low(cfg);
    pex_gpio_put(cfg->tool0_pin, 0);
    pex_gpio_dir(cfg->tool0_pin, 1);
    s_tool0_out = 1;
    delay_ms_busy(5u);

    reset_release_high(cfg);
    delay_ms_busy(2u);

    pex_gpio_dir(cfg->tool0_pin, 0); /* release TOOL0 -> pull-up holds HIGH */
    s_tool0_out = 0;
    delay_ms_busy(2u);

    return gpio_set_baud_internal(115200u);
}

static int gpio_set_baud(uint32_t baud) {
    if (!s_tool0_claimed) { return PEX_ESTATE; }
    return gpio_set_baud_internal(baud);
}

static int gpio_reset_run(const rl78_phy_cfg_t *cfg) {
    if (!cfg || cfg->reset_pin < 0) { return PEX_ENOTSUP; }
    if (!pex_has(PEX_GROUP_GPIO) || !pex_avail(pex_gpio_claim) || !pex_avail(pex_gpio_dir) ||
        !pex_avail(pex_gpio_put) || !pex_avail(pex_gpio_release)) {
        return PEX_ENOTSUP;
    }

    /* Hold TOOL0 idle HIGH (input with pull-up) during RESET pulse so target boots user app */
    if (s_tool0_claimed) {
        pex_gpio_dir(s_cfg.tool0_pin, 0);
        s_tool0_out = 0;
        if (pex_avail(pex_gpio_pulls)) {
            pex_gpio_pulls(s_cfg.tool0_pin, 1, 0);
        }
    }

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

    if (s_tool0_claimed) {
        pex_gpio_release(s_cfg.tool0_pin);
        s_tool0_claimed = 0;
    }
    if (!owned_reset) {
        pex_gpio_release((uint8_t)cfg->reset_pin);
        s_reset_claimed = 0;
    }
    return PEX_OK;
}

static void gpio_rx_flush(void) {
    if (!s_tool0_claimed) { return; }
    uint8_t pin = s_cfg.tool0_pin;
    if (s_tool0_out) {
        pex_gpio_dir(pin, 0);
        s_tool0_out = 0;
    }
    if (pex_gpio_get(pin) == 0) {
        uint32_t t0 = pex_ms();
        while (pex_gpio_get(pin) == 0) {
            if ((uint32_t)(pex_ms() - t0) >= 2u) { break; }
            if (pex_avail(pex_gpio_delay_ns)) {
                pex_gpio_delay_ns(50000u); /* 50 us */
            }
        }
    }
}

static int gpio_tx(const uint8_t *buf, size_t len) {
    if (!s_tool0_claimed) { return PEX_ESTATE; }
    if (!buf && len > 0u) { return PEX_EINVAL; }
    if (len == 0u) { return PEX_OK; }

    uint8_t pin = s_cfg.tool0_pin;
    uint32_t bit_ns = s_bit_ns;

    /* Preload output latch HIGH before enabling output to avoid a glitch */
    int rc = pex_gpio_put(pin, 1);
    if (rc < 0) { return rc; }
    rc = pex_gpio_dir(pin, 1);
    if (rc < 0) { return rc; }
    s_tool0_out = 1;

    for (size_t i = 0; i < len; i++) {
        uint8_t b = buf[i];

        /* Start bit (LOW) */
        pex_gpio_put(pin, 0);
        pex_gpio_delay_ns(bit_ns);

        /* 8 data bits, LSB-first */
        for (int bit = 0; bit < 8; bit++) {
            pex_gpio_put(pin, (int)((b >> bit) & 1u));
            pex_gpio_delay_ns(bit_ns);
        }

        /* 2 stop bits (HIGH, 8N2); release to input pull-up HIGH after the
         * last byte's first stop bit for immediate zero-contention RX turnaround */
        pex_gpio_put(pin, 1);
        pex_gpio_delay_ns(bit_ns);
        if (i + 1u < len) {
            pex_gpio_delay_ns(bit_ns);
        }
    }

    pex_gpio_dir(pin, 0);
    s_tool0_out = 0;
    return PEX_OK;
}

static int gpio_rx(uint8_t *buf, size_t len, uint32_t timeout_ms) {
    if (!s_tool0_claimed) { return PEX_ESTATE; }
    if (!buf && len > 0u) { return PEX_EINVAL; }
    if (len == 0u) { return 0; }

    uint8_t pin = s_cfg.tool0_pin;
    uint32_t bit_ns = s_bit_ns;
    uint32_t half_bit_ns = s_half_bit_ns;
    uint32_t stop_wait_ns = half_bit_ns + (half_bit_ns / 2u); /* 0.75 bit */
    uint32_t stop_step_ns = half_bit_ns / 4u;
    if (stop_step_ns < 50u) { stop_step_ns = 50u; }

    if (s_tool0_out) {
        pex_gpio_dir(pin, 0);
        s_tool0_out = 0;
    }

    size_t got = 0;
    while (got < len) {
        /* Poll for falling edge (TOOL0 == 0). Avoid calling pex_ms() on the
         * hot path between consecutive bytes so back-to-back RX stays tight. */
        uint32_t t0 = 0u;
        int have_t0 = 0;
        uint32_t spins = 0u;
        for (;;) {
            int v = pex_gpio_get(pin);
            if (v < 0) { return v; }
            if (v == 0) {
                /* Glitch filter: confirm start bit is still LOW at bit center */
                pex_gpio_delay_ns(half_bit_ns);
                v = pex_gpio_get(pin);
                if (v < 0) { return v; }
                if (v == 0) {
                    break;
                }
            }
            if ((++spins & 0x1Fu) == 0u) {
                uint32_t now = pex_ms();
                if (!have_t0) {
                    t0 = now;
                    have_t0 = 1;
                } else if ((uint32_t)(now - t0) >= timeout_ms) {
                    return (got > 0u) ? (int)got : PEX_EAGAIN;
                }
            }
        }

        /* Sample 8 data bits LSB-first at bit centers */
        uint8_t b = 0u;
        for (int bit = 0; bit < 8; bit++) {
            pex_gpio_delay_ns(bit_ns);
            if (pex_gpio_get(pin) > 0) {
                b |= (uint8_t)(1u << bit);
            }
        }
        buf[got++] = b;

        /* Advance into the stop bit (8.5 -> 9.25 bit times) and ensure line is
         * HIGH (capped at ~1 bit time) so bit 7 == 0 cannot falsely trigger as
         * the next start bit, while leaving margin for +/-2% clock skew. */
        pex_gpio_delay_ns(stop_wait_ns);
        for (int w = 0; w < 8 && pex_gpio_get(pin) == 0; w++) {
            pex_gpio_delay_ns(stop_step_ns);
        }
    }
    return (int)got;
}

const rl78_phy_ops_t rl78_phy_gpio = {
    .name       = "gpio",
    .enter_mode = gpio_enter_mode,
    .set_baud   = gpio_set_baud,
    .reset_run  = gpio_reset_run,
    .deinit     = gpio_deinit,
    .tx         = gpio_tx,
    .rx         = gpio_rx,
    .rx_flush   = gpio_rx_flush,
};

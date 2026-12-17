/*
 * The gpio group: brokered GPIO access for PEX modules through src/io/pins.c.
 * Reserved pins (radio, SD, W5500) and pins owned by other subsystems/scripts
 * are refused. Everything claimed by a module is returned to hi-Z input and
 * released when that module unloads or faults.
 */
#include "pex/pex_gw.h"

#include <stdio.h>
#include <string.h>

#include "autoconf.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "io/pins.h"
#include "pico/stdlib.h"

static void caller_owner(pex_mod_t *m, char *out, size_t cap) {
    const char *n = m ? pex_name(m) : "host";
    snprintf(out, cap, "pex:%s", (n && n[0]) ? n : "pex");
}

static bool owns_pin(uint8_t pin, char *own, size_t cap) {
    if (pin >= PIN_COUNT) { return false; }
    caller_owner(pex_self(), own, cap);
    return pins_owned_by(pin, own);
}

static void reset_hw_pin(uint8_t pin) {
    gpio_set_dir((uint)pin, GPIO_IN);
    gpio_disable_pulls((uint)pin);
    gpio_deinit((uint)pin);
}

static void apply_flags(uint8_t pin, uint32_t flags) {
    gpio_init((uint)pin);
    gpio_set_pulls((uint)pin, (flags & PEX_GPIO_PULL_UP) != 0, (flags & PEX_GPIO_PULL_DN) != 0);
    if (flags & PEX_GPIO_OUT) {
        gpio_put((uint)pin, (flags & PEX_GPIO_INIT_HIGH) != 0);
        gpio_set_dir((uint)pin, GPIO_OUT);
    } else {
        gpio_set_dir((uint)pin, GPIO_IN);
    }
}

void pex_gw_gpio_unload(pex_mod_t *m) {
    if (!m) { return; }
    char own[24];
    caller_owner(m, own, sizeof own);
    for (uint8_t p = 0; p < PIN_COUNT; p++) {
        if (pins_owned_by(p, own)) {
            reset_hw_pin(p);
        }
    }
    pins_release_owner(own);
}

int pex_gpio_claim(uint8_t pin, uint32_t flags) {
    pins_init();
    if (pin >= PIN_COUNT) { return PEX_EINVAL; }
    char own[24];
    caller_owner(pex_self(), own, sizeof own);
    if (pins_owned_by(pin, own)) {
        apply_flags(pin, flags);
        return PEX_OK;
    }
    const char *err = NULL;
    if (!pins_claim(pin, PIN_FN_GPIO, PIN_OWNER_SCRIPT, own, &err)) {
        return pins_is_reserved(pin) ? PEX_EINVAL : PEX_EBUSY;
    }
    apply_flags(pin, flags);
    return PEX_OK;
}

int pex_gpio_release(uint8_t pin) {
    char own[24];
    if (!owns_pin(pin, own, sizeof own)) { return PEX_ENOENT; }
    reset_hw_pin(pin);
    const char *err = NULL;
    if (!pins_release(pin, &err)) { return PEX_EINVAL; }
    return PEX_OK;
}

int pex_gpio_dir(uint8_t pin, int out) {
    char own[24];
    if (!owns_pin(pin, own, sizeof own)) { return PEX_EINVAL; }
    gpio_set_dir((uint)pin, out ? GPIO_OUT : GPIO_IN);
    return PEX_OK;
}

int pex_gpio_pulls(uint8_t pin, int up, int down) {
    char own[24];
    if (!owns_pin(pin, own, sizeof own)) { return PEX_EINVAL; }
    gpio_set_pulls((uint)pin, up != 0, down != 0);
    return PEX_OK;
}

int pex_gpio_put(uint8_t pin, int val) {
    char own[24];
    if (!owns_pin(pin, own, sizeof own)) { return PEX_EINVAL; }
    gpio_put((uint)pin, val != 0);
    return PEX_OK;
}

int pex_gpio_get(uint8_t pin) {
    char own[24];
    if (!owns_pin(pin, own, sizeof own)) { return PEX_EINVAL; }
    return gpio_get((uint)pin) ? 1 : 0;
}

void pex_gpio_delay_ns(uint32_t ns) {
    if (ns == 0) { return; }
    uint32_t hz = clock_get_hz(clk_sys);
    uint64_t cyc = ((uint64_t)ns * hz + 999999999ULL) / 1000000000ULL;
    if (cyc == 0) { cyc = 1; }
    if (cyc > 0xffffffffULL) { cyc = 0xffffffffULL; }
    busy_wait_at_least_cycles((uint32_t)cyc);
}

int pex_gpio_shift(uint8_t clk_pin, uint8_t io_pin, uint32_t half_ns,
                   int drive_io, uint32_t tx, int nbits, uint32_t *rx) {
    if (nbits < 1 || nbits > 32 || clk_pin == io_pin) { return PEX_EINVAL; }
    char own[24];
    caller_owner(pex_self(), own, sizeof own);
    if (clk_pin >= PIN_COUNT || io_pin >= PIN_COUNT ||
        !pins_owned_by(clk_pin, own) || !pins_owned_by(io_pin, own)) {
        return PEX_EINVAL;
    }

    uint32_t half_cyc = 0;
    if (half_ns > 0) {
        uint64_t cyc = ((uint64_t)half_ns * clock_get_hz(clk_sys)) / 1000000000ULL;
        if (cyc > 0xffffffffULL) { cyc = 0xffffffffULL; }
        half_cyc = (uint32_t)cyc;
    }

    uint64_t clk_mask = 1ull << clk_pin;
    uint64_t io_mask = 1ull << io_pin;
    gpio_clr_mask64(clk_mask);
    gpio_set_dir_out_masked64(clk_mask);

    if (drive_io) {
        gpio_set_dir_out_masked64(io_mask);
        for (int i = 0; i < nbits; i++) {
            if (tx & 1u) { gpio_set_mask64(io_mask); }
            else         { gpio_clr_mask64(io_mask); }
            if (half_cyc) { busy_wait_at_least_cycles(half_cyc); }
            gpio_set_mask64(clk_mask);
            if (half_cyc) { busy_wait_at_least_cycles(half_cyc); }
            gpio_clr_mask64(clk_mask);
            tx >>= 1;
        }
    } else {
        gpio_set_dir_in_masked64(io_mask);
        uint32_t acc = 0;
        for (int i = 0; i < nbits; i++) {
            if (half_cyc) { busy_wait_at_least_cycles(half_cyc); }
            if (gpio_get_all64() & io_mask) { acc |= (1u << i); }
            gpio_set_mask64(clk_mask);
            if (half_cyc) { busy_wait_at_least_cycles(half_cyc); }
            gpio_clr_mask64(clk_mask);
        }
        if (rx) { *rx = acc; }
    }
    return PEX_OK;
}

static inline void gw_shift_out(uint64_t clk_mask, uint64_t io_mask, uint32_t half_cyc,
                                uint32_t tx, int nbits) {
    for (int i = 0; i < nbits; i++) {
        if (tx & 1u) { gpio_set_mask64(io_mask); }
        else         { gpio_clr_mask64(io_mask); }
        if (half_cyc) { busy_wait_at_least_cycles(half_cyc); }
        gpio_set_mask64(clk_mask);
        if (half_cyc) { busy_wait_at_least_cycles(half_cyc); }
        gpio_clr_mask64(clk_mask);
        tx >>= 1;
    }
}

int pex_gpio_swd_write_burst(uint8_t clk_pin, uint8_t io_pin, uint32_t half_ns,
                             uint8_t req, const uint32_t *words, uint32_t nwords) {
    if (nwords == 0u) { return PEX_OK; }
    if (!words || clk_pin == io_pin) { return PEX_EINVAL; }
    char own[24];
    caller_owner(pex_self(), own, sizeof own);
    if (clk_pin >= PIN_COUNT || io_pin >= PIN_COUNT ||
        !pins_owned_by(clk_pin, own) || !pins_owned_by(io_pin, own)) {
        return PEX_EINVAL;
    }
    uint32_t half_cyc = 0;
    if (half_ns > 0) {
        uint64_t cyc = ((uint64_t)half_ns * clock_get_hz(clk_sys)) / 1000000000ULL;
        if (cyc > 0xffffffffULL) { cyc = 0xffffffffULL; }
        half_cyc = (uint32_t)cyc;
    }
    uint64_t clk_mask = 1ull << clk_pin;
    uint64_t io_mask = 1ull << io_pin;
    gpio_clr_mask64(clk_mask);
    gpio_set_dir_out_masked64(clk_mask);
    for (uint32_t w = 0; w < nwords; w++) {
        uint32_t val = words[w];
        uint32_t par = (uint32_t)__builtin_parity(val);
        gpio_set_dir_out_masked64(io_mask);
        gw_shift_out(clk_mask, io_mask, half_cyc, (uint32_t)req, 8);
        gpio_set_dir_in_masked64(io_mask);
        for (int i = 0; i < 5; i++) {
            if (half_cyc) { busy_wait_at_least_cycles(half_cyc); }
            gpio_set_mask64(clk_mask);
            if (half_cyc) { busy_wait_at_least_cycles(half_cyc); }
            gpio_clr_mask64(clk_mask);
        }
        gpio_set_dir_out_masked64(io_mask);
        gw_shift_out(clk_mask, io_mask, half_cyc, val, 32);
        gw_shift_out(clk_mask, io_mask, half_cyc, par, 5); /* 1 parity + 4 idle low */
    }
    gw_shift_out(clk_mask, io_mask, half_cyc, 0u, 8);
    return PEX_OK;
}

int pex_gpio_spi_swd_open(uint8_t clk_pin, uint8_t mosi_pin, int16_t miso_pin, uint32_t freq_khz) {
    (void)clk_pin; (void)mosi_pin; (void)miso_pin; (void)freq_khz;
    return PEX_ENOTSUP;
}
void pex_gpio_spi_swd_close(void) {}
int pex_gpio_spi_swd_freq(uint32_t freq_khz) { (void)freq_khz; return PEX_ENOTSUP; }
int pex_gpio_spi_swd_xfer(const uint8_t *tx, uint8_t *rx, uint32_t nbits) {
    (void)tx; (void)rx; (void)nbits;
    return PEX_ENOTSUP;
}
int pex_gpio_spi_swd_write_burst(uint8_t req, const uint32_t *words, uint32_t nwords) {
    (void)req; (void)words; (void)nwords;
    return PEX_ENOTSUP;
}

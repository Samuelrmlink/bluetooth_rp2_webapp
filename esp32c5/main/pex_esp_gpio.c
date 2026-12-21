/*
 * PEX Group 18 (gpio v1.1) on ESP32-C5 / ESP32-C6.
 *
 * - Guards chip-reserved pins (flash/PSRAM MSPI, USB-JTAG, UART0, RF switch,
 *   and active W5500 SPI pins only when eth_present() is true).
 * - Accelerates bit-bang SWD / 1-wire (pex_gpio_shift & pex_gpio_swd_write_burst)
 *   using the ESP32-C5 / ESP32-C6 Dedicated GPIO peripheral (RISC-V CSRs 0x803,
 *   0x804, 0x805 -> 1 CPU cycle per pin toggle / OEN flip / sample) with an
 *   automatic fallback to direct GPIO peripheral registers if channels are busy.
 * - Caches CPU frequency once so bit-bang loops never invoke clock-tree queries.
 * - Releases every pin owned by a module back to hi-Z input on unload.
 */
#include "pex_esp_groups.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "sdkconfig.h"
#include "driver/dedic_gpio.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "hal/dedic_gpio_cpu_ll.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"

#include "net/eth_w5500.h"
#if CONFIG_BTGW_USBH_MAX3421
#include "usb/usbh_esp_core.h"
#endif
#if CONFIG_BTGW_SD_SPI
#include "sd_c5.h"
#endif

#if CONFIG_IDF_TARGET_ESP32C5
#define PEX_ESP_GPIO_MAX 29u /* GPIO 0..28 */
#elif CONFIG_IDF_TARGET_ESP32C6
#define PEX_ESP_GPIO_MAX 31u /* GPIO 0..30 */
#else
#error "pex_esp_gpio: target must be esp32c5 or esp32c6"
#endif

typedef struct {
    bool       claimed;
    bool       out_routed;
    pex_mod_t *owner;
} pin_slot_t;

static pin_slot_t s_pins[PEX_ESP_GPIO_MAX];

/* Cached 2-pin Dedicated GPIO CSR bundle for fast SWD / 1-wire shift pairs. */
static struct {
    dedic_gpio_bundle_handle_t hdl;
    pex_mod_t *owner;
    uint8_t    clk_pin;
    uint8_t    io_pin;
    uint32_t   clk_out_bit;
    uint32_t   io_out_bit;
    uint32_t   io_in_bit;
    uint32_t   out_val;  /* shadow of clk+io bits in CSR_GPIO_OUT_USER */
    uint32_t   oen_val;  /* shadow of clk+io bits in CSR_GPIO_OEN_USER */
} s_dedic;

static bool pin_reserved(uint8_t pin) {
    if (pin >= PEX_ESP_GPIO_MAX) { return true; }

#if CONFIG_IDF_TARGET_ESP32C5
    /* Flash & PSRAM MSPI0/1 (GPIO15..22), USB-JTAG (13, 14), UART0 (11, 12) */
    if (pin >= 15u && pin <= 22u) { return true; }
    if (pin == 13u || pin == 14u) { return true; }
    if (pin == 11u || pin == 12u) { return true; }
#elif CONFIG_IDF_TARGET_ESP32C6
    /* Flash SPI0/1 (GPIO24..30), USB-JTAG (12, 13), UART0 (16, 17) */
    if (pin >= 24u && pin <= 30u) { return true; }
    if (pin == 12u || pin == 13u) { return true; }
    if (pin == 16u || pin == 17u) { return true; }
#endif

#if CONFIG_BTGW_BOARD_RF_SWITCH
    if ((int)pin == CONFIG_BTGW_BOARD_RF_SWITCH_EN_GPIO ||
        (int)pin == CONFIG_BTGW_BOARD_RF_ANT_SEL_GPIO) {
        return true;
    }
#endif

    /* Only protect W5500 header pins when a W5500 chip was actually detected. */
    if (eth_present()) {
        if ((int)pin == CONFIG_ETH_W5500_SCK ||
            (int)pin == CONFIG_ETH_W5500_MOSI ||
            (int)pin == CONFIG_ETH_W5500_MISO ||
            (int)pin == CONFIG_ETH_W5500_CS) {
            return true;
        }
#if CONFIG_ETH_W5500_INT >= 0
        if ((int)pin == CONFIG_ETH_W5500_INT) { return true; }
#endif
#if CONFIG_ETH_W5500_RST >= 0
        if ((int)pin == CONFIG_ETH_W5500_RST) { return true; }
#endif
    }

#if CONFIG_BTGW_USBH_MAX3421
    if ((int)pin == CONFIG_BTGW_USBH_MAX3421_CS_PIN ||
        (int)pin == CONFIG_BTGW_USBH_MAX3421_INT_PIN) {
        return true;
    }
#if CONFIG_BTGW_USBH_MAX3421_RST_PIN >= 0
    if ((int)pin == CONFIG_BTGW_USBH_MAX3421_RST_PIN) { return true; }
#endif
#if CONFIG_BTGW_USBH_VBUS_PIN >= 0
    if ((int)pin == CONFIG_BTGW_USBH_VBUS_PIN) { return true; }
#endif
    if (usbh_esp_present()) {
        if ((int)pin == CONFIG_ETH_W5500_SCK ||
            (int)pin == CONFIG_ETH_W5500_MOSI ||
            (int)pin == CONFIG_ETH_W5500_MISO) {
            return true;
        }
    }
#endif

#if CONFIG_BTGW_SD_SPI
    if ((int)pin == CONFIG_BTGW_SD_CS) { return true; }
#if CONFIG_BTGW_SD_CD_PIN >= 0
    if ((int)pin == CONFIG_BTGW_SD_CD_PIN) { return true; }
#endif
    if (sd_c5_mounted()) {
        if ((int)pin == CONFIG_BTGW_SD_SCK ||
            (int)pin == CONFIG_BTGW_SD_MOSI ||
            (int)pin == CONFIG_BTGW_SD_MISO) {
            return true;
        }
    }
#endif

    return false;
}

static bool owns_pin(uint8_t pin) {
    if (pin >= PEX_ESP_GPIO_MAX) { return false; }
    return s_pins[pin].claimed && s_pins[pin].owner == pex_self();
}

static void dedic_release(void) {
    if (!s_dedic.hdl) { return; }
    dedic_gpio_del_bundle(s_dedic.hdl);
    uint8_t cp = s_dedic.clk_pin, ip = s_dedic.io_pin;
    s_dedic.hdl = NULL;
    s_dedic.owner = NULL;
    if (cp < PEX_ESP_GPIO_MAX) { s_pins[cp].out_routed = false; }
    if (ip < PEX_ESP_GPIO_MAX) { s_pins[ip].out_routed = false; }
}

static bool dedic_ensure(uint8_t clk_pin, uint8_t io_pin) {
    pex_mod_t *self = pex_self();
    if (s_dedic.hdl && s_dedic.owner == self &&
        s_dedic.clk_pin == clk_pin && s_dedic.io_pin == io_pin) {
        return true;
    }
    if (s_dedic.hdl) { dedic_release(); }

    const int gpios[2] = { (int)clk_pin, (int)io_pin };
    dedic_gpio_bundle_config_t cfg = {
        .gpio_array = gpios,
        .array_size = 2,
        .flags = { .in_en = 1, .out_en = 1 },
    };
    dedic_gpio_bundle_handle_t hdl = NULL;
    if (dedic_gpio_new_bundle(&cfg, &hdl) != ESP_OK || !hdl) {
        return false;
    }
    uint32_t out_off = 0, in_off = 0;
    dedic_gpio_get_out_offset(hdl, &out_off);
    dedic_gpio_get_in_offset(hdl, &in_off);

    s_dedic.hdl         = hdl;
    s_dedic.owner       = self;
    s_dedic.clk_pin     = clk_pin;
    s_dedic.io_pin      = io_pin;
    s_dedic.clk_out_bit = 1u << out_off;
    s_dedic.io_out_bit  = 1u << (out_off + 1u);
    s_dedic.io_in_bit   = 1u << (in_off + 1u);
    s_dedic.out_val     = s_dedic.io_out_bit; /* clk=0, io=1 */
    s_dedic.oen_val     = s_dedic.clk_out_bit | s_dedic.io_out_bit;
    RV_CLEAR_CSR(CSR_GPIO_OUT_USER, s_dedic.clk_out_bit);
    RV_SET_CSR(CSR_GPIO_OUT_USER, s_dedic.io_out_bit);
    RV_SET_CSR(CSR_GPIO_OEN_USER, s_dedic.oen_val);
    return true;
}

static bool dedic_has_pin(uint8_t pin, uint32_t *out_bit, uint32_t *in_bit) {
    if (!s_dedic.hdl) { return false; }
    if (pin == s_dedic.clk_pin) {
        if (out_bit) { *out_bit = s_dedic.clk_out_bit; }
        if (in_bit)  { *in_bit  = s_dedic.io_in_bit >> 1; }
        return true;
    }
    if (pin == s_dedic.io_pin) {
        if (out_bit) { *out_bit = s_dedic.io_out_bit; }
        if (in_bit)  { *in_bit  = s_dedic.io_in_bit; }
        return true;
    }
    return false;
}

static void apply_pulls(uint8_t pin, int up, int down) {
    gpio_pull_mode_t mode;
    if (up && down) { mode = GPIO_PULLUP_PULLDOWN; }
    else if (up)    { mode = GPIO_PULLUP_ONLY; }
    else if (down)  { mode = GPIO_PULLDOWN_ONLY; }
    else            { mode = GPIO_FLOATING; }
    gpio_set_pull_mode((gpio_num_t)pin, mode);
}

static void reset_hw_pin(uint8_t pin) {
    if (s_dedic.hdl && (pin == s_dedic.clk_pin || pin == s_dedic.io_pin)) {
        dedic_release();
    }
    uint32_t mask = 1u << pin;
    REG_WRITE(GPIO_ENABLE_W1TC_REG, mask);
    gpio_reset_pin((gpio_num_t)pin);
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
    gpio_set_pull_mode((gpio_num_t)pin, GPIO_FLOATING);
}

static void apply_flags(uint8_t pin, uint32_t flags) {
    if (s_dedic.hdl && (pin == s_dedic.clk_pin || pin == s_dedic.io_pin)) {
        dedic_release();
    }
    uint32_t mask = 1u << pin;
    gpio_reset_pin((gpio_num_t)pin);
    apply_pulls(pin, (flags & PEX_GPIO_PULL_UP) != 0u, (flags & PEX_GPIO_PULL_DN) != 0u);
    if (flags & PEX_GPIO_OUT) {
        REG_WRITE((flags & PEX_GPIO_INIT_HIGH) ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, mask);
        gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT_OUTPUT);
        s_pins[pin].out_routed = true;
    } else {
        gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
        s_pins[pin].out_routed = false;
    }
}

static inline uint32_t cpu_mhz(void) {
#if defined(CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ) && CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ > 0
    return (uint32_t)CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;
#elif CONFIG_IDF_TARGET_ESP32C5
    return 240u;
#else
    return 160u;
#endif
}

static inline void delay_cycles(uint32_t cycles) {
    if (cycles == 0u) { return; }
    uint32_t start = (uint32_t)esp_cpu_get_cycle_count();
    while ((uint32_t)((uint32_t)esp_cpu_get_cycle_count() - start) < cycles) {
        __asm__ volatile("" ::: "memory");
    }
}

static struct {
    bool                 open;
    pex_mod_t           *owner;
    spi_device_handle_t  dev;
    uint8_t              clk_pin;
    uint8_t              mosi_pin;
    uint8_t              miso_pin;
    uint32_t             freq_khz;
    uint8_t             *dma_buf;
} s_spi_swd;

#define SPI_SWD_BURST_MAX_WORDS 256u
#define SPI_SWD_DMA_BUF_SZ      (SPI_SWD_BURST_MAX_WORDS * 6u + 16u)

static void spi_swd_close_internal(void) {
    if (!s_spi_swd.open) { return; }
    if (s_spi_swd.dev) {
        spi_bus_remove_device(s_spi_swd.dev);
        s_spi_swd.dev = NULL;
    }
    spi_bus_free(SPI2_HOST);
    if (s_spi_swd.dma_buf) {
        heap_caps_free(s_spi_swd.dma_buf);
        s_spi_swd.dma_buf = NULL;
    }
    uint8_t ps[3] = { s_spi_swd.clk_pin, s_spi_swd.mosi_pin, s_spi_swd.miso_pin };
    for (int i = 0; i < 3; i++) {
        if (ps[i] < PEX_ESP_GPIO_MAX) {
            gpio_reset_pin((gpio_num_t)ps[i]);
            gpio_set_direction((gpio_num_t)ps[i], GPIO_MODE_INPUT);
            gpio_set_pull_mode((gpio_num_t)ps[i], GPIO_FLOATING);
            s_pins[ps[i]].claimed    = false;
            s_pins[ps[i]].out_routed = false;
            s_pins[ps[i]].owner      = NULL;
        }
    }
    s_spi_swd.open  = false;
    s_spi_swd.owner = NULL;
}

void pex_esp_gpio_unload(pex_mod_t *m) {
    if (!m) { return; }
    if (s_spi_swd.open && s_spi_swd.owner == m) {
        spi_swd_close_internal();
    }
    if (s_dedic.hdl && s_dedic.owner == m) {
        dedic_release();
    }
    for (uint8_t p = 0; p < PEX_ESP_GPIO_MAX; p++) {
        if (s_pins[p].claimed && s_pins[p].owner == m) {
            reset_hw_pin(p);
            s_pins[p].claimed    = false;
            s_pins[p].out_routed = false;
            s_pins[p].owner      = NULL;
        }
    }
}

int pex_gpio_claim(uint8_t pin, uint32_t flags) {
    if (pin_reserved(pin)) { return PEX_EINVAL; }
    pex_mod_t *self = pex_self();
    if (s_pins[pin].claimed) {
        if (s_pins[pin].owner != self) { return PEX_EBUSY; }
        apply_flags(pin, flags);
        return PEX_OK;
    }
    s_pins[pin].claimed    = true;
    s_pins[pin].out_routed = false;
    s_pins[pin].owner      = self;
    apply_flags(pin, flags);
    return PEX_OK;
}

int pex_gpio_release(uint8_t pin) {
    if (!owns_pin(pin)) { return PEX_ENOENT; }
    reset_hw_pin(pin);
    s_pins[pin].claimed    = false;
    s_pins[pin].out_routed = false;
    s_pins[pin].owner      = NULL;
    return PEX_OK;
}

int pex_gpio_dir(uint8_t pin, int out) {
    if (!owns_pin(pin)) { return PEX_EINVAL; }
    uint32_t ob = 0;
    if (dedic_has_pin(pin, &ob, NULL)) {
        if (out) { RV_SET_CSR(CSR_GPIO_OEN_USER, ob); }
        else     { RV_CLEAR_CSR(CSR_GPIO_OEN_USER, ob); }
        return PEX_OK;
    }
    uint32_t mask = 1u << pin;
    if (out) {
        if (!s_pins[pin].out_routed) {
            gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT_OUTPUT);
            s_pins[pin].out_routed = true;
        } else {
            REG_WRITE(GPIO_ENABLE_W1TS_REG, mask);
        }
    } else {
        REG_WRITE(GPIO_ENABLE_W1TC_REG, mask);
    }
    return PEX_OK;
}

int pex_gpio_pulls(uint8_t pin, int up, int down) {
    if (!owns_pin(pin)) { return PEX_EINVAL; }
    apply_pulls(pin, up, down);
    return PEX_OK;
}

int pex_gpio_put(uint8_t pin, int val) {
    if (!owns_pin(pin)) { return PEX_EINVAL; }
    uint32_t ob = 0;
    if (dedic_has_pin(pin, &ob, NULL)) {
        if (val) { RV_SET_CSR(CSR_GPIO_OUT_USER, ob); }
        else     { RV_CLEAR_CSR(CSR_GPIO_OUT_USER, ob); }
        return PEX_OK;
    }
    uint32_t mask = 1u << pin;
    REG_WRITE(val ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, mask);
    return PEX_OK;
}

int pex_gpio_get(uint8_t pin) {
    if (!owns_pin(pin)) { return PEX_EINVAL; }
    uint32_t ib = 0;
    if (dedic_has_pin(pin, NULL, &ib)) {
        return (RV_READ_CSR(CSR_GPIO_IN_USER) & ib) ? 1 : 0;
    }
    return (REG_READ(GPIO_IN_REG) & (1u << pin)) ? 1 : 0;
}

void pex_gpio_delay_ns(uint32_t ns) {
    if (ns == 0u) { return; }
    if (ns >= 1000000u) {
        esp_rom_delay_us(ns / 1000u);
        ns %= 1000u;
        if (ns == 0u) { return; }
    }
    uint32_t cyc = (ns * cpu_mhz() + 999u) / 1000u;
    if (cyc == 0u) { cyc = 1u; }
    delay_cycles(cyc);
}

static inline uint32_t calc_half_cyc(uint32_t half_ns, uint32_t overhead) {
    if (half_ns == 0u) { return 0u; }
    uint32_t c = (uint32_t)(((uint64_t)half_ns * (uint64_t)cpu_mhz()) / 1000ULL);
    return (c > overhead) ? (c - overhead) : 0u;
}

/* 1-cycle-per-edge Dedicated GPIO CSR shift helpers */
static inline void dedic_shift_out(uint32_t clk_b, uint32_t io_b, uint32_t half_cyc,
                                   uint32_t tx, int nbits) {
    uint32_t pair_mask = clk_b | io_b;
    uint32_t other = RV_READ_CSR(CSR_GPIO_OUT_USER) & ~pair_mask;
    if (half_cyc == 0u) {
        for (int i = 0; i < nbits; i++) {
            uint32_t lo = other | ((tx & 1u) ? io_b : 0u);
            RV_WRITE_CSR(CSR_GPIO_OUT_USER, lo);
            __asm__ volatile("nop\nnop");
            RV_WRITE_CSR(CSR_GPIO_OUT_USER, lo | clk_b);
            tx >>= 1;
        }
        RV_WRITE_CSR(CSR_GPIO_OUT_USER, other);
    } else {
        for (int i = 0; i < nbits; i++) {
            uint32_t lo = other | ((tx & 1u) ? io_b : 0u);
            RV_WRITE_CSR(CSR_GPIO_OUT_USER, lo);
            delay_cycles(half_cyc);
            RV_WRITE_CSR(CSR_GPIO_OUT_USER, lo | clk_b);
            delay_cycles(half_cyc);
            tx >>= 1;
        }
        RV_WRITE_CSR(CSR_GPIO_OUT_USER, other);
    }
}

static inline uint32_t dedic_shift_in(uint32_t clk_b, uint32_t io_in_b, uint32_t half_cyc,
                                      int nbits) {
    uint32_t other = RV_READ_CSR(CSR_GPIO_OUT_USER) & ~clk_b;
    uint32_t acc = 0u;
    if (half_cyc == 0u) {
        for (int i = 0; i < nbits; i++) {
            RV_WRITE_CSR(CSR_GPIO_OUT_USER, other);
            __asm__ volatile("nop\nnop");
            if (RV_READ_CSR(CSR_GPIO_IN_USER) & io_in_b) { acc |= (1u << i); }
            RV_WRITE_CSR(CSR_GPIO_OUT_USER, other | clk_b);
            __asm__ volatile("nop\nnop");
        }
        RV_WRITE_CSR(CSR_GPIO_OUT_USER, other);
    } else {
        for (int i = 0; i < nbits; i++) {
            RV_WRITE_CSR(CSR_GPIO_OUT_USER, other);
            delay_cycles(half_cyc);
            if (RV_READ_CSR(CSR_GPIO_IN_USER) & io_in_b) { acc |= (1u << i); }
            RV_WRITE_CSR(CSR_GPIO_OUT_USER, other | clk_b);
            delay_cycles(half_cyc);
        }
        RV_WRITE_CSR(CSR_GPIO_OUT_USER, other);
    }
    return acc;
}

int pex_gpio_shift(uint8_t clk_pin, uint8_t io_pin, uint32_t half_ns,
                   int drive_io, uint32_t tx, int nbits, uint32_t *rx) {
    if (nbits < 1 || nbits > 32 || clk_pin == io_pin) { return PEX_EINVAL; }
    if (!owns_pin(clk_pin) || !owns_pin(io_pin)) { return PEX_EINVAL; }

    if (dedic_ensure(clk_pin, io_pin)) {
        uint32_t half_cyc = calc_half_cyc(half_ns, 6u);
        uint32_t clk_b = s_dedic.clk_out_bit;
        uint32_t io_b  = s_dedic.io_out_bit;
        if (drive_io) {
            RV_SET_CSR(CSR_GPIO_OEN_USER, clk_b | io_b);
            dedic_shift_out(clk_b, io_b, half_cyc, tx, nbits);
        } else {
            RV_SET_CSR(CSR_GPIO_OEN_USER, clk_b);
            RV_CLEAR_CSR(CSR_GPIO_OEN_USER, io_b);
            uint32_t acc = dedic_shift_in(clk_b, s_dedic.io_in_bit, half_cyc, nbits);
            if (rx) { *rx = acc; }
        }
        return PEX_OK;
    }

    /* Fallback: direct GPIO APB registers */
    uint32_t half_cyc = calc_half_cyc(half_ns, 0u);
    uint32_t clk_mask = 1u << clk_pin;
    uint32_t io_mask  = 1u << io_pin;
    REG_WRITE(GPIO_OUT_W1TC_REG, clk_mask);
    if (!s_pins[clk_pin].out_routed) {
        gpio_set_direction((gpio_num_t)clk_pin, GPIO_MODE_INPUT_OUTPUT);
        s_pins[clk_pin].out_routed = true;
    } else {
        REG_WRITE(GPIO_ENABLE_W1TS_REG, clk_mask);
    }
    if (drive_io) {
        REG_WRITE((tx & 1u) ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, io_mask);
        if (!s_pins[io_pin].out_routed) {
            gpio_set_direction((gpio_num_t)io_pin, GPIO_MODE_INPUT_OUTPUT);
            s_pins[io_pin].out_routed = true;
        } else {
            REG_WRITE(GPIO_ENABLE_W1TS_REG, io_mask);
        }
        for (int i = 0; i < nbits; i++) {
            REG_WRITE((tx & 1u) ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, io_mask);
            if (half_cyc) { delay_cycles(half_cyc); }
            REG_WRITE(GPIO_OUT_W1TS_REG, clk_mask);
            if (half_cyc) { delay_cycles(half_cyc); }
            REG_WRITE(GPIO_OUT_W1TC_REG, clk_mask);
            tx >>= 1;
        }
    } else {
        REG_WRITE(GPIO_ENABLE_W1TC_REG, io_mask);
        uint32_t acc = 0u;
        for (int i = 0; i < nbits; i++) {
            if (half_cyc) { delay_cycles(half_cyc); }
            if (REG_READ(GPIO_IN_REG) & io_mask) { acc |= (1u << i); }
            REG_WRITE(GPIO_OUT_W1TS_REG, clk_mask);
            if (half_cyc) { delay_cycles(half_cyc); }
            REG_WRITE(GPIO_OUT_W1TC_REG, clk_mask);
        }
        if (rx) { *rx = acc; }
    }
    return PEX_OK;
}

int pex_gpio_swd_write_burst(uint8_t clk_pin, uint8_t io_pin, uint32_t half_ns,
                             uint8_t req, const uint32_t *words, uint32_t nwords) {
    if (nwords == 0u) { return PEX_OK; }
    if (!words || clk_pin == io_pin) { return PEX_EINVAL; }
    if (!owns_pin(clk_pin) || !owns_pin(io_pin)) { return PEX_EINVAL; }

    if (dedic_ensure(clk_pin, io_pin)) {
        uint32_t half_cyc = calc_half_cyc(half_ns, 6u);
        uint32_t clk_b = s_dedic.clk_out_bit;
        uint32_t io_b  = s_dedic.io_out_bit;
        uint32_t other = RV_READ_CSR(CSR_GPIO_OUT_USER) & ~(clk_b | io_b);

        RV_SET_CSR(CSR_GPIO_OEN_USER, clk_b);
        for (uint32_t w = 0; w < nwords; w++) {
            uint32_t val = words[w];
            uint32_t par = (uint32_t)__builtin_parity(val);

            /* 8-bit SWD request header (host drives SWDIO) */
            RV_SET_CSR(CSR_GPIO_OEN_USER, io_b);
            dedic_shift_out(clk_b, io_b, half_cyc, (uint32_t)req, 8);

            /* 5 clocks with SWDIO tri-stated: 1 turn + 3 ACK + 1 turn */
            RV_CLEAR_CSR(CSR_GPIO_OEN_USER, io_b);
            for (int i = 0; i < 5; i++) {
                RV_WRITE_CSR(CSR_GPIO_OUT_USER, other);
                if (half_cyc) { delay_cycles(half_cyc); }
                else { __asm__ volatile("nop\nnop"); }
                RV_WRITE_CSR(CSR_GPIO_OUT_USER, other | clk_b);
                if (half_cyc) { delay_cycles(half_cyc); }
                else { __asm__ volatile("nop\nnop"); }
            }
            RV_WRITE_CSR(CSR_GPIO_OUT_USER, other);

            /* 32-bit data + 1-bit parity + 4 idle low clocks (host drives SWDIO) */
            RV_SET_CSR(CSR_GPIO_OEN_USER, io_b);
            dedic_shift_out(clk_b, io_b, half_cyc, val, 32);
            dedic_shift_out(clk_b, io_b, half_cyc, par, 5);
        }
        /* 8 trailing idle low clocks so last AHB-AP write completes */
        dedic_shift_out(clk_b, io_b, half_cyc, 0u, 8);
        return PEX_OK;
    }

    /* Fallback via pex_gpio_shift if dedicated channels unavailable */
    for (uint32_t w = 0; w < nwords; w++) {
        uint32_t val = words[w];
        uint32_t par = (uint32_t)__builtin_parity(val);
        int rc = pex_gpio_shift(clk_pin, io_pin, half_ns, 1, req, 8, NULL);
        if (rc < 0) { return rc; }
        rc = pex_gpio_shift(clk_pin, io_pin, half_ns, 0, 0, 5, NULL);
        if (rc < 0) { return rc; }
        rc = pex_gpio_shift(clk_pin, io_pin, half_ns, 1, val, 32, NULL);
        if (rc < 0) { return rc; }
        rc = pex_gpio_shift(clk_pin, io_pin, half_ns, 1, par, 5, NULL);
        if (rc < 0) { return rc; }
    }
    return pex_gpio_shift(clk_pin, io_pin, half_ns, 1, 0u, 8, NULL);
}

/* ---- Hardware GPSPI2 + GDMA SWD (4-wire resistor-bridged MOSI+MISO) ---- */

static int spi_swd_add_dev(uint32_t freq_khz) {
    if (freq_khz < 100u) { freq_khz = 100u; }
    if (freq_khz > 20000u) { freq_khz = 20000u; }
    spi_device_interface_config_t dcfg = {
        .mode           = 0,
        .clock_source   = SPI_CLK_SRC_DEFAULT,
        .clock_speed_hz = (int)(freq_khz * 1000u),
        .spics_io_num   = -1,
        .queue_size     = 1,
        .flags          = SPI_DEVICE_BIT_LSBFIRST | SPI_DEVICE_NO_DUMMY,
    };
    spi_device_handle_t h = NULL;
    esp_err_t e = spi_bus_add_device(SPI2_HOST, &dcfg, &h);
    if (e != ESP_OK || !h) { return PEX_EIO; }
    s_spi_swd.dev      = h;
    s_spi_swd.freq_khz = freq_khz;
    return PEX_OK;
}

int pex_gpio_spi_swd_open(uint8_t clk_pin, uint8_t mosi_pin, int16_t miso_pin, uint32_t freq_khz) {
    if (eth_present()) { return PEX_EBUSY; }
#if CONFIG_BTGW_USBH_MAX3421
    if (usbh_esp_present()) { return PEX_EBUSY; }
#endif
    if (miso_pin < 0 || miso_pin >= (int16_t)PEX_ESP_GPIO_MAX) { return PEX_EINVAL; }
    uint8_t mi = (uint8_t)miso_pin;
    if (clk_pin == mosi_pin || clk_pin == mi || mosi_pin == mi) { return PEX_EINVAL; }
    if (pin_reserved(clk_pin) || pin_reserved(mosi_pin) || pin_reserved(mi)) { return PEX_EINVAL; }

    pex_mod_t *self = pex_self();
    if (s_spi_swd.open) {
        if (s_spi_swd.owner != self) { return PEX_EBUSY; }
        spi_swd_close_internal();
    }
    uint8_t ps[3] = { clk_pin, mosi_pin, mi };
    for (int i = 0; i < 3; i++) {
        if (s_pins[ps[i]].claimed && s_pins[ps[i]].owner != self) { return PEX_EBUSY; }
    }
    if (s_dedic.hdl && (s_dedic.clk_pin == clk_pin || s_dedic.clk_pin == mosi_pin || s_dedic.clk_pin == mi ||
                        s_dedic.io_pin == clk_pin  || s_dedic.io_pin == mosi_pin  || s_dedic.io_pin == mi)) {
        dedic_release();
    }

    uint8_t *buf = (uint8_t *)heap_caps_aligned_alloc(64, SPI_SWD_DMA_BUF_SZ,
                                                      MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) { return PEX_ENOMEM; }

    spi_bus_config_t bcfg = {
        .mosi_io_num     = (int)mosi_pin,
        .miso_io_num     = (int)mi,
        .sclk_io_num     = (int)clk_pin,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .data4_io_num    = -1,
        .data5_io_num    = -1,
        .data6_io_num    = -1,
        .data7_io_num    = -1,
        .max_transfer_sz = (int)SPI_SWD_DMA_BUF_SZ,
        .flags           = SPICOMMON_BUSFLAG_MASTER,
    };
    if (spi_bus_initialize(SPI2_HOST, &bcfg, SPI_DMA_CH_AUTO) != ESP_OK) {
        heap_caps_free(buf);
        return PEX_EBUSY;
    }
    if (spi_swd_add_dev(freq_khz ? freq_khz : 4000u) != PEX_OK) {
        spi_bus_free(SPI2_HOST);
        heap_caps_free(buf);
        return PEX_EIO;
    }
    gpio_set_pull_mode((gpio_num_t)mi, GPIO_PULLUP_ONLY);

    s_spi_swd.open     = true;
    s_spi_swd.owner    = self;
    s_spi_swd.clk_pin  = clk_pin;
    s_spi_swd.mosi_pin = mosi_pin;
    s_spi_swd.miso_pin = mi;
    s_spi_swd.dma_buf  = buf;
    for (int i = 0; i < 3; i++) {
        s_pins[ps[i]].claimed    = true;
        s_pins[ps[i]].out_routed = false;
        s_pins[ps[i]].owner      = self;
    }
    return PEX_OK;
}

void pex_gpio_spi_swd_close(void) {
    if (!s_spi_swd.open || s_spi_swd.owner != pex_self()) { return; }
    spi_swd_close_internal();
}

int pex_gpio_spi_swd_freq(uint32_t freq_khz) {
    if (!s_spi_swd.open || s_spi_swd.owner != pex_self()) { return PEX_ESTATE; }
    if (s_spi_swd.dev) {
        spi_bus_remove_device(s_spi_swd.dev);
        s_spi_swd.dev = NULL;
    }
    return spi_swd_add_dev(freq_khz);
}

int pex_gpio_spi_swd_xfer(const uint8_t *tx, uint8_t *rx, uint32_t nbits) {
    if (!s_spi_swd.open || s_spi_swd.owner != pex_self() || !s_spi_swd.dev) { return PEX_ESTATE; }
    if (nbits == 0u) { return PEX_OK; }
    uint32_t nbytes = (nbits + 7u) / 8u;

    if (nbits <= 32u) {
        spi_transaction_t t;
        memset(&t, 0, sizeof t);
        t.length = nbits;
        t.flags  = SPI_TRANS_USE_TXDATA | (rx ? SPI_TRANS_USE_RXDATA : 0u);
        if (tx) { memcpy(t.tx_data, tx, nbytes); }
        else    { memset(t.tx_data, 0xFF, nbytes); }
        if (spi_device_polling_transmit(s_spi_swd.dev, &t) != ESP_OK) { return PEX_EIO; }
        if (rx) { memcpy(rx, t.rx_data, nbytes); }
        return PEX_OK;
    }

    if (nbytes > SPI_SWD_DMA_BUF_SZ / 2u) { return PEX_EINVAL; }
    uint8_t *tbuf = s_spi_swd.dma_buf;
    uint8_t *rbuf = rx ? (s_spi_swd.dma_buf + (SPI_SWD_DMA_BUF_SZ / 2u)) : NULL;
    if (tx) { memcpy(tbuf, tx, nbytes); }
    else    { memset(tbuf, 0xFF, nbytes); }
    spi_transaction_t t;
    memset(&t, 0, sizeof t);
    t.length    = nbits;
    t.tx_buffer = tbuf;
    t.rx_buffer = rbuf;
    /* Short SWD packet (e.g. 48 bits = 6 bytes): polling avoids RTOS context switch */
    esp_err_t e = (nbits <= 64u)
        ? spi_device_polling_transmit(s_spi_swd.dev, &t)
        : spi_device_transmit(s_spi_swd.dev, &t);
    if (e != ESP_OK) { return PEX_EIO; }
    if (rx) { memcpy(rx, rbuf, nbytes); }
    return PEX_OK;
}

int pex_gpio_spi_swd_write_burst(uint8_t req, const uint32_t *words, uint32_t nwords) {
    if (!s_spi_swd.open || s_spi_swd.owner != pex_self() || !s_spi_swd.dev) { return PEX_ESTATE; }
    if (nwords == 0u) { return PEX_OK; }
    if (!words) { return PEX_EINVAL; }

    uint32_t done = 0u;
    while (done < nwords) {
        uint32_t batch = nwords - done;
        if (batch > SPI_SWD_BURST_MAX_WORDS) { batch = SPI_SWD_BURST_MAX_WORDS; }
        uint8_t *p = s_spi_swd.dma_buf;
        for (uint32_t i = 0; i < batch; i++) {
            uint32_t v   = words[done + i];
            uint32_t par = (uint32_t)__builtin_parity(v);
            p[0] = req;
            p[1] = (uint8_t)(0x1Fu | ((v & 0x07u) << 5));
            p[2] = (uint8_t)((v >> 3) & 0xFFu);
            p[3] = (uint8_t)((v >> 11) & 0xFFu);
            p[4] = (uint8_t)((v >> 19) & 0xFFu);
            p[5] = (uint8_t)(((v >> 27) & 0x1Fu) | (par << 5));
            p += 6;
        }
        uint32_t total_bytes = batch * 6u;
        if (done + batch >= nwords) {
            *p = 0x00u; /* 8 trailing idle zero clocks after last word */
            total_bytes += 1u;
        }
        spi_transaction_t t;
        memset(&t, 0, sizeof t);
        t.length    = total_bytes * 8u;
        t.tx_buffer = s_spi_swd.dma_buf;
        t.rx_buffer = NULL;
        /* Interrupt-driven GDMA: CPU sleeps and services Wi-Fi/TCP during burst! */
        if (spi_device_transmit(s_spi_swd.dev, &t) != ESP_OK) { return PEX_EIO; }
        done += batch;
    }
    return PEX_OK;
}

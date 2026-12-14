/*
 * Standardized target hardware register HAL for mcu_commander.
 *
 * Bridges capability and silicon register differences across RP2040, RP2350,
 * EFR32MG21, EFR32MG24, and SAMD21 using only SWD 32-bit memory reads/writes,
 * enabling any connected target MCU to act as a GPIO / SPI / I2C extension of
 * the main BTGW MCU without requiring custom target firmware.
 */
#include "mcu_hal.h"
#include "pex.h"

#include <string.h>

static const mcu_backend_desc_t k_backends[] = {
    {
        .family      = MCU_FAM_RP2040,
        .family_name = "rp2040",
        .module_name = "swd_rp2040",
        .transport   = "swd",
        .flash_base  = 0x10000000u,
        .flash_size  = 2u * 1024u * 1024u,
        .ram_base    = 0x20000000u,
        .ram_size    = 264u * 1024u,
        .gpio_count  = 30u,
        .caps        = MCU_CAP_SWD | MCU_CAP_FLASH_TAR | MCU_CAP_FLASH_BIN |
                       MCU_CAP_LFS | MCU_CAP_RTT | MCU_CAP_MEM |
                       MCU_CAP_GPIO | MCU_CAP_SPI | MCU_CAP_I2C,
    },
    {
        .family      = MCU_FAM_RP2350,
        .family_name = "rp2350",
        .module_name = "swd_rp2350",
        .transport   = "swd",
        .flash_base  = 0x10000000u,
        .flash_size  = 4u * 1024u * 1024u,
        .ram_base    = 0x20000000u,
        .ram_size    = 520u * 1024u,
        .gpio_count  = 48u,
        .caps        = MCU_CAP_SWD | MCU_CAP_FLASH_TAR | MCU_CAP_FLASH_BIN |
                       MCU_CAP_LFS | MCU_CAP_RTT | MCU_CAP_MEM |
                       MCU_CAP_GPIO | MCU_CAP_SPI | MCU_CAP_I2C | MCU_CAP_RISCV,
    },
    {
        .family      = MCU_FAM_EFR32MG21,
        .family_name = "efr32mg21",
        .module_name = "swd_efr32mg21",
        .transport   = "swd",
        .flash_base  = 0x00000000u,
        .flash_size  = 1024u * 1024u,
        .ram_base    = 0x20000000u,
        .ram_size    = 96u * 1024u,
        .gpio_count  = 64u, /* PA0..PD15 */
        .caps        = MCU_CAP_SWD | MCU_CAP_FLASH_TAR | MCU_CAP_FLASH_BIN |
                       MCU_CAP_RTT | MCU_CAP_DCI | MCU_CAP_MEM |
                       MCU_CAP_GPIO | MCU_CAP_SPI | MCU_CAP_I2C,
    },
    {
        .family      = MCU_FAM_EFR32MG24,
        .family_name = "efr32mg24",
        .module_name = "swd_efr32mg24",
        .transport   = "swd",
        .flash_base  = 0x08000000u,
        .flash_size  = 1536u * 1024u,
        .ram_base    = 0x20000000u,
        .ram_size    = 256u * 1024u,
        .gpio_count  = 64u, /* PA0..PD15 */
        .caps        = MCU_CAP_SWD | MCU_CAP_FLASH_TAR | MCU_CAP_FLASH_BIN |
                       MCU_CAP_RTT | MCU_CAP_DCI | MCU_CAP_MEM |
                       MCU_CAP_GPIO | MCU_CAP_SPI | MCU_CAP_I2C,
    },
    {
        .family      = MCU_FAM_SAMD21,
        .family_name = "samd21",
        .module_name = "swd_samd21",
        .transport   = "swd",
        .flash_base  = 0x00000000u,
        .flash_size  = 256u * 1024u,
        .ram_base    = 0x20000000u,
        .ram_size    = 32u * 1024u,
        .gpio_count  = 64u, /* PA0..PB31 */
        .caps        = MCU_CAP_SWD | MCU_CAP_FLASH_TAR | MCU_CAP_FLASH_BIN |
                       MCU_CAP_RTT | MCU_CAP_MEM |
                       MCU_CAP_GPIO | MCU_CAP_SPI | MCU_CAP_I2C,
    },
    {
        .family      = MCU_FAM_BLE_MCUMGR,
        .family_name = "ble_mcumgr",
        .module_name = "mcumgr_ble",
        .transport   = "ble",
        .flash_base  = 0u,
        .flash_size  = 0u,
        .ram_base    = 0u,
        .ram_size    = 0u,
        .gpio_count  = 0u,
        .caps        = MCU_CAP_BLE_OTA | MCU_CAP_FLASH_BIN,
    },
    {
        .family      = MCU_FAM_RL78_L13,
        .family_name = "rl78_l13",
        .module_name = "rl78_tool0",
        .transport   = "tool0",
        .flash_base  = 0x00000000u,
        .flash_size  = 128u * 1024u,
        .ram_base    = 0u,
        .ram_size    = 0u,
        .gpio_count  = 0u,
        .caps        = MCU_CAP_TOOL0 | MCU_CAP_FLASH_TAR | MCU_CAP_FLASH_BIN,
    },
};

const mcu_backend_desc_t *mcu_backend_table(size_t *count) {
    if (count) { *count = sizeof(k_backends) / sizeof(k_backends[0]); }
    return k_backends;
}

const mcu_backend_desc_t *mcu_backend_find(const char *name) {
    if (!name || !name[0]) { return NULL; }
    size_t n = sizeof(k_backends) / sizeof(k_backends[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(k_backends[i].module_name, name) == 0 ||
            strcmp(k_backends[i].family_name, name) == 0) {
            return &k_backends[i];
        }
    }
    return NULL;
}

const mcu_backend_desc_t *mcu_backend_by_family(mcu_family_t fam) {
    size_t n = sizeof(k_backends) / sizeof(k_backends[0]);
    for (size_t i = 0; i < n; i++) {
        if (k_backends[i].family == fam) { return &k_backends[i]; }
    }
    return NULL;
}

static int parse_uint(const char *s, uint32_t *out) {
    if (!s || !s[0]) { return 0; }
    uint32_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') { return 0; }
        v = v * 10u + (uint32_t)(*s - '0');
    }
    *out = v;
    return 1;
}

int mcu_hal_parse_pin(mcu_family_t fam, const char *spec) {
    const mcu_backend_desc_t *d = mcu_backend_by_family(fam);
    if (!d || d->gpio_count == 0u || !spec || !spec[0]) { return PEX_EINVAL; }

    uint32_t num = 0;
    if (parse_uint(spec, &num)) {
        return (num < d->gpio_count) ? (int)num : PEX_EINVAL;
    }
    /* "GP17" / "gp17" */
    if ((spec[0] == 'G' || spec[0] == 'g') && (spec[1] == 'P' || spec[1] == 'p')) {
        if (parse_uint(spec + 2, &num) && num < d->gpio_count) { return (int)num; }
        return PEX_EINVAL;
    }
    /* "PA07" / "PB01" / "PC03" / "PD02" */
    if ((spec[0] == 'P' || spec[0] == 'p') && spec[1] && spec[2]) {
        char pc = spec[1];
        if (pc >= 'a' && pc <= 'd') { pc = (char)(pc - 'a' + 'A'); }
        if (pc < 'A' || pc > 'D') { return PEX_EINVAL; }
        uint32_t port = (uint32_t)(pc - 'A');
        if (!parse_uint(spec + 2, &num)) { return PEX_EINVAL; }
        if (fam == MCU_FAM_EFR32MG21 || fam == MCU_FAM_EFR32MG24) {
            if (num >= 16u) { return PEX_EINVAL; }
            return (int)(port * 16u + num);
        }
        if (fam == MCU_FAM_SAMD21) {
            if (port > 1u || num >= 32u) { return PEX_EINVAL; }
            return (int)(port * 32u + num);
        }
    }
    return PEX_EINVAL;
}

/* ---- Register definitions per target family ------------------------------- */

/* RP2040 */
#define RP2040_RESETS_CLR       0x4000F000u
#define RP2040_RESETS_DONE      0x4000C008u
#define RP2040_RESET_IO_PADS    ((1u << 5) | (1u << 8)) /* IO_BANK0 | PADS_BANK0 */
#define RP2040_IO_BANK0_BASE    0x40014000u
#define RP2040_PADS_BANK0_BASE  0x4001C000u

/* RP2350 */
#define RP2350_RESETS_CLR       0x40023000u
#define RP2350_RESETS_DONE      0x40020008u
#define RP2350_RESET_IO_PADS    ((1u << 6) | (1u << 9)) /* IO_BANK0 | PADS_BANK0 */
#define RP2350_IO_BANK0_BASE    0x40028000u
#define RP2350_PADS_BANK0_BASE  0x40038000u
#define RP2350_PAD_ISO          (1u << 8)

/* Shared RP2xxx SIO GPIO registers */
#define RP2_SIO_GPIO_IN         0xD0000004u
#define RP2_SIO_GPIO_HI_IN      0xD0000008u
#define RP2_SIO_GPIO_OUT_SET    0xD0000014u
#define RP2_SIO_GPIO_OUT_CLR    0xD0000018u
#define RP2_SIO_GPIO_OE_SET     0xD0000024u
#define RP2_SIO_GPIO_OE_CLR     0xD0000028u
/* RP2350 SIO offsets differ from RP2040 because of HI_OUT/HI_OE */
#define RP2350_SIO_OUT_SET      0xD0000018u
#define RP2350_SIO_HI_OUT_SET   0xD000001Cu
#define RP2350_SIO_OUT_CLR      0xD0000020u
#define RP2350_SIO_HI_OUT_CLR   0xD0000024u
#define RP2350_SIO_OE_SET       0xD0000038u
#define RP2350_SIO_HI_OE_SET    0xD000003Cu
#define RP2350_SIO_OE_CLR       0xD0000040u
#define RP2350_SIO_HI_OE_CLR    0xD0000044u

#define RP2_PAD_OD              (1u << 7)
#define RP2_PAD_IE              (1u << 6)
#define RP2_PAD_PUE             (1u << 3)
#define RP2_PAD_PDE             (1u << 2)
#define RP2_PAD_DRIVE_4MA       (1u << 4)

/* EFR32 Series 2 (MG21 / MG24) */
#define EFR32_CMU_CLKEN0_SET    0x40009064u
#define EFR32_CMU_CLKEN0_GPIO   (1u << 26)
#define EFR32_GPIO_S_BASE       0x4003C000u
#define EFR32_GPIO_PORT_STRIDE  0x30u
#define EFR32_GPIO_MODEL_OFF    0x04u
#define EFR32_GPIO_MODEH_OFF    0x0Cu
#define EFR32_GPIO_DOUT_OFF     0x10u
#define EFR32_GPIO_DIN_OFF      0x14u
#define EFR32_GPIO_SET_ALIAS    0x1000u
#define EFR32_GPIO_CLR_ALIAS    0x2000u
#define EFR32_MODE_INPUT        1u
#define EFR32_MODE_INPUTPULL    2u
#define EFR32_MODE_PUSHPULL     4u

/* SAMD21 PORT */
#define SAMD21_PORT_BASE        0x41004400u
#define SAMD21_PORT_STRIDE      0x80u
#define SAMD21_PORT_DIRCLR      0x04u
#define SAMD21_PORT_DIRSET      0x08u
#define SAMD21_PORT_OUTCLR      0x14u
#define SAMD21_PORT_OUTSET      0x18u
#define SAMD21_PORT_IN          0x20u
#define SAMD21_PORT_PINCFG      0x40u
#define SAMD21_PINCFG_INEN      0x02u
#define SAMD21_PINCFG_PULLEN    0x04u

static int rp2_prep_pin(const mcu_mem_ops_t *m, mcu_family_t fam, uint32_t pin) {
    int is_2350 = (fam == MCU_FAM_RP2350);
    uint32_t rst_clr = is_2350 ? RP2350_RESETS_CLR : RP2040_RESETS_CLR;
    uint32_t rst_mask = is_2350 ? RP2350_RESET_IO_PADS : RP2040_RESET_IO_PADS;
    int rc = m->wr32(m->ctx, rst_clr, rst_mask);
    if (rc < 0) { return rc; }

    /* Select FUNCSEL = 5 (SIO) in IO_BANK0 GPIO_CTRL */
    uint32_t io_ctrl = (is_2350 ? RP2350_IO_BANK0_BASE : RP2040_IO_BANK0_BASE) + pin * 8u + 4u;
    rc = m->wr32(m->ctx, io_ctrl, 5u);
    if (rc < 0) { return rc; }

    /* Enable input/output and clear RP2350 ISO isolation bit on pad */
    uint32_t pad_addr = (is_2350 ? RP2350_PADS_BANK0_BASE : RP2040_PADS_BANK0_BASE) + 4u + pin * 4u;
    uint32_t pad = 0;
    rc = m->rd32(m->ctx, pad_addr, &pad);
    if (rc < 0) { return rc; }
    pad = (pad | RP2_PAD_IE | RP2_PAD_DRIVE_4MA) & ~(RP2_PAD_OD | (is_2350 ? RP2350_PAD_ISO : 0u));
    return m->wr32(m->ctx, pad_addr, pad);
}

static int efr32_set_mode(const mcu_mem_ops_t *m, uint32_t pin, uint32_t mode) {
    int rc = m->wr32(m->ctx, EFR32_CMU_CLKEN0_SET, EFR32_CMU_CLKEN0_GPIO);
    if (rc < 0) { return rc; }
    uint32_t port = pin / 16u;
    uint32_t bit  = pin % 16u;
    uint32_t base = EFR32_GPIO_S_BASE + port * EFR32_GPIO_PORT_STRIDE;
    uint32_t reg  = base + ((bit < 8u) ? EFR32_GPIO_MODEL_OFF : EFR32_GPIO_MODEH_OFF);
    uint32_t shift = (bit & 7u) * 4u;
    uint32_t v = 0;
    rc = m->rd32(m->ctx, reg, &v);
    if (rc < 0) { return rc; }
    v = (v & ~(0xFu << shift)) | ((mode & 0xFu) << shift);
    return m->wr32(m->ctx, reg, v);
}

static int samd21_set_pincfg(const mcu_mem_ops_t *m, uint32_t pin, uint8_t cfg) {
    uint32_t port = pin / 32u;
    uint32_t bit  = pin % 32u;
    uint32_t addr = SAMD21_PORT_BASE + port * SAMD21_PORT_STRIDE + SAMD21_PORT_PINCFG + (bit & ~3u);
    uint32_t shift = (bit & 3u) * 8u;
    uint32_t w = 0;
    int rc = m->rd32(m->ctx, addr, &w);
    if (rc < 0) { return rc; }
    w = (w & ~(0xFFu << shift)) | ((uint32_t)cfg << shift);
    return m->wr32(m->ctx, addr, w);
}

int mcu_hal_gpio_dir(const mcu_mem_ops_t *m, mcu_family_t fam, uint32_t pin, int out) {
    const mcu_backend_desc_t *d = mcu_backend_by_family(fam);
    if (!m || !m->rd32 || !m->wr32 || !d || pin >= d->gpio_count) { return PEX_EINVAL; }

    switch (fam) {
    case MCU_FAM_RP2040: {
        int rc = rp2_prep_pin(m, fam, pin);
        if (rc < 0) { return rc; }
        return m->wr32(m->ctx, out ? RP2_SIO_GPIO_OE_SET : RP2_SIO_GPIO_OE_CLR, 1u << pin);
    }
    case MCU_FAM_RP2350: {
        int rc = rp2_prep_pin(m, fam, pin);
        if (rc < 0) { return rc; }
        if (pin < 32u) {
            return m->wr32(m->ctx, out ? RP2350_SIO_OE_SET : RP2350_SIO_OE_CLR, 1u << pin);
        }
        return m->wr32(m->ctx, out ? RP2350_SIO_HI_OE_SET : RP2350_SIO_HI_OE_CLR, 1u << (pin - 32u));
    }
    case MCU_FAM_EFR32MG21:
    case MCU_FAM_EFR32MG24:
        return efr32_set_mode(m, pin, out ? EFR32_MODE_PUSHPULL : EFR32_MODE_INPUT);
    case MCU_FAM_SAMD21: {
        uint32_t port = pin / 32u;
        uint32_t bit  = pin % 32u;
        uint32_t base = SAMD21_PORT_BASE + port * SAMD21_PORT_STRIDE;
        int rc = samd21_set_pincfg(m, pin, SAMD21_PINCFG_INEN);
        if (rc < 0) { return rc; }
        return m->wr32(m->ctx, base + (out ? SAMD21_PORT_DIRSET : SAMD21_PORT_DIRCLR), 1u << bit);
    }
    default:
        return PEX_ENOTSUP;
    }
}

int mcu_hal_gpio_pulls(const mcu_mem_ops_t *m, mcu_family_t fam, uint32_t pin, int up, int down) {
    const mcu_backend_desc_t *d = mcu_backend_by_family(fam);
    if (!m || !m->rd32 || !m->wr32 || !d || pin >= d->gpio_count) { return PEX_EINVAL; }

    switch (fam) {
    case MCU_FAM_RP2040:
    case MCU_FAM_RP2350: {
        uint32_t pad_addr = ((fam == MCU_FAM_RP2350) ? RP2350_PADS_BANK0_BASE : RP2040_PADS_BANK0_BASE)
                            + 4u + pin * 4u;
        uint32_t pad = 0;
        int rc = m->rd32(m->ctx, pad_addr, &pad);
        if (rc < 0) { return rc; }
        pad &= ~(RP2_PAD_PUE | RP2_PAD_PDE);
        if (up)   { pad |= RP2_PAD_PUE; }
        if (down) { pad |= RP2_PAD_PDE; }
        return m->wr32(m->ctx, pad_addr, pad);
    }
    case MCU_FAM_EFR32MG21:
    case MCU_FAM_EFR32MG24: {
        int rc = efr32_set_mode(m, pin, (up || down) ? EFR32_MODE_INPUTPULL : EFR32_MODE_INPUT);
        if (rc < 0) { return rc; }
        if (up || down) {
            uint32_t port = pin / 16u;
            uint32_t bit  = pin % 16u;
            uint32_t dout = EFR32_GPIO_S_BASE + port * EFR32_GPIO_PORT_STRIDE + EFR32_GPIO_DOUT_OFF;
            return m->wr32(m->ctx, dout + (up ? EFR32_GPIO_SET_ALIAS : EFR32_GPIO_CLR_ALIAS), 1u << bit);
        }
        return PEX_OK;
    }
    case MCU_FAM_SAMD21: {
        uint8_t cfg = SAMD21_PINCFG_INEN | ((up || down) ? SAMD21_PINCFG_PULLEN : 0u);
        int rc = samd21_set_pincfg(m, pin, cfg);
        if (rc < 0) { return rc; }
        if (up || down) {
            uint32_t port = pin / 32u;
            uint32_t bit  = pin % 32u;
            uint32_t base = SAMD21_PORT_BASE + port * SAMD21_PORT_STRIDE;
            return m->wr32(m->ctx, base + (up ? SAMD21_PORT_OUTSET : SAMD21_PORT_OUTCLR), 1u << bit);
        }
        return PEX_OK;
    }
    default:
        return PEX_ENOTSUP;
    }
}

int mcu_hal_gpio_put(const mcu_mem_ops_t *m, mcu_family_t fam, uint32_t pin, int val) {
    const mcu_backend_desc_t *d = mcu_backend_by_family(fam);
    if (!m || !m->rd32 || !m->wr32 || !d || pin >= d->gpio_count) { return PEX_EINVAL; }

    switch (fam) {
    case MCU_FAM_RP2040:
        return m->wr32(m->ctx, val ? RP2_SIO_GPIO_OUT_SET : RP2_SIO_GPIO_OUT_CLR, 1u << pin);
    case MCU_FAM_RP2350:
        if (pin < 32u) {
            return m->wr32(m->ctx, val ? RP2350_SIO_OUT_SET : RP2350_SIO_OUT_CLR, 1u << pin);
        }
        return m->wr32(m->ctx, val ? RP2350_SIO_HI_OUT_SET : RP2350_SIO_HI_OUT_CLR, 1u << (pin - 32u));
    case MCU_FAM_EFR32MG21:
    case MCU_FAM_EFR32MG24: {
        uint32_t port = pin / 16u;
        uint32_t bit  = pin % 16u;
        uint32_t dout = EFR32_GPIO_S_BASE + port * EFR32_GPIO_PORT_STRIDE + EFR32_GPIO_DOUT_OFF;
        return m->wr32(m->ctx, dout + (val ? EFR32_GPIO_SET_ALIAS : EFR32_GPIO_CLR_ALIAS), 1u << bit);
    }
    case MCU_FAM_SAMD21: {
        uint32_t port = pin / 32u;
        uint32_t bit  = pin % 32u;
        uint32_t base = SAMD21_PORT_BASE + port * SAMD21_PORT_STRIDE;
        return m->wr32(m->ctx, base + (val ? SAMD21_PORT_OUTSET : SAMD21_PORT_OUTCLR), 1u << bit);
    }
    default:
        return PEX_ENOTSUP;
    }
}

int mcu_hal_gpio_get(const mcu_mem_ops_t *m, mcu_family_t fam, uint32_t pin) {
    const mcu_backend_desc_t *d = mcu_backend_by_family(fam);
    if (!m || !m->rd32 || !m->wr32 || !d || pin >= d->gpio_count) { return PEX_EINVAL; }

    uint32_t v = 0;
    int rc = PEX_ENOTSUP;
    switch (fam) {
    case MCU_FAM_RP2040:
        rc = m->rd32(m->ctx, RP2_SIO_GPIO_IN, &v);
        return (rc < 0) ? rc : (int)((v >> pin) & 1u);
    case MCU_FAM_RP2350:
        if (pin < 32u) {
            rc = m->rd32(m->ctx, RP2_SIO_GPIO_IN, &v);
            return (rc < 0) ? rc : (int)((v >> pin) & 1u);
        }
        rc = m->rd32(m->ctx, RP2_SIO_GPIO_HI_IN, &v);
        return (rc < 0) ? rc : (int)((v >> (pin - 32u)) & 1u);
    case MCU_FAM_EFR32MG21:
    case MCU_FAM_EFR32MG24: {
        uint32_t port = pin / 16u;
        uint32_t bit  = pin % 16u;
        uint32_t din  = EFR32_GPIO_S_BASE + port * EFR32_GPIO_PORT_STRIDE + EFR32_GPIO_DIN_OFF;
        rc = m->rd32(m->ctx, din, &v);
        return (rc < 0) ? rc : (int)((v >> bit) & 1u);
    }
    case MCU_FAM_SAMD21: {
        uint32_t port = pin / 32u;
        uint32_t bit  = pin % 32u;
        uint32_t in_r = SAMD21_PORT_BASE + port * SAMD21_PORT_STRIDE + SAMD21_PORT_IN;
        rc = m->rd32(m->ctx, in_r, &v);
        return (rc < 0) ? rc : (int)((v >> bit) & 1u);
    }
    default:
        return PEX_ENOTSUP;
    }
}

/* ---- Standardized Target SPI Master (modes 0..3 over target GPIO HAL) ----- */
int mcu_hal_spi_xfer(const mcu_mem_ops_t *m, mcu_family_t fam,
                     uint8_t sck, uint8_t mosi, uint8_t miso, uint8_t cs,
                     uint8_t mode, const uint8_t *tx, uint8_t *rx, size_t len) {
    const mcu_backend_desc_t *d = mcu_backend_by_family(fam);
    if (!m || !d || sck >= d->gpio_count || mosi >= d->gpio_count || miso >= d->gpio_count) {
        return PEX_EINVAL;
    }
    if (cs != 0xFFu && cs >= d->gpio_count) { return PEX_EINVAL; }

    int cpol = (mode >> 1) & 1;
    int cpha = mode & 1;
    int rc;

    if ((rc = mcu_hal_gpio_dir(m, fam, sck, 1)) < 0) { return rc; }
    if ((rc = mcu_hal_gpio_put(m, fam, sck, cpol)) < 0) { return rc; }
    if ((rc = mcu_hal_gpio_dir(m, fam, mosi, 1)) < 0) { return rc; }
    if ((rc = mcu_hal_gpio_dir(m, fam, miso, 0)) < 0) { return rc; }
    if (cs != 0xFFu) {
        if ((rc = mcu_hal_gpio_dir(m, fam, cs, 1)) < 0) { return rc; }
        if ((rc = mcu_hal_gpio_put(m, fam, cs, 0)) < 0) { return rc; }
    }

    for (size_t i = 0; i < len; i++) {
        uint8_t ob = tx ? tx[i] : 0xFFu;
        uint8_t ib = 0u;
        for (int b = 7; b >= 0; b--) {
            int bit_out = (ob >> b) & 1;
            if (!cpha) {
                if ((rc = mcu_hal_gpio_put(m, fam, mosi, bit_out)) < 0) { goto done; }
                if ((rc = mcu_hal_gpio_put(m, fam, sck, !cpol)) < 0) { goto done; }
                int bit_in = mcu_hal_gpio_get(m, fam, miso);
                if (bit_in < 0) { rc = bit_in; goto done; }
                ib = (uint8_t)((ib << 1) | (bit_in ? 1u : 0u));
                if ((rc = mcu_hal_gpio_put(m, fam, sck, cpol)) < 0) { goto done; }
            } else {
                if ((rc = mcu_hal_gpio_put(m, fam, sck, !cpol)) < 0) { goto done; }
                if ((rc = mcu_hal_gpio_put(m, fam, mosi, bit_out)) < 0) { goto done; }
                if ((rc = mcu_hal_gpio_put(m, fam, sck, cpol)) < 0) { goto done; }
                int bit_in = mcu_hal_gpio_get(m, fam, miso);
                if (bit_in < 0) { rc = bit_in; goto done; }
                ib = (uint8_t)((ib << 1) | (bit_in ? 1u : 0u));
            }
        }
        if (rx) { rx[i] = ib; }
    }
    rc = PEX_OK;
done:
    if (cs != 0xFFu) { (void)mcu_hal_gpio_put(m, fam, cs, 1); }
    return rc;
}

/* ---- Standardized Target I2C Master (open-drain over target GPIO HAL) ----- */
static int i2c_od_set(const mcu_mem_ops_t *m, mcu_family_t fam, uint8_t pin, int high) {
    if (high) {
        int rc = mcu_hal_gpio_dir(m, fam, pin, 0);
        if (rc < 0) { return rc; }
        return mcu_hal_gpio_pulls(m, fam, pin, 1, 0);
    }
    int rc = mcu_hal_gpio_put(m, fam, pin, 0);
    if (rc < 0) { return rc; }
    return mcu_hal_gpio_dir(m, fam, pin, 1);
}

static int i2c_start(const mcu_mem_ops_t *m, mcu_family_t fam, uint8_t sda, uint8_t scl) {
    int rc;
    if ((rc = i2c_od_set(m, fam, sda, 1)) < 0) { return rc; }
    if ((rc = i2c_od_set(m, fam, scl, 1)) < 0) { return rc; }
    if ((rc = i2c_od_set(m, fam, sda, 0)) < 0) { return rc; }
    return i2c_od_set(m, fam, scl, 0);
}

static int i2c_stop(const mcu_mem_ops_t *m, mcu_family_t fam, uint8_t sda, uint8_t scl) {
    int rc;
    if ((rc = i2c_od_set(m, fam, sda, 0)) < 0) { return rc; }
    if ((rc = i2c_od_set(m, fam, scl, 1)) < 0) { return rc; }
    return i2c_od_set(m, fam, sda, 1);
}

/* Returns 1 if ACKed, 0 if NACKed, < 0 on SWD I/O error. */
static int i2c_write_byte(const mcu_mem_ops_t *m, mcu_family_t fam, uint8_t sda, uint8_t scl, uint8_t b) {
    int rc;
    for (int i = 7; i >= 0; i--) {
        if ((rc = i2c_od_set(m, fam, sda, (b >> i) & 1)) < 0) { return rc; }
        if ((rc = i2c_od_set(m, fam, scl, 1)) < 0) { return rc; }
        if ((rc = i2c_od_set(m, fam, scl, 0)) < 0) { return rc; }
    }
    if ((rc = i2c_od_set(m, fam, sda, 1)) < 0) { return rc; }
    if ((rc = i2c_od_set(m, fam, scl, 1)) < 0) { return rc; }
    int ack_bit = mcu_hal_gpio_get(m, fam, sda);
    if ((rc = i2c_od_set(m, fam, scl, 0)) < 0) { return rc; }
    if (ack_bit < 0) { return ack_bit; }
    return ack_bit == 0 ? 1 : 0;
}

static int i2c_read_byte(const mcu_mem_ops_t *m, mcu_family_t fam, uint8_t sda, uint8_t scl,
                         int send_ack, uint8_t *out) {
    int rc;
    uint8_t v = 0;
    if ((rc = i2c_od_set(m, fam, sda, 1)) < 0) { return rc; }
    for (int i = 7; i >= 0; i--) {
        if ((rc = i2c_od_set(m, fam, scl, 1)) < 0) { return rc; }
        int b = mcu_hal_gpio_get(m, fam, sda);
        if (b < 0) { return b; }
        v = (uint8_t)((v << 1) | (b ? 1u : 0u));
        if ((rc = i2c_od_set(m, fam, scl, 0)) < 0) { return rc; }
    }
    if ((rc = i2c_od_set(m, fam, sda, send_ack ? 0 : 1)) < 0) { return rc; }
    if ((rc = i2c_od_set(m, fam, scl, 1)) < 0) { return rc; }
    if ((rc = i2c_od_set(m, fam, scl, 0)) < 0) { return rc; }
    if ((rc = i2c_od_set(m, fam, sda, 1)) < 0) { return rc; }
    if (out) { *out = v; }
    return PEX_OK;
}

int mcu_hal_i2c_scan(const mcu_mem_ops_t *m, mcu_family_t fam,
                     uint8_t sda, uint8_t scl, uint8_t *found, size_t max_found) {
    const mcu_backend_desc_t *d = mcu_backend_by_family(fam);
    if (!m || !d || sda >= d->gpio_count || scl >= d->gpio_count || sda == scl) {
        return PEX_EINVAL;
    }
    size_t n = 0;
    for (uint8_t a = 0x08u; a <= 0x77u; a++) {
        int rc = i2c_start(m, fam, sda, scl);
        if (rc < 0) { return rc; }
        int ack = i2c_write_byte(m, fam, sda, scl, (uint8_t)((a << 1) | 0u));
        (void)i2c_stop(m, fam, sda, scl);
        if (ack < 0) { return ack; }
        if (ack == 1 && found && n < max_found) {
            found[n++] = a;
        }
    }
    return (int)n;
}

int mcu_hal_i2c_xfer(const mcu_mem_ops_t *m, mcu_family_t fam,
                     uint8_t sda, uint8_t scl, uint8_t addr7,
                     const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len) {
    const mcu_backend_desc_t *d = mcu_backend_by_family(fam);
    if (!m || !d || sda >= d->gpio_count || scl >= d->gpio_count || sda == scl ||
        addr7 < 0x08u || addr7 > 0x77u) {
        return PEX_EINVAL;
    }
    int rc = PEX_OK;
    if (tx_len > 0u || rx_len == 0u) {
        if ((rc = i2c_start(m, fam, sda, scl)) < 0) { goto out; }
        int ack = i2c_write_byte(m, fam, sda, scl, (uint8_t)(addr7 << 1));
        if (ack <= 0) { rc = (ack < 0) ? ack : PEX_ENOENT; goto out; }
        for (size_t i = 0; i < tx_len; i++) {
            ack = i2c_write_byte(m, fam, sda, scl, tx[i]);
            if (ack <= 0) { rc = (ack < 0) ? ack : PEX_EIO; goto out; }
        }
    }
    if (rx_len > 0u) {
        if ((rc = i2c_start(m, fam, sda, scl)) < 0) { goto out; }
        int ack = i2c_write_byte(m, fam, sda, scl, (uint8_t)((addr7 << 1) | 1u));
        if (ack <= 0) { rc = (ack < 0) ? ack : PEX_ENOENT; goto out; }
        for (size_t i = 0; i < rx_len; i++) {
            if ((rc = i2c_read_byte(m, fam, sda, scl, (i + 1u) < rx_len, &rx[i])) < 0) { goto out; }
        }
    }
    rc = PEX_OK;
out:
    (void)i2c_stop(m, fam, sda, scl);
    return rc;
}

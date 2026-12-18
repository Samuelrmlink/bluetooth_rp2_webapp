#ifndef SWD_PHY_H
#define SWD_PHY_H

#include <stdint.h>

/* ADIv5 SWD ACK codes (3-bit LSB-first) */
#define SWD_ACK_OK     1u
#define SWD_ACK_WAIT   2u
#define SWD_ACK_FAULT  4u

typedef struct {
    uint8_t swclk_pin;
    uint8_t swdio_pin;
    int16_t swdio_in_pin; /* optional MISO pin for 4-wire SPI resistor-bridged SWDIO (-1 = unused) */
    int16_t nreset_pin;   /* -1 when not wired (2-wire SWD-only reset) */
    uint32_t freq_khz;
} swd_phy_cfg_t;

typedef struct swd_phy_ops {
    const char *name;
    int  (*init)(const swd_phy_cfg_t *cfg);
    void (*deinit)(void);
    int  (*set_freq_khz)(uint32_t khz);
    int  (*line_reset)(void);
    int  (*swd_seq)(uint32_t bits, int nbits);
    int  (*transfer)(uint8_t req, uint32_t *data, uint8_t *ack);
    int  (*write_noack)(uint8_t req, uint32_t data);
    int  (*write_burst)(uint8_t req, const uint32_t *words, uint32_t nwords);
    int  (*set_nreset)(int asserted);
    int  (*cold_plug)(void);
} swd_phy_ops_t;

extern const swd_phy_ops_t swd_phy_gpio;
extern const swd_phy_ops_t swd_phy_pio;
extern const swd_phy_ops_t swd_phy_spi;

/* Build ADIv5 8-bit SWD request header (LSB-first). */
static inline uint8_t swd_make_req(int ap, int rnw, uint8_t addr) {
    uint8_t a2 = (uint8_t)((addr >> 2) & 1u);
    uint8_t a3 = (uint8_t)((addr >> 3) & 1u);
    uint8_t p = (uint8_t)((ap ^ rnw ^ a2 ^ a3) & 1u);
    return (uint8_t)(0x81u | ((ap & 1u) << 1) | ((rnw & 1u) << 2) | (a2 << 3) | (a3 << 4) | (p << 5));
}

static inline uint8_t swd_parity32(uint32_t v) {
    v ^= v >> 16;
    v ^= v >> 8;
    v ^= v >> 4;
    v &= 0x0Fu;
    return (uint8_t)((0x6996u >> v) & 1u);
}

const swd_phy_ops_t *swd_phy_select(const char *name);
int swd_phy_list_drivers(const char **out, int max);

#endif

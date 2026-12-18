#ifndef RL78_PHY_H
#define RL78_PHY_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint8_t  tool0_pin;
    int8_t   reset_pin;     /* < 0 if manual reset */
    uint32_t baud;          /* active baud rate (115200 / 250000 / 500000 / 1000000) */
    uint8_t  reset_od;      /* 1 = open-drain (input+pullup when high), 0 = push-pull */
} rl78_phy_cfg_t;

typedef struct {
    const char *name;
    /* Perform hardware RL78 1-wire TOOL0 entry sequence (RESET low + TOOL0 low,
     * release RESET, wait t_SUINIT, release TOOL0, wait t_HD) and bring up
     * PIO half-duplex 1-wire UART at initial 115200 bps. */
    int  (*enter_mode)(const rl78_phy_cfg_t *cfg);
    /* Reconfigure UART baud rate (115200 / 250000 / 500000 / 1000000). */
    int  (*set_baud)(uint32_t baud);
    /* Release TOOL0 HIGH (idle) and pulse RESET LOW->HIGH to boot user app. */
    int  (*reset_run)(const rl78_phy_cfg_t *cfg);
    /* Release PIO + GPIO resources. */
    void (*deinit)(void);
    /* Transmit n bytes (8N2) over TOOL0, waiting until the last byte clears the wire. */
    int  (*tx)(const uint8_t *buf, size_t len);
    /* Receive up to len bytes with per-byte / total timeout in ms. Returns bytes read or < 0. */
    int  (*rx)(uint8_t *buf, size_t len, uint32_t timeout_ms);
    /* Flush any stale bytes sitting in RX FIFO. */
    void (*rx_flush)(void);
} rl78_phy_ops_t;

extern const rl78_phy_ops_t rl78_phy_pio;
extern const rl78_phy_ops_t rl78_phy_gpio;

/* Exposed for unit-test inspection of PIO instruction words */
extern const uint16_t rl78_pio_prog_words[20];

#endif

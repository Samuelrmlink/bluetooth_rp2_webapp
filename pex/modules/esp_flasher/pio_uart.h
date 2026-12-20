#ifndef ESP_FLASHER_PIO_UART_H
#define ESP_FLASHER_PIO_UART_H

#include <stddef.h>
#include <stdint.h>

/* Default Adafruit Fruit Jam RP2350 <-> ESP32-C6 UART / strap GPIOs */
#define PIO_UART_DEFAULT_TX_PIN     8u
#define PIO_UART_DEFAULT_RX_PIN     9u
#define PIO_UART_DEFAULT_RESET_PIN  22
#define PIO_UART_DEFAULT_BOOT_PIN   23
#define PIO_UART_DEFAULT_BAUD       115200u

typedef struct {
    uint8_t  tx_pin;
    uint8_t  rx_pin;
    int8_t   reset_pin;   /* -1 if not wired */
    int8_t   boot_pin;    /* -1 if not wired */
    uint32_t baud;
} pio_uart_cfg_t;

typedef struct {
    int  (*open)(void *ctx, const pio_uart_cfg_t *cfg);
    void (*close)(void *ctx);
    int  (*set_baud)(void *ctx, uint32_t baud);
    int  (*write)(void *ctx, const uint8_t *buf, size_t len);
    int  (*read)(void *ctx, uint8_t *buf, size_t cap);
    void (*flush_rx)(void *ctx);
    int  (*tx_idle)(void *ctx);
    int  (*set_boot)(void *ctx, int level);
    int  (*set_reset)(void *ctx, int level);
} pio_uart_ops_t;

/* Default RP2040/RP2350 PIO + GPIO implementation (Group 15 + Group 18). */
extern pio_uart_ops_t pio_uart_pio_ops;

/* Exported pre-assembled PIO instruction words and clkdiv math (for tests). */
extern const uint16_t pio_uart_tx_prog[4];
extern const uint16_t pio_uart_rx_prog[8];
uint32_t pio_uart_calc_clkdiv(uint32_t sys_hz, uint32_t baud);

#endif /* ESP_FLASHER_PIO_UART_H */

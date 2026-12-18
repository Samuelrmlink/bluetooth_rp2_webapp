#ifndef MCU_COMMANDER_H
#define MCU_COMMANDER_H

#include <stdint.h>

/*
 * Public inter-module C ABI exported by mcu_commander.m33.pex / .m0p.pex
 * via PEX_EXPORT. Sibling PEX modules or Lua scripts (via pex.open) running
 * on the main BTGW MCU can use this standardized interface to treat any
 * connected target MCU (RP2040, RP2350, EFR32MG21, EFR32MG24, SAMD21) as an
 * extension of the main MCU's GPIO, SPI, I2C, memory, and RTT peripherals.
 */

/* Pack up to four GPIO pin indices into one 32-bit word for mcu_cmd_spi_xfer.
 * Pass 0xFF for cs if chip-select is managed externally. */
#define MCU_SPI_PACK_PINS(sck, mosi, miso, cs) \
    (((uint32_t)(sck) & 0xFFu) | (((uint32_t)(mosi) & 0xFFu) << 8) | \
     (((uint32_t)(miso) & 0xFFu) << 16) | (((uint32_t)(cs) & 0xFFu) << 24))

/* Pack SDA, SCL, 7-bit I2C address, and mode flags into one 32-bit word. */
#define MCU_I2C_PACK(sda, scl, addr7) \
    (((uint32_t)(sda) & 0xFFu) | (((uint32_t)(scl) & 0xFFu) << 8) | \
     (((uint32_t)(addr7) & 0x7Fu) << 16))

int mcu_cmd_select(const char *backend, int auto_start);
int mcu_cmd_mem_read32(uint32_t addr, uint32_t *out);
int mcu_cmd_mem_write32(uint32_t addr, uint32_t val);

int mcu_cmd_gpio_dir(uint32_t pin, int out);
int mcu_cmd_gpio_pulls(uint32_t pin, int up, int down);
int mcu_cmd_gpio_put(uint32_t pin, int val);
int mcu_cmd_gpio_get(uint32_t pin);

int mcu_cmd_spi_xfer(uint32_t pins_packed, const uint8_t *tx, uint8_t *rx, uint32_t len);
int mcu_cmd_i2c_xfer(uint32_t sda_scl_addr, const uint8_t *tx, uint32_t tx_len,
                     uint8_t *rx, uint32_t rx_len);

int mcu_cmd_rtt_write(uint32_t ch, const void *data, uint32_t len);
int mcu_cmd_rtt_read(uint32_t ch, void *out, uint32_t cap);

/* Trigger an autonomous flash from a PSRAM-cached image (psram:/<cache_name>).
 * If backend is NULL/empty, auto-selects from the cached entry's target metadata
 * or the currently active backend. Designed for standalone/GPIO-button triggers. */
int mcu_cmd_flash_cached(const char *cache_name, const char *backend);

#endif

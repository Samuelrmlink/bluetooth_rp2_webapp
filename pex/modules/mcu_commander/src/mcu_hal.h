#ifndef MCU_HAL_H
#define MCU_HAL_H

#include <stddef.h>
#include <stdint.h>

/* Normalized target families managed by mcu_commander. */
typedef enum {
    MCU_FAM_NONE = 0,
    MCU_FAM_RP2040,
    MCU_FAM_RP2350,
    MCU_FAM_EFR32MG21,
    MCU_FAM_EFR32MG24,
    MCU_FAM_SAMD21,
    MCU_FAM_BLE_MCUMGR,
    MCU_FAM_RL78_L13,
} mcu_family_t;

/* Capability bitmask exposed uniformly across all backends. */
#define MCU_CAP_SWD        (1u << 0)
#define MCU_CAP_FLASH_TAR  (1u << 1)
#define MCU_CAP_FLASH_BIN  (1u << 2)
#define MCU_CAP_LFS        (1u << 3)
#define MCU_CAP_RTT        (1u << 4)
#define MCU_CAP_DCI        (1u << 5)
#define MCU_CAP_BLE_OTA    (1u << 6)
#define MCU_CAP_MEM        (1u << 7)
#define MCU_CAP_GPIO       (1u << 8)
#define MCU_CAP_SPI        (1u << 9)
#define MCU_CAP_I2C        (1u << 10)
#define MCU_CAP_RISCV      (1u << 11)
#define MCU_CAP_TOOL0      (1u << 12)

typedef struct {
    mcu_family_t family;
    const char  *family_name;
    const char  *module_name;
    const char  *transport;     /* "swd" or "ble" */
    uint32_t     flash_base;
    uint32_t     flash_size;
    uint32_t     ram_base;
    uint32_t     ram_size;
    uint32_t     gpio_count;
    uint32_t     caps;
} mcu_backend_desc_t;

/* Memory access callbacks provided by the active SWD backend (or host mock). */
typedef struct {
    int  (*rd32)(void *ctx, uint32_t addr, uint32_t *out);
    int  (*wr32)(void *ctx, uint32_t addr, uint32_t val);
    void *ctx;
} mcu_mem_ops_t;

const mcu_backend_desc_t *mcu_backend_table(size_t *count);
const mcu_backend_desc_t *mcu_backend_find(const char *name);
const mcu_backend_desc_t *mcu_backend_by_family(mcu_family_t fam);

/* Parse a pin specification ("17", "GP17", "PA07", "PB01", ...) for `fam`.
 * Returns normalized 0-based pin index or negative PEX_E*. */
int mcu_hal_parse_pin(mcu_family_t fam, const char *spec);

/* Standardized target hardware GPIO register access over SWD mem ops. */
int mcu_hal_gpio_dir(const mcu_mem_ops_t *m, mcu_family_t fam, uint32_t pin, int out);
int mcu_hal_gpio_pulls(const mcu_mem_ops_t *m, mcu_family_t fam, uint32_t pin, int up, int down);
int mcu_hal_gpio_put(const mcu_mem_ops_t *m, mcu_family_t fam, uint32_t pin, int val);
int mcu_hal_gpio_get(const mcu_mem_ops_t *m, mcu_family_t fam, uint32_t pin);

/* Standardized target SPI master transfer (modes 0..3, MSB-first; cs=0xFF omits CS). */
int mcu_hal_spi_xfer(const mcu_mem_ops_t *m, mcu_family_t fam,
                     uint8_t sck, uint8_t mosi, uint8_t miso, uint8_t cs,
                     uint8_t mode, const uint8_t *tx, uint8_t *rx, size_t len);

/* Standardized target I2C master scan and write/read transfer over open-drain GPIO. */
int mcu_hal_i2c_scan(const mcu_mem_ops_t *m, mcu_family_t fam,
                     uint8_t sda, uint8_t scl, uint8_t *found, size_t max_found);
int mcu_hal_i2c_xfer(const mcu_mem_ops_t *m, mcu_family_t fam,
                     uint8_t sda, uint8_t scl, uint8_t addr7,
                     const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len);

#endif

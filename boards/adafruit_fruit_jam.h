#ifndef _BTGW_BOARD_ADAFRUIT_FRUIT_JAM_H
#define _BTGW_BOARD_ADAFRUIT_FRUIT_JAM_H

/*
 * Adafruit Fruit Jam (RP2350B, 16 MB QSPI Flash, 8 MB QSPI PSRAM on CS=GP47).
 *
 * Verified pinout from official Adafruit Fruit Jam pins.c / mpconfigboard.h:
 *   - RP2350B: 48 GPIOs (PICO_RP2350A = 0)
 *   - PSRAM:   XIP_CS1 = GPIO 47 (8 MB APS6404L / ESP-PSRAM64)
 *   - ESP32-C6 SPI1 (dedicated):
 *       SCK=30, MOSI=31, MISO=28, CS=46
 *       BUSY=3 (in, HIGH = C6 slave DMA ready)
 *       IRQ/BOOT=23 (in, HIGH = C6 has queued RX frame; boot strap on reset)
 *       RESET=22 (out, active-low, shared PERIPH_RESET)
 *   - ESP32-C6 UART1 (dedicated, kept free for esp_flasher.pex):
 *       TX=8, RX=9
 *   - MicroSD (dedicated 4-bit SDIO, RP2350B gpio_base=16):
 *       CLK=34, CMD=35, D0..D3=36..39, CD=33
 *   - PIO-USB 2-port CH334F Hub (Dual-Role alongside native USB-C Device rhport 0):
 *       D+=1, D-=2, 5V_EN=11 (active-high)
 *   - 5x NeoPixels: GPIO 32
 *   - I2C0 (STEMMA QT): SDA=20, SCL=21
 */

pico_board_cmake_set_default(PICO_PLATFORM, rp2350-arm-s)

// For board detection
#define ADAFRUIT_FRUIT_JAM

// --- RP2350 VARIANT ---
#define PICO_RP2350A 0

// --- UART (default UART1 -> ESP32-C6 header, kept free for esp_flasher.pex) ---
#ifndef PICO_DEFAULT_UART
#define PICO_DEFAULT_UART 1
#endif
#ifndef PICO_DEFAULT_UART_TX_PIN
#define PICO_DEFAULT_UART_TX_PIN 8
#endif
#ifndef PICO_DEFAULT_UART_RX_PIN
#define PICO_DEFAULT_UART_RX_PIN 9
#endif

// --- I2C (STEMMA QT) ---
#ifndef PICO_DEFAULT_I2C
#define PICO_DEFAULT_I2C 0
#endif
#ifndef PICO_DEFAULT_I2C_SDA_PIN
#define PICO_DEFAULT_I2C_SDA_PIN 20
#endif
#ifndef PICO_DEFAULT_I2C_SCL_PIN
#define PICO_DEFAULT_I2C_SCL_PIN 21
#endif

// --- SPI1 (ESP32-C6 RF co-processor) ---
#ifndef PICO_DEFAULT_SPI
#define PICO_DEFAULT_SPI 1
#endif
#ifndef PICO_DEFAULT_SPI_SCK_PIN
#define PICO_DEFAULT_SPI_SCK_PIN 30
#endif
#ifndef PICO_DEFAULT_SPI_TX_PIN
#define PICO_DEFAULT_SPI_TX_PIN 31
#endif
#ifndef PICO_DEFAULT_SPI_RX_PIN
#define PICO_DEFAULT_SPI_RX_PIN 28
#endif
#ifndef PICO_DEFAULT_SPI_CSN_PIN
#define PICO_DEFAULT_SPI_CSN_PIN 46
#endif

// --- FLASH (16 MB QSPI) ---
#define PICO_BOOT_STAGE2_CHOOSE_W25Q080 1

#ifndef PICO_FLASH_SPI_CLKDIV
#define PICO_FLASH_SPI_CLKDIV 2
#endif

pico_board_cmake_set_default(PICO_FLASH_SIZE_BYTES, (16 * 1024 * 1024))
#ifndef PICO_FLASH_SIZE_BYTES
#define PICO_FLASH_SIZE_BYTES (16 * 1024 * 1024)
#endif

// --- PSRAM (8 MB QSPI on XIP_CS1 = GPIO 47) ---
#ifndef PICO_PSRAM_CS_PIN
#define PICO_PSRAM_CS_PIN 47
#endif

// --- Onboard NeoPixels ---
#ifndef FRUIT_JAM_NEOPIXEL_PIN
#define FRUIT_JAM_NEOPIXEL_PIN 32
#endif
#ifndef FRUIT_JAM_NEOPIXEL_COUNT
#define FRUIT_JAM_NEOPIXEL_COUNT 5
#endif

pico_board_cmake_set_default(PICO_RP2350_A2_SUPPORTED, 1)
#ifndef PICO_RP2350_A2_SUPPORTED
#define PICO_RP2350_A2_SUPPORTED 1
#endif

#endif

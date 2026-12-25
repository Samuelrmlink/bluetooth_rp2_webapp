#ifndef BTGW_ESP_C6_SPI_H
#define BTGW_ESP_C6_SPI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_c6_proto.h"

typedef void     (*esp_c6_ctrl_cb_t)(const char *json, uint16_t len);
typedef void     (*esp_c6_wifi_rx_cb_t)(int itf, const uint8_t *frame, uint16_t len);
typedef uint16_t (*esp_c6_wifi_tx_pop_cb_t)(uint8_t *ch_out, uint8_t *dst, uint16_t cap);
typedef void     (*esp_c6_ble_rx_cb_t)(const uint8_t *hci, uint16_t len);
typedef void     (*esp_c6_ble_tx_done_cb_t)(void);
typedef void     (*esp_c6_link_cb_t)(bool ready);

/* Initialize SPI1 bus + ESP32-C6 handshake GPIOs and perform clean C6 reset. */
bool esp_c6_spi_init(void);

/* Non-blocking main-loop step: drains SPI1 DMA frames when BUSY is HIGH and
 * either TX work is queued, IRQ is HIGH, or MORE was flagged. */
void esp_c6_spi_poll(void);

/* Quiesce SPI1 polling and release RESET/IRQ pins from pins_reserve so
 * esp_flasher.pex can flash the ESP32-C6 over UART1 cleanly (hold=true),
 * then re-claim pins and re-handshake when hold=false. */
bool esp_c6_spi_quiesce(bool hold);
bool esp_c6_spi_quiesce_owned(bool hold, void *owner);
void esp_c6_spi_quiesce_release_owner(void *owner);
bool esp_c6_spi_is_quiesced(void);

/* Handshake & link status. */
bool     esp_c6_spi_ready(void);
uint32_t esp_c6_spi_epoch(void);
uint16_t esp_c6_spi_flags(void);
bool     esp_c6_spi_get_macs(uint8_t sta_mac[6], uint8_t ap_mac[6], uint8_t bt_mac[6]);
void     esp_c6_spi_set_hci_ok(bool ok);
bool     esp_c6_spi_hci_ok(void);
uint32_t esp_c6_spi_uptime_ms(void);
bool     esp_c6_spi_is_healthy(void);
size_t   esp_c6_spi_health_json(char *dst, size_t cap);

/* High-priority TX enqueue for CTRL JSON and BLE HCI H4 packets. */
bool     esp_c6_spi_send_ctrl(const char *json, uint16_t len);
bool     esp_c6_spi_send_ble(const uint8_t *hci, uint16_t len);
bool     esp_c6_spi_ble_can_send(void);

/* Subsystem callback registration. */
void esp_c6_spi_set_ctrl_cb(esp_c6_ctrl_cb_t cb);
void esp_c6_spi_set_wifi_cbs(esp_c6_wifi_rx_cb_t rx_cb, esp_c6_wifi_tx_pop_cb_t tx_pop_cb);
void esp_c6_spi_set_ble_cbs(esp_c6_ble_rx_cb_t rx_cb, esp_c6_ble_tx_done_cb_t tx_done_cb);
void esp_c6_spi_set_link_cb(esp_c6_link_cb_t cb);

#endif /* BTGW_ESP_C6_SPI_H */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize ESP32-C6 BLE 5.3 controller in VHCI controller-only mode
 *        and start the HCI H4 TX drain task.
 */
esp_err_t ble_hci_bridge_init(void);

/**
 * @brief Queue an incoming BLE HCI H4 packet (CMD 0x01 / ACL 0x02) received
 *        from the RP2350B host over SPI for delivery into the BLE controller.
 */
esp_err_t ble_hci_bridge_rx_from_spi(const uint8_t *data, uint16_t len);

/**
 * @brief Disable and re-enable the BLE 5.3 controller and flush pending HCI TX.
 */
esp_err_t ble_hci_bridge_reset(void);

/**
 * @brief Return true if the BLE 5.3 controller is enabled and VHCI is armed.
 */
bool ble_hci_bridge_is_up(void);

/**
 * @brief Read the 6-byte factory Bluetooth MAC address.
 */
void ble_hci_bridge_get_mac(uint8_t mac[6]);

#ifdef __cplusplus
}
#endif

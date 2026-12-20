#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the asynchronous JSON control command worker task.
 */
esp_err_t ctrl_init(void);

/**
 * @brief Enqueue an incoming UTF-8 JSON control frame from SPI for execution.
 *        Non-blocking so the SPI slave DMA task never stalls on Wi-Fi/BLE calls.
 */
esp_err_t ctrl_enqueue(const uint8_t *payload, uint16_t len);

#ifdef __cplusplus
}
#endif

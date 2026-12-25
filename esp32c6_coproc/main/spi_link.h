#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t tx_frames;
    uint32_t rx_frames;
    uint32_t crc_err;
    uint32_t drops;
    uint32_t adv_drops;
    uint32_t bad_magic;
} spi_link_stats_t;

typedef void (*spi_link_rx_cb_t)(uint8_t channel, const uint8_t *payload, uint16_t len);
typedef uint16_t (*spi_link_flags_cb_t)(void);

/**
 * @brief Initialize SPI2 slave DMA link, BUSY/IRQ GPIOs, and TX queues, then
 *        start the full-duplex SPI slave task.
 */
esp_err_t spi_link_init(spi_link_rx_cb_t rx_cb, spi_link_flags_cb_t flags_cb);

/**
 * @brief Queue an outgoing frame to the RP2350B host.
 *        CTRL and BLE_HCI frames use the high-priority queue; Wi-Fi L2 frames
 *        use the bulk queue. Non-blocking: drops and increments drop counter
 *        if the target queue is full. Immediately raises IRQ=1.
 */
esp_err_t spi_link_send(uint8_t channel, const void *payload, uint16_t len);

/**
 * @brief Queue a droppable high-priority frame (e.g. BLE LE Advertising Report)
 *        while strictly preserving headroom in s_tx_hi_q for critical CTRL and
 *        HCI Command Complete/Status/ACL frames.
 */
esp_err_t spi_link_send_droppable(uint8_t channel, const void *payload, uint16_t len);

/**
 * @brief Snapshot current framing and error counters.
 */
void spi_link_get_stats(spi_link_stats_t *out);

#ifdef __cplusplus
}
#endif

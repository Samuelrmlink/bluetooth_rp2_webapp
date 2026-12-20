#ifndef ESP_FLASHER_H
#define ESP_FLASHER_H

#include "pio_uart.h"

/* Optional test hook: inject a mock UART PHY before PEX_INIT / PEX_APP_RUN. */
void esp_flasher_set_uart_override(const pio_uart_ops_t *ops, void *ctx);

#endif /* ESP_FLASHER_H */

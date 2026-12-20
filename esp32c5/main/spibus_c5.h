#ifndef BTGW_SPIBUS_C5_H
#define BTGW_SPIBUS_C5_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "io/spibus.h"

/*
 * Blocking full-duplex SPI transfer on a currently claimed spibus device,
 * using spibus_c5's internal DMA-safe bounce buffers while leaving CS
 * completely untouched (so callers like MAX3421E can frame multi-segment
 * register/FIFO commands across a single CS assertion).
 */
bool spibus_c5_xfer_raw(spidev_t *dev, const uint8_t *tx, uint8_t *rx, size_t len);

#endif

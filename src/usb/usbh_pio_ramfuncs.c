/*
 * RAM-resident overrides for third-party functions reachable from the PIO-USB
 * 1 ms SOF frame ISR during XIP-off flash writes.
 *
 * Ported from km003c_rp2_webapp/src/usb/km_ramfuncs.c:
 *   - __wrap_calc_usb_crc16: bitwise CRC-16 (compiled with -fno-optimize-crc)
 *   - __wrap_tu_fifo_write:  RAM-resident non-overwritable FIFO push
 *   - tuh_event_hook_cb:     RAM-resident strong override of TinyUSB's weak hook
 */
#include "pico.h"
#include "tusb.h"

#include <stdint.h>
#include <string.h>

uint16_t __not_in_flash_func(__wrap_calc_usb_crc16)(const uint8_t *data, uint16_t len) {
    uint16_t crc = 0xffffu;
    for (uint16_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc & 1u) ? (uint16_t)((crc >> 1) ^ 0xA001u) : (uint16_t)(crc >> 1);
        }
    }
    return (uint16_t)(crc ^ 0xffffu);
}

bool __not_in_flash_func(__wrap_tu_fifo_write)(tu_fifo_t *f, const void *data) {
#if OSAL_MUTEX_REQUIRED
    if (f->mutex_wr) {
        osal_mutex_lock(f->mutex_wr, OSAL_TIMEOUT_WAIT_FOREVER);
    }
#endif
    bool ret = false;
    uint16_t const depth = f->depth;
    uint16_t const wr = f->wr_idx;
    uint16_t const rd = f->rd_idx;
    uint16_t const count = (wr >= rd) ? (uint16_t)(wr - rd) : (uint16_t)(2u * depth - (rd - wr));
    if (count < depth || f->overwritable) {
        uint16_t ptr = wr;
        while (ptr >= depth) {
            ptr = (uint16_t)(ptr - depth);
        }
        memcpy(f->buffer + (size_t)ptr * f->item_size, data, f->item_size);
        uint16_t next = (uint16_t)(wr + 1u);
        if (next >= 2u * depth) {
            next = (uint16_t)(next + (UINT16_MAX - (2u * depth - 1u)));
        }
        f->wr_idx = next;
        ret = true;
    }
#if OSAL_MUTEX_REQUIRED
    if (f->mutex_wr) {
        osal_mutex_unlock(f->mutex_wr);
    }
#endif
    return ret;
}

void __not_in_flash_func(tuh_event_hook_cb)(uint8_t rhport, uint32_t eventid, bool in_isr) {
    (void)rhport;
    (void)eventid;
    (void)in_isr;
}

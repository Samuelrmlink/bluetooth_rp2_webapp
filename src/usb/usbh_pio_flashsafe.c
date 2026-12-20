/*
 * Flash-write XIP safety helper for PIO-USB Dual-Role builds.
 *
 * Ported directly from km003c_rp2_webapp/src/usb/km_flashsafe.c:
 * Overrides pico_flash's weak get_flash_safety_helper() so core1 parks in
 * a RAM-resident SIO FIFO ISR with interrupts ENABLED (allowing the
 * PICO_HIGHEST_IRQ_PRIORITY bare hardware alarm SOF ISR to keep preempting
 * every 1 ms while core0 erases/programs flash with XIP disabled).
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "hardware/irq.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "pico/flash.h"
#include "pico/multicore.h"
#include "pico/time.h"

enum {
    PARK_REQ   = 0x504b3031u, /* "PK01": core0 -> core1, park now */
    PARK_ACK   = 0x504b4f4bu, /* "PKOK": core1 -> core0, parked */
    RESUME_REQ = 0x52534d31u, /* "RSM1": core0 -> core1, carry on */
    RESUME_ACK = 0x52534f4bu, /* "RSOK": core1 -> core0, running again */
};

static volatile bool     s_armed;
static volatile bool     s_parked;
static uint32_t          s_irq_state;
static uint64_t          s_enter_us;
static volatile uint32_t s_ops, s_max_us, s_last_us, s_park_timeouts, s_resume_timeouts;

/* always_inline so -Os never outlines this into flash. */
static inline __attribute__((always_inline)) void fifo_push(uint32_t w) {
    while (!multicore_fifo_wready()) {
        tight_loop_contents();
    }
    sio_hw->fifo_wr = w;
    __sev();
}

static void __isr __not_in_flash_func(park_isr)(void) {
    multicore_fifo_clear_irq();
    while (multicore_fifo_rvalid()) {
        uint32_t w = sio_hw->fifo_rd;
        if (w != PARK_REQ) {
            continue;
        }
        s_parked = true;
        fifo_push(PARK_ACK);
        for (;;) {
            if (multicore_fifo_rvalid()) {
                if (sio_hw->fifo_rd == RESUME_REQ) {
                    break;
                }
                continue;
            }
            __wfe();
        }
        s_parked = false;
        fifo_push(RESUME_ACK);
    }
}

static bool wait_fifo_word(uint32_t want, uint32_t timeout_ms) {
    absolute_time_t until = make_timeout_time_ms(timeout_ms);
    for (;;) {
        if (multicore_fifo_rvalid()) {
            if (sio_hw->fifo_rd == want) {
                return true;
            }
            continue;
        }
        if (time_reached(until)) {
            return false;
        }
        __wfe();
    }
}

static bool core_init_deinit(bool init) {
    if (get_core_num() != 1) {
        return true;
    }
    uint irq = SIO_FIFO_IRQ_NUM(1);
    if (!init) {
        irq_set_enabled(irq, false);
        s_armed = false;
        return true;
    }
    multicore_fifo_drain();
    multicore_fifo_clear_irq();
    irq_set_exclusive_handler(irq, park_isr);
    irq_set_enabled(irq, true);
    s_armed = true;
    return true;
}

static int enter_safe_zone(uint32_t timeout_ms) {
    if (get_core_num() != 0) {
        return PICO_ERROR_NOT_PERMITTED;
    }
    /* Before core1 is launched (early boot LittleFS mount), core1 is halted
     * and never executes flash, so core0 only needs to mask its own IRQs. */
    if (!s_armed) {
        s_enter_us = time_us_64();
        s_irq_state = save_and_disable_interrupts();
        return PICO_OK;
    }
    multicore_fifo_drain();
    fifo_push(PARK_REQ);
    if (!wait_fifo_word(PARK_ACK, timeout_ms)) {
        s_park_timeouts++;
        fifo_push(RESUME_REQ);
        return PICO_ERROR_TIMEOUT;
    }
    s_enter_us = time_us_64();
    s_irq_state = save_and_disable_interrupts();
    return PICO_OK;
}

static int exit_safe_zone(uint32_t timeout_ms) {
    restore_interrupts_from_disabled(s_irq_state);
    uint32_t took = (uint32_t)(time_us_64() - s_enter_us);
    s_ops++;
    s_last_us = took;
    if (took > s_max_us) {
        s_max_us = took;
    }
    if (!s_armed) {
        return PICO_OK;
    }
    fifo_push(RESUME_REQ);
    if (!wait_fifo_word(RESUME_ACK, timeout_ms)) {
        s_resume_timeouts++;
        return PICO_ERROR_TIMEOUT;
    }
    return PICO_OK;
}

static flash_safety_helper_t s_helper = {
    .core_init_deinit = core_init_deinit,
    .enter_safe_zone_timeout_ms = enter_safe_zone,
    .exit_safe_zone_timeout_ms = exit_safe_zone,
};

/* Strong override over pico_flash/flash.c's weak default. */
flash_safety_helper_t *get_flash_safety_helper(void) {
    return &s_helper;
}

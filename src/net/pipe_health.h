/*
 * Shared non-blocking liveness & backpressure tracker for non-WebSocket pipes
 * (USB CDC-ACM serial, hardware UART, and BLE NUS).
 *
 * Do NOT rely on USB DTR deassertion, UART hardware flow control, or BLE HCI
 * supervision timeout to detect a dead peer:
 *   1. TX-stall guard: if a pipe's TX buffer stays full / fails to drain for
 *      PIPE_TX_STALL_MS (or hits a BLE TX stall strike), mark the pipe inactive
 *      immediately and shed broadcasts rather than blocking core0 or wedging a
 *      shared FIFO.
 *   2. RX-inactivity guard: if no incoming bytes/frames arrive for
 *      PIPE_RX_IDLE_TIMEOUT_MS (3x the client's 15 s keepalive ping), mark the
 *      pipe inactive so unplugged UART cables, frozen USB terminals with DTR
 *      stuck high, or vanished BLE links stop consuming bandwidth/subscriptions.
 *   3. Instant wake-up: any fresh incoming RX byte/frame immediately marks the
 *      pipe active again and clears stall counters.
 */
#ifndef BTGW_PIPE_HEALTH_H
#define BTGW_PIPE_HEALTH_H

#include <stdbool.h>
#include <stdint.h>

#define PIPE_RX_IDLE_TIMEOUT_MS 45000u  /* 45 s without any incoming traffic -> inactive */
#define PIPE_TX_STALL_MS        3000u   /* 3 s with TX buffer stuck full -> inactive */
#define PIPE_BLE_STALL_STRIKES  1u      /* 1x 4 s BLE TX watchdog stall -> inactive */

typedef struct {
    bool     active;
    uint32_t last_rx_ms;
    uint32_t last_tx_ok_ms;
    uint32_t tx_stall_since_ms;
    uint8_t  tx_stall_strikes;
    uint32_t dropped;
} pipe_health_t;

static inline void pipe_health_reset(pipe_health_t *h) {
    if (!h) { return; }
    h->active = false;
    h->last_rx_ms = 0;
    h->last_tx_ok_ms = 0;
    h->tx_stall_since_ms = 0;
    h->tx_stall_strikes = 0;
    h->dropped = 0;
}

static inline bool pipe_health_is_active(const pipe_health_t *h) {
    return h && h->active;
}

static inline void pipe_health_on_rx(pipe_health_t *h, uint32_t now_ms) {
    if (!h) { return; }
    h->active = true;
    h->last_rx_ms = now_ms;
    h->tx_stall_since_ms = 0;
    h->tx_stall_strikes = 0;
}

static inline void pipe_health_on_tx_ok(pipe_health_t *h, uint32_t now_ms) {
    if (!h) { return; }
    h->last_tx_ok_ms = now_ms;
    h->tx_stall_since_ms = 0;
    h->tx_stall_strikes = 0;
}

/* Returns true if the pipe just transitioned from active -> inactive due to TX stall. */
static inline bool pipe_health_on_tx_blocked(pipe_health_t *h, uint32_t now_ms, uint32_t stall_ms) {
    if (!h) { return false; }
    h->dropped++;
    if (!h->active) { return false; }
    if (h->tx_stall_since_ms == 0u) {
        /* Anchor non-zero so 0 stays the "not stalled" sentinel even at boot ms=0. */
        h->tx_stall_since_ms = now_ms ? now_ms : 1u;
        return false;
    }
    if (stall_ms > 0u && (uint32_t)(now_ms - h->tx_stall_since_ms) >= stall_ms) {
        h->active = false;
        h->tx_stall_since_ms = 0;
        return true;
    }
    return false;
}

/* Strike-based TX stall (e.g. BLE 4 s notify watchdog). Returns true if deactivated. */
static inline bool pipe_health_on_tx_stall_strike(pipe_health_t *h, uint32_t now_ms, uint8_t max_strikes) {
    (void)now_ms;
    if (!h) { return false; }
    h->dropped++;
    if (!h->active) { return false; }
    if (h->tx_stall_strikes < 255u) {
        h->tx_stall_strikes++;
    }
    if (max_strikes == 0u || h->tx_stall_strikes >= max_strikes) {
        h->active = false;
        h->tx_stall_since_ms = 0;
        return true;
    }
    return false;
}

/* Periodic liveness poll. Returns true if the pipe just became inactive due to
 * no incoming traffic for >= rx_idle_timeout_ms (or ongoing TX stall >= tx_stall_ms). */
static inline bool pipe_health_poll(pipe_health_t *h, uint32_t now_ms,
                                    uint32_t rx_idle_timeout_ms, uint32_t tx_stall_ms) {
    if (!h || !h->active) { return false; }
    if (h->tx_stall_since_ms != 0u && tx_stall_ms > 0u &&
        (uint32_t)(now_ms - h->tx_stall_since_ms) >= tx_stall_ms) {
        h->active = false;
        h->tx_stall_since_ms = 0;
        return true;
    }
    if (rx_idle_timeout_ms > 0u && (uint32_t)(now_ms - h->last_rx_ms) >= rx_idle_timeout_ms) {
        h->active = false;
        h->tx_stall_since_ms = 0;
        return true;
    }
    return false;
}

#endif

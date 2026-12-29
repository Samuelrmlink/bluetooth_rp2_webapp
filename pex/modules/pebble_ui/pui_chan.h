#ifndef BTGW_PUI_CHAN_H
#define BTGW_PUI_CHAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * BTGW Pebble UI Protocol (PUI v1) — Reliable Message Channel Codec
 *
 * Matches OrlovSA/PebbleOS wristla/ble-central's native ble_central_channel_open()
 * wire contract:
 *   - 2-byte big-endian payload length (1..PUI_CHAN_MAX_MSG)
 *   - payload bytes split across ATT_MTU - 3 GATT writes / indications
 *   - PUI_TO_GW    (b7600002-5055-4900-8000-00805f9b34fb): Write
 *   - PUI_TO_WATCH (b7600003-5055-4900-8000-00805f9b34fb): Indicate (+ Notify)
 */

#define PUI_SVC_UUID      "b7600001-5055-4900-8000-00805f9b34fb"
#define PUI_TO_GW_UUID    "b7600002-5055-4900-8000-00805f9b34fb"
#define PUI_TO_WATCH_UUID "b7600003-5055-4900-8000-00805f9b34fb"
#define PUI_CAPS_UUID     "b7600004-5055-4900-8000-00805f9b34fb"

#define PUI_CHAN_MAX_MSG   1024u
#define PUI_CHAN_TX_SLOTS  4u
#define PUI_CHAN_DEFAULT_MTU 23u

typedef void (*pui_chan_rx_fn)(const uint8_t *msg, size_t len, void *ctx);
typedef int  (*pui_chan_tx_chunk_fn)(const uint8_t *chunk, size_t len, void *ctx);

typedef struct {
    uint16_t len;
    uint8_t  data[PUI_CHAN_MAX_MSG + 2u]; /* 2B length header + payload */
} pui_tx_slot_t;

typedef struct {
    /* RX reassembly */
    uint8_t  rx_hdr[2];
    uint8_t  rx_hdr_got;
    uint16_t rx_need;
    uint16_t rx_got;
    uint8_t  rx_buf[PUI_CHAN_MAX_MSG + 1u]; /* +1 for NUL convenience */
    uint32_t rx_msgs;
    uint32_t rx_errors;

    /* TX indication queue */
    pui_tx_slot_t tx_q[PUI_CHAN_TX_SLOTS];
    uint8_t       tx_head;
    uint8_t       tx_count;
    uint16_t      tx_off;
    bool          tx_in_flight;
    uint16_t      mtu;
    uint32_t      tx_msgs;
    uint32_t      tx_drops;

    pui_chan_rx_fn       on_rx;
    pui_chan_tx_chunk_fn on_tx_chunk;
    void                *ctx;
} pui_chan_t;

void pui_chan_init(pui_chan_t *c, pui_chan_rx_fn on_rx,
                   pui_chan_tx_chunk_fn on_tx_chunk, void *ctx);
void pui_chan_reset(pui_chan_t *c);
void pui_chan_set_mtu(pui_chan_t *c, uint16_t mtu);

/* Feed an incoming GATT write chunk from PUI_TO_GW. Returns 0 ok, -1 protocol error. */
int  pui_chan_feed_rx(pui_chan_t *c, const uint8_t *chunk, size_t len);

/* Enqueue an outbound message (1..PUI_CHAN_MAX_MSG bytes) and kick TX if idle. */
bool pui_chan_send(pui_chan_t *c, const uint8_t *msg, size_t len);

/* Call on PEX_BT_LOCAL_IND_DONE (status == 0 ok, != 0 error) to send next chunk. */
void pui_chan_on_tx_done(pui_chan_t *c, int status);

/* Retry kicking TX if previous send returned EAGAIN. */
void pui_chan_kick(pui_chan_t *c);

#endif

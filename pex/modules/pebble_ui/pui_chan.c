#include "pui_chan.h"

#if defined(PEX_TARGET_h3) || defined(PEX_TARGET_m33) || defined(PEX_TARGET_c5) || \
    defined(PEX_TARGET_c6) || defined(PEX_TARGET_m0p)
#include "pex.h"
#else
#include <string.h>
#endif

void pui_chan_init(pui_chan_t *c, pui_chan_rx_fn on_rx,
                   pui_chan_tx_chunk_fn on_tx_chunk, void *ctx) {
    if (!c) return;
    memset(c, 0, sizeof *c);
    c->mtu = PUI_CHAN_DEFAULT_MTU;
    c->on_rx = on_rx;
    c->on_tx_chunk = on_tx_chunk;
    c->ctx = ctx;
}

void pui_chan_reset(pui_chan_t *c) {
    if (!c) return;
    c->rx_hdr_got = 0;
    c->rx_need = 0;
    c->rx_got = 0;
    c->tx_head = 0;
    c->tx_count = 0;
    c->tx_off = 0;
    c->tx_in_flight = false;
}

void pui_chan_set_mtu(pui_chan_t *c, uint16_t mtu) {
    if (!c) return;
    if (mtu < 23u) mtu = 23u;
    if (mtu > 247u) mtu = 247u;
    c->mtu = mtu;
}

static size_t chunk_max(const pui_chan_t *c) {
    uint16_t m = (c && c->mtu >= 23u) ? c->mtu : 23u;
    size_t pay = (size_t)(m - 3u);
    if (pay < 20u) pay = 20u;
    if (pay > 244u) pay = 244u;
    return pay;
}

int pui_chan_feed_rx(pui_chan_t *c, const uint8_t *chunk, size_t len) {
    if (!c || !chunk || len == 0u) return 0;
    size_t pos = 0;
    while (pos < len) {
        if (c->rx_need == 0u) {
            /* Reading 2-byte big-endian length header */
            while (c->rx_hdr_got < 2u && pos < len) {
                c->rx_hdr[c->rx_hdr_got++] = chunk[pos++];
            }
            if (c->rx_hdr_got < 2u) break;
            uint16_t mlen = (uint16_t)(((uint16_t)c->rx_hdr[0] << 8) | c->rx_hdr[1]);
            c->rx_hdr_got = 0;
            if (mlen == 0u || mlen > PUI_CHAN_MAX_MSG) {
                c->rx_errors++;
                c->rx_need = 0;
                c->rx_got = 0;
                return -1;
            }
            c->rx_need = mlen;
            c->rx_got = 0;
        }
        size_t rem = (size_t)(c->rx_need - c->rx_got);
        size_t avail = len - pos;
        size_t take = (avail < rem) ? avail : rem;
        memcpy(c->rx_buf + c->rx_got, chunk + pos, take);
        c->rx_got = (uint16_t)(c->rx_got + take);
        pos += take;
        if (c->rx_got == c->rx_need) {
            uint16_t complete_len = c->rx_need;
            c->rx_buf[complete_len] = '\0';
            c->rx_need = 0;
            c->rx_got = 0;
            c->rx_msgs++;
            if (c->on_rx) {
                c->on_rx(c->rx_buf, complete_len, c->ctx);
            }
        }
    }
    return 0;
}

void pui_chan_kick(pui_chan_t *c) {
    if (!c || c->tx_in_flight || c->tx_count == 0u || !c->on_tx_chunk) return;
    pui_tx_slot_t *slot = &c->tx_q[c->tx_head];
    size_t total = (size_t)slot->len + 2u;
    if (c->tx_off >= total) {
        c->tx_head = (uint8_t)((c->tx_head + 1u) % PUI_CHAN_TX_SLOTS);
        c->tx_count--;
        c->tx_off = 0;
        c->tx_msgs++;
        if (c->tx_count == 0u) return;
        slot = &c->tx_q[c->tx_head];
        total = (size_t)slot->len + 2u;
    }
    size_t rem = total - c->tx_off;
    size_t cm = chunk_max(c);
    size_t n = (rem < cm) ? rem : cm;
    int rc = c->on_tx_chunk(slot->data + c->tx_off, n, c->ctx);
    if (rc >= 0) {
        c->tx_in_flight = true;
        c->tx_off = (uint16_t)(c->tx_off + n);
    }
}

bool pui_chan_send(pui_chan_t *c, const uint8_t *msg, size_t len) {
    if (!c || !msg || len == 0u || len > PUI_CHAN_MAX_MSG) return false;
    if (c->tx_count >= PUI_CHAN_TX_SLOTS) {
        c->tx_drops++;
        return false;
    }
    uint8_t idx = (uint8_t)((c->tx_head + c->tx_count) % PUI_CHAN_TX_SLOTS);
    pui_tx_slot_t *slot = &c->tx_q[idx];
    slot->len = (uint16_t)len;
    slot->data[0] = (uint8_t)((len >> 8) & 0xFFu);
    slot->data[1] = (uint8_t)(len & 0xFFu);
    memcpy(slot->data + 2u, msg, len);
    c->tx_count++;
    pui_chan_kick(c);
    return true;
}

void pui_chan_on_tx_done(pui_chan_t *c, int status) {
    if (!c) return;
    c->tx_in_flight = false;
    if (status != 0) {
        /* Drop current failed message and reset offset for next */
        if (c->tx_count > 0u) {
            c->tx_head = (uint8_t)((c->tx_head + 1u) % PUI_CHAN_TX_SLOTS);
            c->tx_count--;
            c->tx_off = 0;
            c->tx_drops++;
        }
    } else if (c->tx_count > 0u) {
        pui_tx_slot_t *slot = &c->tx_q[c->tx_head];
        size_t total = (size_t)slot->len + 2u;
        if (c->tx_off >= total) {
            c->tx_head = (uint8_t)((c->tx_head + 1u) % PUI_CHAN_TX_SLOTS);
            c->tx_count--;
            c->tx_off = 0;
            c->tx_msgs++;
        }
    }
    pui_chan_kick(c);
}

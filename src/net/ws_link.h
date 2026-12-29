#ifndef BTGW_WS_LINK_H
#define BTGW_WS_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A file chunk on the websocket. WS_RX_MAX is 1024 per connection and is
 * eight of those in SRAM, so this stays small: 480 raw bytes is about 640
 * of base64, and the JSON envelope still fits in one inbound frame.
 * WS_LINK_SND_BUF is lwIP TCP_SND_BUF (4 * MSS). The ESP32 httpd does not
 * hand that number back; it uses this constant and treats queued telemetry
 * as an empty send buffer. */
#define WS_FILE_RAW        480u
#define WS_FILE_READ_MAX   4800u
#define WS_LINK_RESERVE_MAX 4096u
#define WS_LINK_SND_BUF    5840u

static inline unsigned ws_link_reserve(unsigned snd_buf) {
    unsigned reserve;
    if (snd_buf == 0) {
        return 0;
    }
    reserve = snd_buf > 1024u ? (snd_buf * 2u) / 3u : snd_buf / 2u;
    if (reserve > WS_LINK_RESERVE_MAX) {
        reserve = WS_LINK_RESERVE_MAX;
    }
    if (reserve >= snd_buf) {
        reserve = snd_buf / 2u;
    }
    return reserve;
}

static inline unsigned ws_link_bulk_headroom(unsigned snd_buf) {
    unsigned reserve = ws_link_reserve(snd_buf);
    return snd_buf > reserve ? (snd_buf - reserve) : 0u;
}

/* A bulk frame (a file chunk, or its ack) may go out only when what remains
 * of the send buffer after that frame is still enough for telemetry. */
static inline bool ws_link_allow_bulk(unsigned snd_buf, unsigned snd_avail, unsigned frame_len) {
    unsigned reserve;
    if (frame_len == 0 || snd_buf == 0) {
        return false;
    }
    reserve = ws_link_reserve(snd_buf);
    if (snd_avail < frame_len) {
        return false;
    }
    return (snd_avail - frame_len) >= reserve;
}

/* Broadcast telemetry admission (e.g. usb_meter.adc / readout / pd):
 * Prevents a single stalled or force-closed WS peer from filling its entire
 * TCP_SND_BUF (~11.7 KB) inside the shared lwIP MEM_SIZE heap (32 KB) and
 * starving healthy peers, WireGuard encryption pbufs, or TCP ACKs.
 *
 * - Multi-client fair-share cap: at most min(4096, snd_buf/2) queued bytes per
 *   client so a dead peer cannot hoard >4 KB of shared heap.
 * - Single-client cap: leave 2048 B of snd_buf for RPC replies/control frames.
 * - Shared MEM_SIZE guard (when mem_avail > 0):
 *     * Hard floor: always keep at least 3072 B free for WG TX / ACKs / RPCs.
 *     * Under pressure (< 8 KB free on 32 KB+ builds, or < 1/4 mem_avail):
 *       shed already-backlogged peers (queued > 0) first so healthy peers
 *       (queued == 0) continue streaming without a single drop. */
#define WS_BCAST_MULTI_MAX_QUEUED 4096u
#define WS_BCAST_MEM_HARD_FLOOR   3072u

static inline bool ws_link_allow_broadcast(unsigned snd_buf, unsigned snd_avail,
                                           unsigned frame_len, unsigned ws_clients,
                                           unsigned mem_avail, unsigned mem_used) {
    unsigned queued;
    unsigned max_queued;
    if (frame_len == 0 || snd_buf == 0 || snd_avail < frame_len) {
        return false;
    }
    queued = snd_buf > snd_avail ? (snd_buf - snd_avail) : 0u;
    if (ws_clients > 1u) {
        max_queued = snd_buf / 2u;
        if (max_queued > WS_BCAST_MULTI_MAX_QUEUED) {
            max_queued = WS_BCAST_MULTI_MAX_QUEUED;
        }
        /* Always allow at least one frame on a completely clear peer */
        if (queued == 0u && frame_len <= snd_avail) {
            max_queued = frame_len > max_queued ? frame_len : max_queued;
        }
    } else {
        max_queued = snd_buf > 2048u ? (snd_buf - 2048u) : snd_buf;
    }
    if (queued + frame_len > max_queued) {
        return false;
    }
    if (mem_avail > 0u) {
        unsigned mem_free = mem_avail > mem_used ? (mem_avail - mem_used) : 0u;
        unsigned reserve = mem_avail > 20480u ? 8192u : (mem_avail / 4u);
        if (mem_free < WS_BCAST_MEM_HARD_FLOOR + frame_len) {
            return false;
        }
        if (queued > 0u && mem_free < reserve + frame_len) {
            return false;
        }
    }
    return true;
}

/* Standard base64, no newlines. encode returns the character count (not
 * including the NUL) or 0 if `out` cannot hold it. decode returns the byte
 * count, or -1 if the input is not valid base64 or does not fit. */
size_t ws_b64_encode(const uint8_t *in, size_t n, char *out, size_t cap);
int ws_b64_decode(const char *in, size_t n, uint8_t *out, size_t cap);

#endif

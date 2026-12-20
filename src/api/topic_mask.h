#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Shared 12-bit event topic subscription mask for RP2350 and ESP32-C5/C6.
 *
 * Every server-pushed WebSocket / BLE-WS / Serial-WS / peer_fwd event topic
 * maps to exactly one bit in a uint16_t mask. Clients adjust their mask via
 * `sys.sub` / `sys.unsub` (using either topic domain names or a numeric bitmask),
 * and `peer_fwd` aggregates client masks upstream per peer slot.
 */

enum {
    TOPIC_IDX_SYS      = 0,  /* sys.*, dev.*, bt.*, classic.*, ota.*, launch.*, crashlog.* */
    TOPIC_IDX_TEL      = 1,  /* tel.* (1 Hz telemetry, off by default) */
    TOPIC_IDX_SCAN     = 2,  /* scan.* */
    TOPIC_IDX_GATT     = 3,  /* char.*, gatt.*, svc.*, desc.*, notify.* */
    TOPIC_IDX_SECURITY = 4,  /* bond.*, sec.*, pair.* */
    TOPIC_IDX_PROFILE  = 5,  /* profile.* (anker, pinecil, ws2812, ...) */
    TOPIC_IDX_FS       = 6,  /* fs.*, sd.* */
    TOPIC_IDX_PEX      = 7,  /* pex.*, ui.*, and custom PEX topics */
    TOPIC_IDX_MDNS     = 8,  /* mdns.*, peer.* */
    TOPIC_IDX_NET      = 9,  /* wifi.*, eth.*, wg.*, uplink.*, net.*, nap.* */
    TOPIC_IDX_LOG      = 10, /* log, log.*, console.* */
    TOPIC_IDX_SCRIPT   = 11, /* script.*, lua.* */
    TOPIC_COUNT        = 12,
};

#define TOPIC_BIT_SYS      (1u << TOPIC_IDX_SYS)
#define TOPIC_BIT_TEL      (1u << TOPIC_IDX_TEL)
#define TOPIC_BIT_SCAN     (1u << TOPIC_IDX_SCAN)
#define TOPIC_BIT_GATT     (1u << TOPIC_IDX_GATT)
#define TOPIC_BIT_SECURITY (1u << TOPIC_IDX_SECURITY)
#define TOPIC_BIT_PROFILE  (1u << TOPIC_IDX_PROFILE)
#define TOPIC_BIT_FS       (1u << TOPIC_IDX_FS)
#define TOPIC_BIT_PEX      (1u << TOPIC_IDX_PEX)
#define TOPIC_BIT_MDNS     (1u << TOPIC_IDX_MDNS)
#define TOPIC_BIT_NET      (1u << TOPIC_IDX_NET)
#define TOPIC_BIT_LOG      (1u << TOPIC_IDX_LOG)
#define TOPIC_BIT_SCRIPT   (1u << TOPIC_IDX_SCRIPT)

#define TOPIC_MASK_ALL          ((uint16_t)((1u << TOPIC_COUNT) - 1u))
/* Default for direct WS, BLE-WS, and Serial-WS: everything except 1 Hz tel.* */
#define TOPIC_MASK_DEFAULT_WS   ((uint16_t)(TOPIC_MASK_ALL & ~TOPIC_BIT_TEL))
#define TOPIC_MASK_DEFAULT_SLOW ((uint16_t)(TOPIC_MASK_ALL & ~TOPIC_BIT_TEL))
/* Default upstream mask for peer_fwd slots before explicit client sys.sub */
#define TOPIC_MASK_DEFAULT_PEER \
    ((uint16_t)(TOPIC_BIT_SYS | TOPIC_BIT_PROFILE | TOPIC_BIT_FS | TOPIC_BIT_PEX | TOPIC_BIT_SCRIPT))

/* Map an event topic string (e.g. "profile.anker.telemetry" or "scan.device")
 * to its single topic bit. Never returns 0 (unknown/custom topics map to PEX). */
uint16_t topic_mask_bit(const char *topic);

/* Map an event topic string given explicit length (for zero-copy JSON frame sniffing). */
uint16_t topic_mask_bit_n(const char *topic, size_t len);

/* Map a single domain name (e.g. "profile", "scan", "all") or prefix ("profile.anker")
 * to its mask bits. Returns 0 if unrecognized. */
uint16_t topic_mask_name(const char *name, size_t len);

/* Return canonical domain name for bit index 0..TOPIC_COUNT-1, or NULL. */
const char *topic_mask_idx_name(unsigned idx);

/* Extract `"evt":"<topic>"` from a raw JSON event frame and return its topic bit,
 * or 0 if no `"evt"` string field is found. */
uint16_t topic_mask_from_json(const char *json, size_t len);

/* Parse a JSON array of topic strings (e.g. `["sys","profile","pex"]`) or a
 * comma-separated list into a bitmask. Unknown names are ignored. */
uint16_t topic_mask_parse_array(const char *json_arr, size_t len);

/* Format a bitmask as a JSON string array `["sys","profile",...]`.
 * Returns number of bytes written (excluding NUL), truncated cleanly if buf is small. */
size_t topic_mask_format_json(uint16_t mask, char *buf, size_t cap);

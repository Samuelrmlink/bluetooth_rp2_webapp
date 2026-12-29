#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Shared 14-bit core event domain mask for RP2350 and ESP32-C5/C6.
 *
 * Pipe Protocol v2:
 *   - All pipes open at 0x0000 (default-deny) for unsolicited Class 3 events.
 *   - `classic.*` has its own bit (split out of `sys`).
 *   - `pex_meta` (alias `pex`) covers ONLY host lifecycle events (`pex.*`, `ui.*`);
 *     PEX module data streams are firewalled per module/event in pipe_sub.h.
 *   - `gatt_raw` is an opt-in debug bit for BLE notifies on PEX-owned links.
 */

enum {
    TOPIC_IDX_SYS      = 0,  /* sys.*, dev.*, bt.*, ota.*, launch.*, crashlog.* */
    TOPIC_IDX_TEL      = 1,  /* tel.* (1 Hz board telemetry) */
    TOPIC_IDX_SCAN     = 2,  /* scan.* */
    TOPIC_IDX_GATT     = 3,  /* char.*, gatt.*, svc.*, desc.*, notify.* */
    TOPIC_IDX_SECURITY = 4,  /* bond.*, sec.*, security.*, pair.* */
    TOPIC_IDX_PROFILE  = 5,  /* profile.* (Lua bus.emit) */
    TOPIC_IDX_FS       = 6,  /* fs.*, sd.* */
    TOPIC_IDX_PEX      = 7,  /* pex_meta: pex.*, ui.* ONLY */
    TOPIC_IDX_MDNS     = 8,  /* mdns.*, peer.* */
    TOPIC_IDX_NET      = 9,  /* wifi.*, eth.*, wg.*, uplink.*, net.*, nap.* */
    TOPIC_IDX_LOG      = 10, /* log, log.*, console.* */
    TOPIC_IDX_SCRIPT   = 11, /* script.*, lua.* */
    TOPIC_IDX_CLASSIC  = 12, /* classic.* (SPP data/state/inquiry) */
    TOPIC_IDX_GATT_RAW = 13, /* opt-in raw BLE notify sniffing on PEX links */
    TOPIC_COUNT        = 14,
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
#define TOPIC_BIT_CLASSIC  (1u << TOPIC_IDX_CLASSIC)
#define TOPIC_BIT_GATT_RAW (1u << TOPIC_IDX_GATT_RAW)

#define TOPIC_MASK_ALL          ((uint16_t)((1u << TOPIC_COUNT) - 1u))
/* Default-deny (0x0000) across ALL pipes under Pipe Protocol v2. */
#define TOPIC_MASK_DEFAULT_WS   ((uint16_t)0u)
#define TOPIC_MASK_DEFAULT_SLOW ((uint16_t)0u)
#define TOPIC_MASK_DEFAULT_PEER ((uint16_t)0u)
/* Explicit opt-in legacy preset (/ws?sub=legacy) for unmodified debug scripts. */
#define TOPIC_MASK_LEGACY_WS \
    ((uint16_t)(TOPIC_MASK_ALL & ~(TOPIC_BIT_TEL | TOPIC_BIT_GATT_RAW)))

/* Map a core event topic string to its single core domain bit.
 * Returns 0 for unrecognized / custom PEX module topics (must use pipe_sub). */
uint16_t topic_mask_bit(const char *topic);

/* Map an event topic string given explicit length (for zero-copy JSON sniffing). */
uint16_t topic_mask_bit_n(const char *topic, size_t len);

/* Map a single domain name (e.g. "pex_meta", "pex", "classic", "all") or prefix
 * to its mask bits. Returns 0 if unrecognized. */
uint16_t topic_mask_name(const char *name, size_t len);

/* Return canonical domain name for bit index 0..TOPIC_COUNT-1, or NULL. */
const char *topic_mask_idx_name(unsigned idx);

/* True when bit index represents a med/high/burst rate-throttlable core domain. */
bool topic_mask_idx_is_high_rate(unsigned idx);

/* Extract `"evt":"<topic>"` from a raw JSON event frame and return its core bit,
 * or 0 if no `"evt"` string field is found or the topic is a PEX module event. */
uint16_t topic_mask_from_json(const char *json, size_t len);

/* Parse a JSON array of topic strings (e.g. `["sys","pex_meta"]`) into a bitmask. */
uint16_t topic_mask_parse_array(const char *json_arr, size_t len);

/* Format a bitmask as a JSON string array `["sys","pex_meta",...]`. */
size_t topic_mask_format_json(uint16_t mask, char *buf, size_t cap);

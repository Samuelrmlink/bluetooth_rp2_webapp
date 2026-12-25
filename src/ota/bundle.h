/*
 * Streaming zero-heap Multi-Image OTA Bundle decoder (BTGB v1).
 *
 * Bundles multiple signed firmware/file images (e.g. RP2350 host firmware +
 * ESP32-C6 RF co-processor firmware + optional LittleFS files) into a single
 * MCUmgr-deployable image (typically wrapped in a standard MCUboot v1 outer
 * envelope so unmodified nRF Connect / Device Manager / smpmgr / ota_delta.py
 * can upload, test, reset, and confirm it in one step).
 *
 * Wire format (little-endian):
 *   Fixed header (128 bytes):
 *     [0..4]    "BTGB"
 *     [4]       version = 1
 *     [5]       flags: bit 0 = BTGB_F_SIGNED (ECDSA P-256 over manifest_sha256)
 *     [6]       entry_count (1..BTGB_MAX_ENTRIES)
 *     [7]       reserved = 0
 *     [8..12]   manifest_size (uint32, must equal 128 + entry_count * 96)
 *     [12..16]  bundle_flags (uint32, reserved = 0)
 *     [16..32]  board[16] (optional NUL-padded board filter, "" = any)
 *     [32..64]  reserved[32] (zeros)
 *     [64..128] sig[64] (ECDSA P-256 r||s over SHA-256(hdr[0..64] || entries))
 *
 *   Entry table (entry_count * 96 bytes):
 *     [0]       kind (BTGB_KIND_*)
 *     [1]       flags (BTGB_EF_*)
 *     [2..4]    reserved = 0
 *     [4..8]    payload_len (uint32)
 *     [8..12]   uncomp_len  (uint32, 0 if uncompressed / unknown)
 *     [12..16]  target_off  (uint32, flash offset for COPROC_FW)
 *     [16..48]  payload_sha256[32] (SHA-256 of raw payload bytes in stream)
 *     [48..96]  path[48] (NUL-terminated target path; default if empty)
 *
 *   Payload stream:
 *     entry[0].payload_len bytes || entry[1].payload_len bytes || ...
 */
#ifndef OTA_BUNDLE_H
#define OTA_BUNDLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "crypto/sha256.h"

#define BTGB_MAGIC_0 'B'
#define BTGB_MAGIC_1 'T'
#define BTGB_MAGIC_2 'G'
#define BTGB_MAGIC_3 'B'

#define BTGB_VERSION          1u
#define BTGB_HDR_SIZE         128u
#define BTGB_HDR_SIGNED_LEN   64u
#define BTGB_ENTRY_SIZE       96u
#define BTGB_MAX_ENTRIES      8u
#define BTGB_BOARD_MAX        16u
#define BTGB_PATH_MAX         48u
#define BTGB_MAX_UPLOAD_LEN   (4u * 1024u * 1024u)

/* Bundle header flags */
#define BTGB_F_SIGNED         0x01u

/* Entry kinds */
#define BTGB_KIND_HOST_FW     1u  /* Main MCU A/B slot: full btgw.bin||sig or BTGD delta */
#define BTGB_KIND_COPROC_FW   2u  /* RF co-processor firmware (e.g. ESP32-C6 via esp_flasher) */
#define BTGB_KIND_LFS_FILE    3u  /* LittleFS file (staged to <path>.tmp, renamed on commit) */

/* Entry flags */
#define BTGB_EF_DELTA         0x01u
#define BTGB_EF_ZLIB          0x02u
#define BTGB_EF_OPTIONAL      0x04u

enum {
    BTGB_OK          = 0,
    BTGB_ERR_MAGIC   = -1,
    BTGB_ERR_VERSION = -2,
    BTGB_ERR_HEADER  = -3,
    BTGB_ERR_SIG     = -4,
    BTGB_ERR_HASH    = -5,
    BTGB_ERR_SIZE    = -6,
    BTGB_ERR_IO      = -7,
    BTGB_ERR_BOARD   = -8,
    BTGB_ERR_UNSUP   = -9,
};

typedef struct {
    uint8_t  kind;
    uint8_t  flags;
    uint32_t payload_len;
    uint32_t uncomp_len;
    uint32_t target_off;
    uint8_t  payload_sha256[32];
    char     path[BTGB_PATH_MAX];
} btgb_entry_t;

typedef struct {
    uint8_t  version;
    uint8_t  flags;
    uint8_t  entry_count;
    uint32_t manifest_size;
    uint32_t bundle_flags;
    char     board[BTGB_BOARD_MAX + 1];
    uint8_t  sig[64];
    btgb_entry_t entries[BTGB_MAX_ENTRIES];
} btgb_manifest_t;

/* Callbacks driven as the bundle streams in:
 *  - on_manifest: called once after full manifest (hdr + all entries) arrives,
 *                 BEFORE any payload bytes are processed. Host verifies
 *                 manifest_sha256 against manifest->sig and board compatibility.
 *  - on_entry_start: called at the start of each entry's payload. Return BTGB_OK
 *                    to accept, 1 to skip (valid when BTGB_EF_OPTIONAL), or <0 error.
 *  - on_entry_data:  called with payload chunks for non-skipped entries.
 *  - on_entry_end:   called after entry's exact payload_len bytes passed SHA-256. */
typedef int (*btgb_manifest_cb)(void *ctx, const btgb_manifest_t *m, const uint8_t manifest_sha256[32]);
typedef int (*btgb_entry_start_cb)(void *ctx, uint8_t idx, const btgb_entry_t *e);
typedef int (*btgb_entry_data_cb)(void *ctx, uint8_t idx, const btgb_entry_t *e, const uint8_t *data, size_t len);
typedef int (*btgb_entry_end_cb)(void *ctx, uint8_t idx, const btgb_entry_t *e);

typedef struct {
    uint8_t state;
    uint8_t cur_entry;
    uint8_t parse_entry;
    bool    cur_skip;
    uint32_t cur_pos;
    uint32_t total_expected;
    uint32_t total_fed;

    uint8_t scratch[BTGB_HDR_SIZE];
    size_t  scratch_fill;

    sha256_ctx_t manifest_sha;
    sha256_ctx_t entry_sha;
    btgb_manifest_t manifest;

    btgb_manifest_cb    on_manifest;
    btgb_entry_start_cb on_entry_start;
    btgb_entry_data_cb  on_entry_data;
    btgb_entry_end_cb   on_entry_end;
    void *ctx;
} btgb_dec_t;

static inline bool btgb_is_magic(const uint8_t b[4]) {
    return b[0] == BTGB_MAGIC_0 && b[1] == BTGB_MAGIC_1 &&
           b[2] == BTGB_MAGIC_2 && b[3] == BTGB_MAGIC_3;
}

void btgb_init(btgb_dec_t *d,
               btgb_manifest_cb on_manifest,
               btgb_entry_start_cb on_entry_start,
               btgb_entry_data_cb on_entry_data,
               btgb_entry_end_cb on_entry_end,
               void *ctx);

/* Feed arbitrary-sized chunk of the BTGB stream. Returns BTGB_OK or negative BTGB_ERR_*. */
int btgb_feed(btgb_dec_t *d, const uint8_t *data, size_t n);

/* Call once all BTGB bytes have been fed. Confirms every entry completed cleanly. */
int btgb_finish(btgb_dec_t *d);

#endif

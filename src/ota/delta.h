/*
 * Streaming zero-RAM sparse-extent delta decoder (BTGD v1) and MCUboot v1
 * outer envelope parser.
 *
 * Shared between RP2350 firmware OTA, ESP32-C5/C6 firmware OTA, and LittleFS
 * delta file / PEX module patching. Uses no heap allocation and handles
 * arbitrary incoming chunk boundaries (down to 1 byte at a time).
 *
 * Wire format (little-endian):
 *   Base header (80 bytes):
 *     [0..4]   "BTGD"
 *     [4]      version = 1
 *     [5]      flags: bit 0 = BTGD_F_HAS_SIG (firmware, adds 96-byte trailer)
 *                     bit 1 = BTGD_F_BASE_BODY (RP2350: base excludes sector 0)
 *     [6..8]   reserved = 0
 *     [8..12]  base_len (uint32)
 *     [12..44] base_sha256[32]
 *     [44..48] new_len (uint32)
 *     [48..80] new_sha256[32]
 *   Optional firmware trailer (96 bytes when BTGD_F_HAS_SIG is set):
 *     [80..112]  new_file_sha256[32]  (canonical SHA-256(image || sig))
 *     [112..176] sig[64]              (ECDSA P-256 r||s over new_sha256)
 *   Followed by opcodes (LEB128 varints) until out_pos == new_len:
 *     0x01 LITERAL: varint(len) + len raw bytes
 *     0x02 COPY:    varint(src_off) + varint(len)
 *     0x03 PATCH:   varint(src_off) + varint(len) + varint(rle_len) + RLE-0 bytes
 *                   where 0x00 + varint(zcount) copies zcount unchanged base bytes,
 *                   and non-zero d emits (base_byte + d) & 0xff.
 */
#ifndef OTA_DELTA_H
#define OTA_DELTA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "crypto/sha256.h"

#define BTGD_MAGIC_0 'B'
#define BTGD_MAGIC_1 'T'
#define BTGD_MAGIC_2 'G'
#define BTGD_MAGIC_3 'D'

#define BTGD_VERSION       1u
#define BTGD_HDR_BASE_LEN  80u
#define BTGD_HDR_SIG_LEN   176u

#define BTGD_F_HAS_SIG     0x01u
#define BTGD_F_BASE_BODY   0x02u

#define BTGD_OP_LITERAL    0x01u
#define BTGD_OP_COPY       0x02u
#define BTGD_OP_PATCH      0x03u

#define BTGD_BODY_SKIP     4096u

/* Standard MCUboot v1 image header & TLV trailer constants. */
#define MCUBOOT_MAGIC          0x96f3b83du
#define MCUBOOT_HDR_SIZE       32u
#define MCUBOOT_TLV_INFO_MAGIC 0x6907u
#define MCUBOOT_TLV_PROT_MAGIC 0x6908u
#define MCUBOOT_TLV_SHA256     0x0010u

enum {
    DELTA_OK          = 0,
    DELTA_ERR_MAGIC   = -1,
    DELTA_ERR_VERSION = -2,
    DELTA_ERR_BASE    = -3,
    DELTA_ERR_BOUNDS  = -4,
    DELTA_ERR_CORRUPT = -5,
    DELTA_ERR_IO      = -6,
    DELTA_ERR_HASH    = -7,
    DELTA_ERR_SIZE    = -8,
};

typedef struct {
    uint8_t  version;
    uint8_t  flags;
    uint32_t base_len;
    uint8_t  base_sha256[32];
    uint32_t new_len;
    uint8_t  new_sha256[32];
    uint8_t  new_file_sha256[32];
    uint8_t  sig[64];
} btgd_hdr_t;

/* Callbacks provided by the host (OTA slot or LittleFS). Return 0 on success,
 * negative on error. on_header is called once right after the BTGD header is
 * fully received and parsed, BEFORE any read_base/write_out calls, so the
 * caller can verify base_sha256, check max size, and open/erase the target. */
typedef int (*delta_hdr_cb)(void *ctx, const btgd_hdr_t *hdr);
typedef int (*delta_read_base_cb)(void *ctx, uint32_t off, uint8_t *dst, size_t n);
typedef int (*delta_write_out_cb)(void *ctx, const uint8_t *src, size_t n);

typedef struct {
    bool hdr_ready;
    size_t hdr_fill;
    size_t hdr_need;

    uint8_t state;
    uint32_t var_val;
    uint8_t var_shift;
    uint8_t var_next;

    uint32_t op_src;
    uint32_t op_rem;     /* remaining output bytes for current op */
    uint32_t rle_rem;    /* remaining compressed bytes for PATCH */

    uint32_t out_pos;
    sha256_ctx_t out_sha;

    /* hdr_buf is only used while receiving the header; afterwards hdr + out_buf
     * occupy the same storage (saves 176 B BSS per decoder instance). */
    union {
        uint8_t hdr_buf[BTGD_HDR_SIG_LEN];
        struct {
            btgd_hdr_t hdr;
            uint8_t out_buf[128];
            size_t out_buf_fill;
        };
    };

    delta_hdr_cb on_hdr;
    delta_read_base_cb read_base;
    delta_write_out_cb write_out;
    void *ctx;
} delta_dec_t;

typedef struct {
    uint32_t load_addr;
    uint16_t hdr_size;
    uint16_t protect_tlv_size;
    uint32_t img_size;
    uint32_t flags;
    uint8_t  ver_major;
    uint8_t  ver_minor;
    uint16_t ver_rev;
    uint32_t ver_build;
} mcuboot_hdr_t;

static inline bool btgd_is_magic(const uint8_t b[4]) {
    return b[0] == BTGD_MAGIC_0 && b[1] == BTGD_MAGIC_1 &&
           b[2] == BTGD_MAGIC_2 && b[3] == BTGD_MAGIC_3;
}

void delta_init(delta_dec_t *d, delta_hdr_cb on_hdr,
                delta_read_base_cb read_base, delta_write_out_cb write_out, void *ctx);

/* Feed arbitrary-sized chunk of the BTGD stream. Returns DELTA_OK or negative DELTA_ERR_*. */
int delta_feed(delta_dec_t *d, const uint8_t *data, size_t n);

/* Call once all BTGD stream bytes have been fed. Verifies exact length and SHA-256. */
int delta_finish(delta_dec_t *d);

/* Parse a 32-byte MCUboot v1 image header. Returns false if magic/fields invalid. */
bool mcuboot_parse_hdr(const uint8_t hdr[MCUBOOT_HDR_SIZE], mcuboot_hdr_t *out);

/* Locate IMAGE_TLV_SHA256 (0x0010, len 32) inside a TLV area (starting with 0x6907). */
bool mcuboot_find_sha256_tlv(const uint8_t *tlv, size_t tlv_len, uint8_t sha_out[32]);

#endif

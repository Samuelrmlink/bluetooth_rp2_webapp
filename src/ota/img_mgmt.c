/*
 * MCUmgr image group (1): list, upload, test/confirm, erase, delta base info.
 *
 * Accepts five upload formats seamlessly at offset 0:
 *   1. Legacy raw signed image:          btgw.bin || sig(64)
 *   2. Raw BTGD sparse-extent delta:     BTGD header (BTGD_F_BASE_BODY) + opcodes
 *   3. MCUboot-wrapped full image:       MCUboot hdr(32) || btgw.bin || sig(64) || TLV(SHA256)
 *   4. MCUboot-wrapped BTGD delta:       MCUboot hdr(32) || BTGD delta || TLV(SHA256)
 *   5. Multi-image BTGB bundle (raw or MCUboot-wrapped):
 *      MCUboot hdr(32) || BTGB(signed manifest + host_fw [full/delta] + coproc_fw + lfs_files) || TLV(SHA256)
 *
 * Formats 3, 4 & 5 allow unmodified nRF Connect / Device Manager / smpmgr apps
 * to upload, test, reset, and confirm single or bundled (RP2350 + ESP32-C6)
 * firmware updates in one step.
 * Sector 0 (picobin block) is always held in RAM and programmed LAST after
 * ECDSA P-256 signature verification succeeds, and bundle staged files are
 * renamed atomically only after the whole bundle & TLV verify.
 */
#include "autoconf.h"
#include "ota/smp.h"
#include "ota/delta.h"
#include "ota/bundle.h"
#include "ota/ota_pkg_pico.h"
#include "ota/ota_slot.h"
#include "ota/ota_stream.h"
#include "ota/ota_pubkey.h"
#include "crypto/sha256.h"
#include "uECC.h"

void ota_seq_on_confirmed(void) __attribute__((weak));

/* The ROM clears the try-before-you-buy flag in the picobin block in the
 * FIRST sector when an image is bought, so those bytes are not stable after
 * a boot. Integrity re-checks and deltas hash/copy the image EXCLUDING this sector. */
#define IMG_SECTOR0 4096u

#include <stdio.h>
#include <string.h>
#include "hardware/watchdog.h"
#include "pico/time.h"
#include "fs/fs.h"

extern void btgw_boot_service(void);

/* Group-specific codes (zephyr img_mgmt.h), the ones we raise. */
enum {
    IMG_ERR_FLASH_CONFIG_QUERY_FAIL = 2, IMG_ERR_NO_IMAGE = 3, IMG_ERR_NO_TLVS = 4,
    IMG_ERR_INVALID_TLV = 5, IMG_ERR_TLV_MULTIPLE_HASHES_FOUND = 6, IMG_ERR_TLV_INVALID_SIZE = 7,
    IMG_ERR_HASH_NOT_FOUND = 8, IMG_ERR_NO_FREE_SLOT = 9, IMG_ERR_FLASH_OPEN_FAILED = 10,
    IMG_ERR_FLASH_READ_FAILED = 11, IMG_ERR_FLASH_WRITE_FAILED = 12, IMG_ERR_FLASH_ERASE_FAILED = 13,
    IMG_ERR_INVALID_SLOT = 14, IMG_ERR_NO_FREE_MEMORY = 15, IMG_ERR_FLASH_CONTEXT_ALREADY_SET = 16,
    IMG_ERR_FLASH_CONTEXT_NOT_SET = 17, IMG_ERR_FLASH_AREA_DEVICE_NULL = 18,
    IMG_ERR_INVALID_PAGE_OFFSET = 19, IMG_ERR_INVALID_OFFSET = 20, IMG_ERR_INVALID_LENGTH = 21,
    IMG_ERR_INVALID_IMAGE_HEADER = 22, IMG_ERR_INVALID_IMAGE_HEADER_MAGIC = 23,
    IMG_ERR_INVALID_HASH = 24, IMG_ERR_INVALID_FLASH_ADDRESS = 25, IMG_ERR_VERSION_GET_FAILED = 26,
    IMG_ERR_CURRENT_VERSION_IS_NEWER = 27, IMG_ERR_IMAGE_ALREADY_PENDING = 28,
    IMG_ERR_INVALID_IMAGE_VECTOR_TABLE = 29, IMG_ERR_INVALID_IMAGE_TOO_LARGE = 30,
    IMG_ERR_INVALID_IMAGE_DATA_OVERRUN = 31, IMG_ERR_IMAGE_CONFIRMATION_DENIED = 32,
    IMG_ERR_IMAGE_SETTING_TEST_TO_ACTIVE_DENIED = 33,
};

#define SIG_LEN 64

static struct {
    bool active;
    int target;               /* slot index being written */
    int base_slot;            /* active slot index (for delta reads) */
    const uint8_t *base_ptr;  /* NOTRANSLATE XIP pointer to active slot */
    uint32_t base_part_size;
    uint32_t dest_part_size;
    uint32_t len;             /* whole outer upload size */
    uint32_t off;             /* outer bytes accepted so far */
    uint8_t file_sha[32];     /* client's identity for the upload (resume) */
    bool have_file_sha;
    uint8_t start_seq;        /* SMP seq of chunk 0 for duplicate off=0 guard */

    /* Outer MCUboot envelope tracking. */
    bool env_decided;
    bool env_wrapped;
    uint8_t env_hdr[MCUBOOT_HDR_SIZE];
    size_t env_hdr_fill;
    uint32_t inner_start;
    uint32_t inner_end;
    uint32_t tlv_start;
    sha256_ctx_t env_sha;
    uint8_t tlv_buf[96];
    size_t tlv_fill;

    /* Inner payload tracking (standalone, BTGB bundle, or BTGW-OTA v1 .ota.tar). */
    bool inner_decided;
    bool is_delta;
    bool is_bundle;
    bool is_pkg;
    bool slot_started;
    uint8_t inner_peek[264];
    size_t inner_peek_fill;
    uint32_t inner_len;
    uint32_t inner_off;

    /* Host firmware sub-stream (used directly for standalone, or per HOST_FW entry in bundle). */
    bool host_decided;
    bool host_is_delta;
    uint8_t host_peek[4];
    size_t host_peek_fill;
    uint32_t host_len;
    uint32_t host_off;

    sha256_ctx_t img_sha;     /* over full image part only */
    sha256_ctx_t inner_file_ctx;
    sha256_ctx_t body_ctx;    /* over reconstructed bytes excluding first & last 4 KB (TBYB picobin blocks) */
    uint32_t body_end;        /* upper bound of stable body (target_img_len - IMG_SECTOR0) */
    uint32_t written_out;     /* reconstructed output bytes written so far */
    uint8_t sig[SIG_LEN];
    delta_dec_t dec;

    /* Multi-image BTGB bundle state. */
    btgb_dec_t bdec;
    bool bundle_has_host_fw;
    bool bundle_host_done;
    uint8_t bundle_host_digest[32];
    uint8_t bundle_host_canon[32];
    uint32_t bundle_host_img_len;
    bool bundle_fs_open;
    uint8_t bundle_staged_count;
    char bundle_cur_tmp[BTGB_PATH_MAX + 6];
    char bundle_cur_dst[BTGB_PATH_MAX];
    char bundle_staged_dst[BTGB_MAX_ENTRIES][BTGB_PATH_MAX];

    uint32_t erased;          /* sectors erased so far (next erase at erased*4096) */
    uint8_t page[256];
    uint32_t page_fill;
    uint32_t page_off;        /* slot offset the page buffer starts at */
    uint32_t started_ms;
} up;

static bool test_armed;      /* state write {confirm:false} on the other slot */

/* First 100 bytes match the legacy ota/slotN.rec layout so older records load
 * cleanly without migration. */
typedef struct {
    uint8_t file[32];        /* reported in image state-read (MCUboot TLV sha or raw file sha) */
    uint8_t img[32];         /* SHA-256(btgw.bin) */
    uint8_t body[32];        /* SHA-256(btgw.bin[4096..]) -- stable across TBYB buy */
    uint32_t img_len;
    uint8_t canon[32];       /* canonical SHA-256(btgw.bin || sig) */
} slot_rec_t;

#define LEGACY_REC_SIZE 100u

static slot_rec_t slot_rec[2];
static bool slot_hash_ok[2];

static bool is_nonzero32(const uint8_t b[32]) {
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++) acc |= b[i];
    return acc != 0;
}

static void rec_path(int which, char *dst, size_t cap) { snprintf(dst, cap, "ota/slot%d.rec", which); }

static void load_hashes(void) {
    for (int i = 0; i < 2; i++) {
        char p[24]; rec_path(i, p, sizeof p);
        size_t size;
        int h = fs_begin_read(p, &size);
        if (h < 0) { slot_hash_ok[i] = false; continue; }
        memset(&slot_rec[i], 0, sizeof(slot_rec_t));
        if (size == sizeof(slot_rec_t)) {
            slot_hash_ok[i] = fs_read(h, (uint8_t *)&slot_rec[i], sizeof(slot_rec_t)) == (int)sizeof(slot_rec_t);
        } else if (size == LEGACY_REC_SIZE) {
            slot_hash_ok[i] = fs_read(h, (uint8_t *)&slot_rec[i], LEGACY_REC_SIZE) == (int)LEGACY_REC_SIZE;
            if (slot_hash_ok[i]) memcpy(slot_rec[i].canon, slot_rec[i].file, 32);
        } else {
            slot_hash_ok[i] = false;
        }
        fs_end_read(h);
    }
}

static void save_rec(int which, const slot_rec_t *r) {
    char p[24]; rec_path(which, p, sizeof p);
    if (fs_begin_write(p) == 0) {
        fs_write((const uint8_t *)r, sizeof *r);
        fs_end_write();
    }
    slot_rec[which] = *r;
    slot_hash_ok[which] = true;
}

static bool hash_names_slot(int which, const uint8_t *h) {
    return slot_hash_ok[which] &&
           (memcmp(h, slot_rec[which].file, 32) == 0 ||
            memcmp(h, slot_rec[which].img, 32) == 0 ||
            (is_nonzero32(slot_rec[which].canon) && memcmp(h, slot_rec[which].canon, 32) == 0));
}

static int flush_page(void) {
    if (up.page_fill == 0) return 0;
    memset(up.page + up.page_fill, 0xff, 256 - up.page_fill);
    int rc = 0;
    uint8_t *sec0 = ota_slot_work_buf();
    if (up.page_off < IMG_SECTOR0) memcpy(sec0 + up.page_off, up.page, 256);   /* held back */
    else rc = ota_slot_program_page(up.target, up.page_off, up.page);
    up.page_fill = 0;
    up.page_off += 256;
    return rc;
}

static bool s_allow_unsigned_next;

void img_mgmt_stream_set_allow_unsigned(bool allow) {
    s_allow_unsigned_next = allow;
}

static void abort_upload(void) {
    if (up.is_pkg) {
        ota_pkg_pico_stream_abort();
        up.is_pkg = false;
    }
    if (up.bundle_fs_open) {
        fs_abort_write();
        up.bundle_fs_open = false;
    }
    if (up.bundle_cur_tmp[0]) {
        fs_delete(up.bundle_cur_tmp);
        up.bundle_cur_tmp[0] = '\0';
    }
    for (uint8_t i = 0; i < up.bundle_staged_count; i++) {
        char tmp[BTGB_PATH_MAX + 6];
        snprintf(tmp, sizeof tmp, "%s.tmp", up.bundle_staged_dst[i]);
        fs_delete(tmp);
    }
    up.bundle_staged_count = 0;
    up.active = false;
}

static int write_bytes(const uint8_t *d, size_t n) {
    /* Track stable body SHA-256 [IMG_SECTOR0 .. body_end) across both full and delta paths,
     * excluding both leading sector 0 and trailing 4 KB where RP2350 picobin TBYB flags live. */
    uint32_t s = up.written_out;
    uint32_t e = s + (uint32_t)n;
    if (up.body_end > IMG_SECTOR0 && e > IMG_SECTOR0 && s < up.body_end) {
        uint32_t hs = s > IMG_SECTOR0 ? s : IMG_SECTOR0;
        uint32_t he = e < up.body_end ? e : up.body_end;
        sha256_update(&up.body_ctx, d + (hs - s), he - hs);
    }
    up.written_out = e;
    while (n) {
        /* Erase lazily as the write front crosses each sector. Feed the
         * watchdog & USB task per sector so a large delta COPY extent
         * (e.g. copying 800+ KB from active slot in one SMP chunk) never
         * trips the 8 s hardware watchdog or drops USB. */
        uint32_t need = (up.page_off + up.page_fill) / 4096 + 1;
        while (up.erased < need) {
            btgw_boot_service();
            if (ota_slot_erase_sector(up.target, up.erased * 4096) != 0) return SMP_GERR(IMG_ERR_FLASH_ERASE_FAILED);
            up.erased++;
        }
        size_t take = 256 - up.page_fill;
        if (take > n) take = n;
        memcpy(up.page + up.page_fill, d, take);
        up.page_fill += take; d += take; n -= take;
        if (up.page_fill == 256 && flush_page() != 0) return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    }
    return 0;
}

static void encode_state(cbor_enc_t *e) {
    static bool loaded;
    if (!loaded) { load_hashes(); loaded = true; }
    int me = ota_slot_active();
    cbor_tstr(e, "images");
    cbor_array_open(e);
    for (int i = 0; i < 2 && me >= 0; i++) {
        char v[32];
        ota_slot_version_str(i, v, sizeof v);
        uint16_t ma, mi;
        bool has_image = ota_slot_version(i, &ma, &mi);
        cbor_map_open(e);
        cbor_kv_uint(e, "image", 0);
        cbor_kv_uint(e, "slot", (uint64_t)i);
        cbor_kv_tstr(e, "version", v);
        if (slot_hash_ok[i]) cbor_kv_bstr(e, "hash", slot_rec[i].file, 32);
        else { uint8_t z[32] = {0}; cbor_kv_bstr(e, "hash", z, 32); }
        cbor_kv_bool(e, "bootable", has_image);
        cbor_kv_bool(e, "pending", i != me && test_armed);
        cbor_kv_bool(e, "confirmed", i == me && !ota_buy_pending());
        cbor_kv_bool(e, "active", i == me);
        cbor_kv_bool(e, "permanent", false);
        cbor_close(e);
    }
    cbor_close(e);
    cbor_kv_uint(e, "splitStatus", 0);
}

static int h_state_read(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    if (ota_slot_active() < 0) return MGMT_ERR_ENOTSUP;
    encode_state(e);
    return 0;
}

static int h_state_write(const smp_req_t *req, cbor_enc_t *e) {
    int me = ota_slot_active();
    if (me < 0) return MGMT_ERR_ENOTSUP;
    bool confirm = false;
    cbor_get_bool(req->payload, req->plen, "confirm", &confirm);
    const uint8_t *hash; size_t hlen;
    bool have_hash = cbor_get_bstr(req->payload, req->plen, "hash", &hash, &hlen) && hlen == 32;

    if (confirm) {
        if (have_hash && !hash_names_slot(me, hash)) {
            if (hash_names_slot(me ^ 1, hash))
                return SMP_GERR(IMG_ERR_IMAGE_SETTING_TEST_TO_ACTIVE_DENIED);
            return SMP_GERR(IMG_ERR_HASH_NOT_FOUND);
        }
        int crc = img_mgmt_confirm_running();
        if (crc != 0) return crc;
    } else {
        if (!have_hash) return MGMT_ERR_EINVAL;
        if (!hash_names_slot(me ^ 1, hash)) return SMP_GERR(IMG_ERR_HASH_NOT_FOUND);
        uint16_t ma, mi;
        if (!ota_slot_version(me ^ 1, &ma, &mi)) return SMP_GERR(IMG_ERR_NO_IMAGE);
        test_armed = true;
        printf("ota: slot %c armed for test on the next reset\n", "AB"[me ^ 1]);
    }
    encode_state(e);
    return 0;
}

/* Delta callbacks for RP2350 XIP slots. */
static int rp_delta_on_hdr(void *ctx, const btgd_hdr_t *hdr) {
    (void)ctx;
    if (!(hdr->flags & BTGD_F_HAS_SIG)) return DELTA_ERR_CORRUPT;
    if (hdr->new_len <= IMG_SECTOR0 || hdr->new_len > up.dest_part_size) return DELTA_ERR_SIZE;
    if (hdr->base_len > 0) {
        /* RP2350 deltas MUST exclude leading & trailing 4 KB (mutable TBYB picobin blocks). */
        if (!(hdr->flags & BTGD_F_BASE_BODY)) return DELTA_ERR_BASE;
        if (!up.base_ptr || hdr->base_len <= 2u * IMG_SECTOR0 || hdr->base_len > up.base_part_size)
            return DELTA_ERR_BASE;
        bool base_ok = slot_hash_ok[up.base_slot] &&
                       slot_rec[up.base_slot].img_len == hdr->base_len &&
                       memcmp(slot_rec[up.base_slot].body, hdr->base_sha256, 32) == 0;
        if (!base_ok) {
            uint8_t base_sha[32];
            sha256(up.base_ptr + IMG_SECTOR0, hdr->base_len - 2u * IMG_SECTOR0, base_sha);
            if (memcmp(base_sha, hdr->base_sha256, 32) != 0) {
                printf("ota: delta base_sha256 mismatch\n");
                return DELTA_ERR_BASE;
            }
        }
    }
    up.body_end = hdr->new_len > 2u * IMG_SECTOR0 ? (hdr->new_len - IMG_SECTOR0) : IMG_SECTOR0;
    up.slot_started = true;
    test_armed = false;
    slot_hash_ok[up.target] = false;
    printf("ota: delta %lu -> %lu bytes into slot %c (base verified)\n",
           (unsigned long)hdr->base_len, (unsigned long)hdr->new_len, "AB"[up.target]);
    return DELTA_OK;
}

static int rp_delta_read_base(void *ctx, uint32_t off, uint8_t *dst, size_t n) {
    (void)ctx;
    if (!up.base_ptr || off > up.base_part_size || n > up.base_part_size - off) return -1;
    memcpy(dst, up.base_ptr + off, n);
    return 0;
}

static int rp_delta_write_out(void *ctx, const uint8_t *src, size_t n) {
    (void)ctx;
    return write_bytes(src, n) == 0 ? 0 : -1;
}

static int map_delta_err(int rc) {
    switch (rc) {
    case DELTA_ERR_MAGIC:
    case DELTA_ERR_VERSION:
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER_MAGIC);
    case DELTA_ERR_SIZE:
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE);
    case DELTA_ERR_BASE:
    case DELTA_ERR_HASH:
        return SMP_GERR(IMG_ERR_INVALID_HASH);
    case DELTA_ERR_IO:
        return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    default:
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
    }
}

static int feed_full_host(const uint8_t *p, size_t n) {
    uint32_t img_len = up.host_len - SIG_LEN;
    size_t img_part = 0;
    if (up.host_off < img_len)
        img_part = (up.host_off + n <= img_len) ? n : (img_len - up.host_off);
    if (img_part) {
        sha256_update(&up.img_sha, p, img_part);
        int rc = write_bytes(p, img_part);
        if (rc) return rc;
    }
    if (n > img_part) {
        size_t sig_off = up.host_off + img_part - img_len;
        memcpy(up.sig + sig_off, p + img_part, n - img_part);
    }
    up.host_off += (uint32_t)n;
    return 0;
}

static void host_fw_reset(uint32_t payload_len) {
    up.host_decided = false;
    up.host_is_delta = false;
    up.host_peek_fill = 0;
    up.host_len = payload_len;
    up.host_off = 0;
    sha256_init(&up.img_sha);
    sha256_init(&up.inner_file_ctx);
    sha256_init(&up.body_ctx);
    up.body_end = 0;
    up.written_out = 0;
    up.erased = 0;
    up.page_fill = 0;
    up.page_off = 0;
    memset(ota_slot_work_buf(), 0xff, IMG_SECTOR0);
}

static int feed_host_fw(const uint8_t *p, size_t n) {
    if (!n) return 0;
    sha256_update(&up.inner_file_ctx, p, n);
    if (!up.host_decided) {
        size_t need = 4 - up.host_peek_fill;
        size_t take = n < need ? n : need;
        memcpy(up.host_peek + up.host_peek_fill, p, take);
        up.host_peek_fill += take;
        p += take;
        n -= take;
        if (up.host_peek_fill < 4) return 0;

        up.host_decided = true;
        if (btgd_is_magic(up.host_peek)) {
            up.host_is_delta = true;
            if (!up.is_bundle) up.is_delta = true;
            delta_init(&up.dec, rp_delta_on_hdr, rp_delta_read_base, rp_delta_write_out, NULL);
            int rc = delta_feed(&up.dec, up.host_peek, 4);
            if (rc != DELTA_OK) return map_delta_err(rc);
        } else {
            up.host_is_delta = false;
            if (!up.is_bundle) up.is_delta = false;
            if (up.host_len <= SIG_LEN) return SMP_GERR(IMG_ERR_INVALID_LENGTH);
            if (up.host_len - SIG_LEN > up.dest_part_size) return SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE);
            uint32_t img_len = up.host_len - SIG_LEN;
            up.body_end = img_len > 2u * IMG_SECTOR0 ? (img_len - IMG_SECTOR0) : IMG_SECTOR0;
            up.slot_started = true;
            test_armed = false;
            slot_hash_ok[up.target] = false;
            int rc = feed_full_host(up.host_peek, 4);
            if (rc != 0) return rc;
        }
    }
    if (!n) return 0;
    if (up.host_is_delta) {
        int rc = delta_feed(&up.dec, p, n);
        return rc == DELTA_OK ? 0 : map_delta_err(rc);
    }
    return feed_full_host(p, n);
}

static int verify_host_fw(uint8_t digest_out[32], uint8_t canon_out[32], uint32_t *img_len_out) {
    if (!up.host_decided || !up.slot_started) {
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
    }
    if (up.host_is_delta) {
        int rc = delta_finish(&up.dec);
        if (rc != DELTA_OK) {
            ota_slot_erase_sector(up.target, 0);
            printf("ota: delta finish failed (%d)\n", rc);
            return map_delta_err(rc);
        }
        if (uECC_verify(OTA_PUBKEY, up.dec.hdr.new_sha256, up.dec.hdr.sig) != 1) {
            ota_slot_erase_sector(up.target, 0);
            printf("ota: delta signature REJECTED; slot %c invalidated\n", "AB"[up.target]);
            return SMP_GERR(IMG_ERR_INVALID_HASH);
        }
        memcpy(digest_out, up.dec.hdr.new_sha256, 32);
        memcpy(canon_out, up.dec.hdr.new_file_sha256, 32);
        *img_len_out = up.dec.hdr.new_len;
    } else {
        sha256_final(&up.img_sha, digest_out);
        if (uECC_verify(OTA_PUBKEY, digest_out, up.sig) != 1) {
            ota_slot_erase_sector(up.target, 0);
            printf("ota: signature REJECTED; slot %c invalidated\n", "AB"[up.target]);
            return SMP_GERR(IMG_ERR_INVALID_HASH);
        }
        sha256_final(&up.inner_file_ctx, canon_out);
        *img_len_out = up.host_len - SIG_LEN;
    }
    int rc = flush_page();
    if (rc) return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    return 0;
}

static int map_bundle_err(int rc) {
    switch (rc) {
    case BTGB_ERR_MAGIC:
    case BTGB_ERR_VERSION:
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER_MAGIC);
    case BTGB_ERR_SIZE:
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE);
    case BTGB_ERR_SIG:
    case BTGB_ERR_HASH:
        return SMP_GERR(IMG_ERR_INVALID_HASH);
    case BTGB_ERR_IO:
        return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    default:
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
    }
}

static bool bundle_board_matches(const char *board) {
    if (!board || !board[0]) return true;
#if CONFIG_BOARD_FRUIT_JAM
    return strcmp(board, "fruit_jam") == 0 || strcmp(board, "adafruit_fruit_jam") == 0;
#elif CONFIG_BOARD_PICO2_W
    return strcmp(board, "pico2_w") == 0 || strcmp(board, "pico2w") == 0;
#elif CONFIG_BOARD_PICO2
    return strcmp(board, "pico2") == 0;
#elif CONFIG_BOARD_WAVESHARE_RP2350B_PLUS_W
    return strcmp(board, "waveshare_rp2350b_w") == 0 || strcmp(board, "waveshare_rp2350b_plus_w") == 0;
#else
    return false;
#endif
}

static void fs_ensure_parents(const char *path) {
    char dir[BTGB_PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof dir) return;
    memcpy(dir, path, len + 1);
    for (char *p = dir; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (dir[0]) (void)fs_mkdir(dir);
            *p = '/';
        }
    }
}

static int bundle_on_manifest(void *ctx, const btgb_manifest_t *m, const uint8_t manifest_sha256[32]) {
    (void)ctx;
    if (!(m->flags & BTGB_F_SIGNED)) {
        printf("ota: bundle rejected (unsigned)\n");
        return BTGB_ERR_SIG;
    }
    if (uECC_verify(OTA_PUBKEY, manifest_sha256, m->sig) != 1) {
        printf("ota: bundle manifest signature REJECTED\n");
        return BTGB_ERR_SIG;
    }
    if (!bundle_board_matches(m->board)) {
        printf("ota: bundle board '%s' does not match this board\n", m->board);
        return BTGB_ERR_BOARD;
    }
    if (up.bdec.total_expected != up.inner_len) {
        printf("ota: bundle total %lu != inner %lu\n",
               (unsigned long)up.bdec.total_expected, (unsigned long)up.inner_len);
        return BTGB_ERR_SIZE;
    }
    uint8_t n_host = 0;
    for (uint8_t i = 0; i < m->entry_count; i++) {
        if (m->entries[i].kind == BTGB_KIND_HOST_FW) n_host++;
    }
    if (n_host > 1) return BTGB_ERR_HEADER;
    printf("ota: verified signed BTGB bundle (%u entries, board='%s', %lu B)\n",
           (unsigned)m->entry_count, m->board[0] ? m->board : "any",
           (unsigned long)up.bdec.total_expected);
    return BTGB_OK;
}

static int bundle_on_entry_start(void *ctx, uint8_t idx, const btgb_entry_t *e) {
    (void)ctx;
    if (e->kind == BTGB_KIND_HOST_FW) {
        up.bundle_has_host_fw = true;
        host_fw_reset(e->payload_len);
        printf("ota: bundle[%u] host_fw (%lu B)\n", (unsigned)idx, (unsigned long)e->payload_len);
        return BTGB_OK;
    }

    if (e->kind == BTGB_KIND_COPROC_FW) {
#if !CONFIG_RADIO_ESP_C6
        if (e->flags & BTGB_EF_OPTIONAL) {
            printf("ota: bundle[%u] coproc_fw skipped (no C6 co-processor)\n", (unsigned)idx);
            return 1;
        }
        return BTGB_ERR_UNSUP;
#else
        /* When a bundle also updates HOST_FW (or the running image is still
         * unconfirmed TBYB), defer co-processor flashing to fw/c6/pending.bin(.z)
         * so esp_flasher does not quiesce C6 while RP2350 is awaiting confirmation.
         * ota_seq_on_confirmed() promotes pending -> update and launches esp_flasher
         * as soon as ota_buy() succeeds. */
        bool defer_coproc = ota_buy_pending();
        for (uint8_t bi = 0; bi < up.bdec.manifest.entry_count; bi++) {
            if (up.bdec.manifest.entries[bi].kind == BTGB_KIND_HOST_FW) {
                defer_coproc = true;
                break;
            }
        }
        const char *dst = e->path[0] ? e->path
                                     : ((e->flags & BTGB_EF_ZLIB) ? "fw/c6/update.bin.z"
                                                                  : "fw/c6/update.bin");
        if (defer_coproc && strncmp(dst, "fw/c6/update.", 13) == 0) {
            dst = (e->flags & BTGB_EF_ZLIB) ? "fw/c6/pending.bin.z" : "fw/c6/pending.bin";
        }
        if (!fs_valid_path(dst) || strlen(dst) >= BTGB_PATH_MAX) return BTGB_ERR_HEADER;
        if (e->payload_len > FS_FILE_MAX) return BTGB_ERR_SIZE;
        if (up.bundle_staged_count >= BTGB_MAX_ENTRIES) return BTGB_ERR_HEADER;
        fs_ensure_parents(dst);
        snprintf(up.bundle_cur_dst, sizeof up.bundle_cur_dst, "%s", dst);
        snprintf(up.bundle_cur_tmp, sizeof up.bundle_cur_tmp, "%s.tmp", dst);
        if (fs_begin_write(up.bundle_cur_tmp) != 0) {
            up.bundle_cur_tmp[0] = '\0';
            return BTGB_ERR_IO;
        }
        up.bundle_fs_open = true;
        printf("ota: bundle[%u] coproc_fw -> lfs:/%s (%lu B%s)\n",
               (unsigned)idx, dst, (unsigned long)e->payload_len,
               (e->flags & BTGB_EF_ZLIB) ? ", zlib" : "");
        return BTGB_OK;
#endif
    }

    if (e->kind == BTGB_KIND_LFS_FILE) {
        if (!e->path[0] || !fs_valid_path(e->path) || strlen(e->path) >= BTGB_PATH_MAX) {
            return BTGB_ERR_HEADER;
        }
        if (e->payload_len > FS_FILE_MAX) return BTGB_ERR_SIZE;
        if (up.bundle_staged_count >= BTGB_MAX_ENTRIES) return BTGB_ERR_HEADER;
        fs_ensure_parents(e->path);
        snprintf(up.bundle_cur_dst, sizeof up.bundle_cur_dst, "%s", e->path);
        snprintf(up.bundle_cur_tmp, sizeof up.bundle_cur_tmp, "%s.tmp", e->path);
        if (fs_begin_write(up.bundle_cur_tmp) != 0) {
            up.bundle_cur_tmp[0] = '\0';
            return BTGB_ERR_IO;
        }
        up.bundle_fs_open = true;
        printf("ota: bundle[%u] lfs_file -> lfs:/%s (%lu B)\n",
               (unsigned)idx, e->path, (unsigned long)e->payload_len);
        return BTGB_OK;
    }

    return (e->flags & BTGB_EF_OPTIONAL) ? 1 : BTGB_ERR_UNSUP;
}

static int bundle_on_entry_data(void *ctx, uint8_t idx, const btgb_entry_t *e,
                                const uint8_t *data, size_t len) {
    (void)ctx; (void)idx;
    if (e->kind == BTGB_KIND_HOST_FW) {
        return feed_host_fw(data, len) == 0 ? BTGB_OK : BTGB_ERR_IO;
    }
    if (up.bundle_fs_open) {
        btgw_boot_service();
        if (fs_write(data, len) < 0) return BTGB_ERR_IO;
        return BTGB_OK;
    }
    return BTGB_ERR_IO;
}

static int bundle_on_entry_end(void *ctx, uint8_t idx, const btgb_entry_t *e) {
    (void)ctx; (void)idx;
    if (e->kind == BTGB_KIND_HOST_FW) {
        int rc = verify_host_fw(up.bundle_host_digest, up.bundle_host_canon, &up.bundle_host_img_len);
        if (rc != 0) return BTGB_ERR_SIG;
        up.bundle_host_done = true;
        return BTGB_OK;
    }
    if (up.bundle_fs_open) {
        int rc = fs_end_write();
        up.bundle_fs_open = false;
        if (rc != 0) return BTGB_ERR_IO;
        uint8_t si = up.bundle_staged_count++;
        memcpy(up.bundle_staged_dst[si], up.bundle_cur_dst, sizeof up.bundle_staged_dst[si]);
        up.bundle_cur_tmp[0] = '\0';
        up.bundle_cur_dst[0] = '\0';
        return BTGB_OK;
    }
    return BTGB_OK;
}

static int pkg_fw_begin_cb(void *ctx, uint32_t payload_size, ota_step_enc_t enc,
                           const uint8_t *base_sha256, const uint8_t *target_sha256,
                           uint32_t target_size) {
    (void)ctx; (void)enc; (void)base_sha256; (void)target_sha256; (void)target_size;
    up.bundle_has_host_fw = true;
    up.bundle_host_done = false;
    host_fw_reset(payload_size);
    return 0;
}

static int pkg_fw_write_cb(void *ctx, const uint8_t *data, size_t len) {
    (void)ctx;
    return feed_host_fw(data, len) == 0 ? 0 : -1;
}

static int pkg_fw_finish_cb(void *ctx, uint8_t out_hash[32]) {
    (void)ctx;
    int rc = verify_host_fw(up.bundle_host_digest, up.bundle_host_canon, &up.bundle_host_img_len);
    if (rc != 0) return -1;
    up.bundle_host_done = true;
    if (out_hash) memcpy(out_hash, up.bundle_host_canon, 32);
    return 0;
}

static void pkg_fw_abort_cb(void *ctx) {
    (void)ctx;
    if (up.slot_started) {
        ota_slot_erase_sector(up.target, 0);
        up.slot_started = false;
    }
    up.bundle_has_host_fw = false;
    up.bundle_host_done = false;
}

static int pkg_running_fw_sha256_cb(void *ctx, uint8_t out_sha256[32]) {
    (void)ctx;
    if (up.base_slot < 0 || up.base_slot > 1) return -1;
    load_hashes();
    if (!slot_hash_ok[up.base_slot] || !is_nonzero32(slot_rec[up.base_slot].canon)) return -1;
    memcpy(out_sha256, slot_rec[up.base_slot].canon, 32);
    return 0;
}

static int feed_inner(const uint8_t *p, size_t n) {
    if (!n) return 0;
    if (!up.inner_decided) {
        size_t target_peek = 4u;
        if (up.inner_peek_fill >= 4u) {
            if (!btgb_is_magic(up.inner_peek) && !btgd_is_magic(up.inner_peek) && up.inner_len >= 512u) {
                target_peek = sizeof up.inner_peek;
            }
        }
        while (n && !up.inner_decided) {
            size_t need = target_peek - up.inner_peek_fill;
            size_t take = n < need ? n : need;
            memcpy(up.inner_peek + up.inner_peek_fill, p, take);
            up.inner_peek_fill += take;
            p += take;
            n -= take;
            if (up.inner_peek_fill == 4u && target_peek == 4u) {
                if (btgb_is_magic(up.inner_peek)) {
                    up.inner_decided = true;
                    up.is_bundle = true;
                    btgb_init(&up.bdec, bundle_on_manifest, bundle_on_entry_start,
                              bundle_on_entry_data, bundle_on_entry_end, NULL);
                    int rc = btgb_feed(&up.bdec, up.inner_peek, 4);
                    if (rc != BTGB_OK) return map_bundle_err(rc);
                } else if (btgd_is_magic(up.inner_peek) || up.inner_len < 512u) {
                    up.inner_decided = true;
                    up.is_bundle = false;
                    host_fw_reset(up.inner_len);
                    int rc = feed_host_fw(up.inner_peek, 4);
                    if (rc != 0) return rc;
                } else {
                    target_peek = sizeof up.inner_peek;
                }
            } else if (up.inner_peek_fill >= sizeof up.inner_peek) {
                up.inner_decided = true;
                if (ota_pkg_detect_ustar(up.inner_peek, up.inner_peek_fill)) {
                    up.is_pkg = true;
                    ota_pkg_fw_hooks_t fwh = {
                        .fw_begin          = pkg_fw_begin_cb,
                        .fw_write          = pkg_fw_write_cb,
                        .fw_finish         = pkg_fw_finish_cb,
                        .fw_abort          = pkg_fw_abort_cb,
                        .running_fw_sha256 = pkg_running_fw_sha256_cb,
                        .ctx               = NULL,
                    };
                    int prc = ota_pkg_pico_stream_begin(&fwh, s_allow_unsigned_next, true, true);
                    s_allow_unsigned_next = false;
                    if (prc != OTA_PKG_OK) return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
                    prc = ota_pkg_pico_stream_feed(up.inner_peek, up.inner_peek_fill);
                    if (prc != OTA_PKG_OK) return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
                } else {
                    up.is_bundle = false;
                    host_fw_reset(up.inner_len);
                    int rc = feed_host_fw(up.inner_peek, up.inner_peek_fill);
                    if (rc != 0) return rc;
                }
            }
        }
    }
    if (!n) return 0;
    if (up.is_pkg) {
        int prc = ota_pkg_pico_stream_feed(p, n);
        return prc == OTA_PKG_OK ? 0 : SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
    }
    if (up.is_bundle) {
        int rc = btgb_feed(&up.bdec, p, n);
        return rc == BTGB_OK ? 0 : map_bundle_err(rc);
    }
    return feed_host_fw(p, n);
}

static int feed_outer_span(uint32_t start_off, const uint8_t *p, size_t n) {
    if (!n) return 0;
    uint32_t end_off = start_off + (uint32_t)n;
    if (up.env_wrapped && start_off < up.tlv_start) {
        uint32_t h_end = end_off < up.tlv_start ? end_off : up.tlv_start;
        sha256_update(&up.env_sha, p, h_end - start_off);
    }
    if (start_off < up.inner_end && end_off > up.inner_start) {
        uint32_t s = start_off > up.inner_start ? start_off : up.inner_start;
        uint32_t e = end_off < up.inner_end ? end_off : up.inner_end;
        int rc = feed_inner(p + (s - start_off), e - s);
        if (rc != 0) return rc;
    }
    if (up.env_wrapped && end_off > up.tlv_start) {
        uint32_t s = start_off > up.tlv_start ? start_off : up.tlv_start;
        size_t tlen = end_off - s;
        if (up.tlv_fill + tlen > sizeof up.tlv_buf) return SMP_GERR(IMG_ERR_INVALID_TLV);
        memcpy(up.tlv_buf + up.tlv_fill, p + (s - start_off), tlen);
        up.tlv_fill += tlen;
    }
    return 0;
}

int img_mgmt_stream_begin(uint32_t total_len, const uint8_t *opt_sha32) {
    int me = ota_slot_active();
    if (me < 0) return MGMT_ERR_ENOTSUP;
    if (total_len <= SIG_LEN) return SMP_GERR(IMG_ERR_INVALID_LENGTH);
    if (total_len > BTGB_MAX_UPLOAD_LEN) return SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE);
    ota_part_t part, bpart;
    ota_slot_get(me ^ 1, &part);
    ota_slot_get(me, &bpart);
    if (up.active) abort_upload();
    memset(&up, 0, sizeof up);
    up.active = true;
    up.target = me ^ 1;
    up.base_slot = me;
    up.base_ptr = ota_slot_bytes(me);
    up.base_part_size = bpart.size;
    up.dest_part_size = part.size;
    up.len = total_len;
    if (opt_sha32) { memcpy(up.file_sha, opt_sha32, 32); up.have_file_sha = true; }
    sha256_init(&up.img_sha);
    sha256_init(&up.inner_file_ctx);
    sha256_init(&up.body_ctx);
    sha256_init(&up.env_sha);
    memset(ota_slot_work_buf(), 0xff, IMG_SECTOR0);
    up.started_ms = to_ms_since_boot(get_absolute_time());
    printf("ota: stream upload of %lu bytes into slot %c begins\n",
           (unsigned long)total_len, "AB"[up.target]);
    return 0;
}

int img_mgmt_stream_feed(const uint8_t *data, size_t dlen) {
    if (!up.active) return SMP_GERR(IMG_ERR_FLASH_CONTEXT_NOT_SET);
    if (!dlen || !data) return 0;
    if (up.off + dlen > up.len) {
        abort_upload();
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_DATA_OVERRUN);
    }
    const uint8_t *p = data;
    size_t rem = dlen;
    uint32_t cur = up.off;

    if (!up.env_decided) {
        while (rem && !up.env_decided) {
            size_t want = (up.env_hdr_fill < 4) ? (4 - up.env_hdr_fill) : (MCUBOOT_HDR_SIZE - up.env_hdr_fill);
            size_t take = rem < want ? rem : want;
            memcpy(up.env_hdr + up.env_hdr_fill, p, take);
            up.env_hdr_fill += take;
            p += take;
            rem -= take;
            cur += (uint32_t)take;

            if (up.env_hdr_fill == 4) {
                uint32_t magic = (uint32_t)up.env_hdr[0] | ((uint32_t)up.env_hdr[1] << 8) |
                                 ((uint32_t)up.env_hdr[2] << 16) | ((uint32_t)up.env_hdr[3] << 24);
                if (magic != MCUBOOT_MAGIC) {
                    up.env_decided = true;
                    up.env_wrapped = false;
                    up.inner_start = 0;
                    up.inner_end = up.len;
                    up.tlv_start = up.len;
                    up.inner_len = up.len;
                    int rc = feed_outer_span(0, up.env_hdr, up.env_hdr_fill);
                    if (rc != 0) { abort_upload(); return rc; }
                }
            } else if (up.env_hdr_fill == MCUBOOT_HDR_SIZE) {
                mcuboot_hdr_t mh;
                if (!mcuboot_parse_hdr(up.env_hdr, &mh)) {
                    abort_upload();
                    return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
                }
                uint64_t iend = (uint64_t)mh.hdr_size + mh.img_size;
                uint64_t tstart = iend + mh.protect_tlv_size;
                if (mh.img_size == 0 || tstart > up.len || (up.len - tstart) > sizeof up.tlv_buf) {
                    abort_upload();
                    return SMP_GERR(IMG_ERR_INVALID_LENGTH);
                }
                up.env_decided = true;
                up.env_wrapped = true;
                up.inner_start = mh.hdr_size;
                up.inner_end = (uint32_t)iend;
                up.tlv_start = (uint32_t)tstart;
                up.inner_len = mh.img_size;
                int rc = feed_outer_span(0, up.env_hdr, MCUBOOT_HDR_SIZE);
                if (rc != 0) { abort_upload(); return rc; }
            }
        }
    }
    if (rem) {
        int rc = feed_outer_span(cur, p, rem);
        if (rc != 0) { abort_upload(); return rc; }
    }
    up.off += (uint32_t)dlen;
    if ((up.off >> 17) != ((up.off - dlen) >> 17))
        printf("ota: %lu/%lu bytes\n", (unsigned long)up.off, (unsigned long)up.len);
    return 0;
}

int img_mgmt_stream_finish(uint8_t out_hash[32], bool *out_has_host_fw, uint8_t *out_staged_files) {
    if (!up.active) return SMP_GERR(IMG_ERR_FLASH_CONTEXT_NOT_SET);
    if (up.off < up.len || !up.env_decided || !up.inner_decided) {
        abort_upload();
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
    }

    uint8_t env_tlv_sha[32];
    if (up.env_wrapped) {
        uint8_t env_digest[32];
        if (!mcuboot_find_sha256_tlv(up.tlv_buf, up.tlv_fill, env_tlv_sha)) {
            if (up.slot_started) ota_slot_erase_sector(up.target, 0);
            abort_upload();
            return SMP_GERR(IMG_ERR_INVALID_TLV);
        }
        sha256_final(&up.env_sha, env_digest);
        if (memcmp(env_digest, env_tlv_sha, 32) != 0) {
            if (up.slot_started) ota_slot_erase_sector(up.target, 0);
            abort_upload();
            return SMP_GERR(IMG_ERR_INVALID_HASH);
        }
    }

    if (up.is_pkg) {
        ota_pkg_result_t res;
        memset(&res, 0, sizeof res);
        int prc = ota_pkg_pico_stream_finish(&res);
        up.is_pkg = false;
        if (prc != OTA_PKG_OK) {
            if (up.slot_started) ota_slot_erase_sector(up.target, 0);
            abort_upload();
            return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
        }
        uint8_t file_h[32];
        memset(file_h, 0, sizeof file_h);
        if (up.env_wrapped) memcpy(file_h, env_tlv_sha, 32);
        else memcpy(file_h, res.manifest_sha256, 32);

        if (res.has_fw_flash) {
            if (!up.bundle_host_done) {
                ota_slot_erase_sector(up.target, 0);
                abort_upload();
                return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
            }
            const uint8_t *sec0 = ota_slot_work_buf();
            for (uint32_t o = 0; o < IMG_SECTOR0; o += 256) {
                if (ota_slot_program_page(up.target, o, sec0 + o) != 0) {
                    ota_slot_erase_sector(up.target, 0);
                    abort_upload();
                    return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
                }
            }
            slot_rec_t r;
            memset(&r, 0, sizeof r);
            sha256_final(&up.body_ctx, r.body);
            memcpy(r.img, up.bundle_host_digest, 32);
            memcpy(r.canon, up.bundle_host_canon, 32);
            r.img_len = up.bundle_host_img_len;
            if (up.env_wrapped) memcpy(r.file, env_tlv_sha, 32);
            else memcpy(r.file, r.canon, 32);
            memcpy(file_h, r.file, 32);
            save_rec(up.target, &r);
        }
        printf("ota: pkg %s committed (host_fw=%s, verified=%lu in %lu ms)\n",
               res.pkg_id, res.has_fw_flash ? "yes" : "no",
               (unsigned long)res.verified_count,
               (unsigned long)(to_ms_since_boot(get_absolute_time()) - up.started_ms));
        if (out_hash) memcpy(out_hash, file_h, 32);
        if (out_has_host_fw) *out_has_host_fw = res.has_fw_flash;
        if (out_staged_files) *out_staged_files = (uint8_t)(res.has_post_confirm ? 1u : 0u);
        up.active = false;
        return 0;
    }

    if (up.is_bundle) {
        int brc = btgb_finish(&up.bdec);
        if (brc != BTGB_OK) {
            if (up.slot_started) ota_slot_erase_sector(up.target, 0);
            abort_upload();
            return map_bundle_err(brc);
        }
        uint8_t file_h[32];
        memset(file_h, 0, sizeof file_h);
        if (up.env_wrapped) memcpy(file_h, env_tlv_sha, 32);

        if (up.bundle_has_host_fw) {
            if (!up.bundle_host_done) {
                ota_slot_erase_sector(up.target, 0);
                abort_upload();
                return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
            }
            const uint8_t *sec0 = ota_slot_work_buf();
            for (uint32_t o = 0; o < IMG_SECTOR0; o += 256) {
                if (ota_slot_program_page(up.target, o, sec0 + o) != 0) {
                    ota_slot_erase_sector(up.target, 0);
                    abort_upload();
                    return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
                }
            }
            slot_rec_t r;
            memset(&r, 0, sizeof r);
            sha256_final(&up.body_ctx, r.body);
            memcpy(r.img, up.bundle_host_digest, 32);
            memcpy(r.canon, up.bundle_host_canon, 32);
            r.img_len = up.bundle_host_img_len;
            if (up.env_wrapped) memcpy(r.file, env_tlv_sha, 32);
            else memcpy(r.file, r.canon, 32);
            memcpy(file_h, r.file, 32);
            save_rec(up.target, &r);
        }
        uint8_t staged = up.bundle_staged_count;
        for (uint8_t i = 0; i < staged; i++) {
            char tmp[BTGB_PATH_MAX + 6];
            snprintf(tmp, sizeof tmp, "%s.tmp", up.bundle_staged_dst[i]);
            if (fs_replace(tmp, up.bundle_staged_dst[i]) != 0) {
                printf("ota: bundle commit rename failed: %s -> %s\n",
                       tmp, up.bundle_staged_dst[i]);
                abort_upload();
                return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
            }
        }
        printf("ota: bundle committed (%u entries, host_fw=%s, staged=%u files in %lu ms)\n",
               (unsigned)up.bdec.manifest.entry_count,
               up.bundle_has_host_fw ? "yes" : "no",
               (unsigned)staged,
               (unsigned long)(to_ms_since_boot(get_absolute_time()) - up.started_ms));
        if (out_hash) memcpy(out_hash, file_h, 32);
        if (out_has_host_fw) *out_has_host_fw = up.bundle_has_host_fw;
        if (out_staged_files) *out_staged_files = staged;
        up.bundle_staged_count = 0;
        up.active = false;
        return 0;
    }

    slot_rec_t r;
    memset(&r, 0, sizeof r);
    uint8_t digest[32];
    int vrc = verify_host_fw(digest, r.canon, &r.img_len);
    if (vrc != 0) {
        abort_upload();
        return vrc;
    }
    if (up.env_wrapped) {
        memcpy(r.file, env_tlv_sha, 32);
    } else if (up.is_delta) {
        sha256_final(&up.inner_file_ctx, r.file);
    } else {
        memcpy(r.file, r.canon, 32);
    }
    /* Verified: now program sector 0, which makes the slot bootable. */
    const uint8_t *sec0 = ota_slot_work_buf();
    for (uint32_t o = 0; o < IMG_SECTOR0; o += 256) {
        if (ota_slot_program_page(up.target, o, sec0 + o) != 0) {
            ota_slot_erase_sector(up.target, 0);
            abort_upload();
            return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
        }
    }
    sha256_final(&up.body_ctx, r.body);
    memcpy(r.img, digest, 32);
    save_rec(up.target, &r);
    char v[32]; ota_slot_version_str(up.target, v, sizeof v);
    printf("ota: slot %c holds verified %s%s v%s (%lu B in %lu ms)\n",
           "AB"[up.target], up.env_wrapped ? "mcuboot+" : "",
           up.is_delta ? "delta" : "full", v, (unsigned long)r.img_len,
           (unsigned long)(to_ms_since_boot(get_absolute_time()) - up.started_ms));
    if (out_hash) memcpy(out_hash, r.file, 32);
    if (out_has_host_fw) *out_has_host_fw = true;
    if (out_staged_files) *out_staged_files = 0;
    up.active = false;
    return 0;
}

void img_mgmt_stream_abort(void) {
    abort_upload();
}

int img_mgmt_arm_inactive(void) {
    int me = ota_slot_active();
    if (me < 0) return MGMT_ERR_ENOTSUP;
    uint16_t ma, mi;
    if (!ota_slot_version(me ^ 1, &ma, &mi)) return SMP_GERR(IMG_ERR_NO_IMAGE);
    test_armed = true;
    printf("ota: slot %c armed for test on the next reset\n", "AB"[me ^ 1]);
    return 0;
}

void img_mgmt_disarm(void) {
    test_armed = false;
}

int img_mgmt_confirm_running(void) {
    int me = ota_slot_active();
    if (me < 0) return MGMT_ERR_ENOTSUP;
    if (ota_pkg_pico_tbyb_active()) {
        int prc = ota_pkg_pico_confirm("mcumgr_udp");
        if (prc == 0) return 0;
    }
    if (ota_buy_pending() && ota_buy() != 0) {
        return SMP_GERR(IMG_ERR_IMAGE_CONFIRMATION_DENIED);
    }
    if (ota_seq_on_confirmed) {
        ota_seq_on_confirmed();
    }
    return 0;
}

static int h_upload(const smp_req_t *req, cbor_enc_t *e) {
    int me = ota_slot_active();
    if (me < 0) return MGMT_ERR_ENOTSUP;
    uint64_t off = 0, len = 0, image = 0;
    if (!cbor_get_uint(req->payload, req->plen, "off", &off)) return MGMT_ERR_EINVAL;
    cbor_get_uint(req->payload, req->plen, "image", &image);
    const uint8_t *data = NULL; size_t dlen = 0;
    cbor_get_bstr(req->payload, req->plen, "data", &data, &dlen);
    const uint8_t *sha = NULL; size_t slen = 0;
    bool have_sha = cbor_get_bstr(req->payload, req->plen, "sha", &sha, &slen) && slen == 32;

    if (off == 0) {
        if (!cbor_get_uint(req->payload, req->plen, "len", &len) || len <= SIG_LEN) return SMP_GERR(IMG_ERR_INVALID_LENGTH);
        if (len > BTGB_MAX_UPLOAD_LEN) return SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE);
        if (up.active && up.len == len &&
            ((have_sha && up.have_file_sha && memcmp(sha, up.file_sha, 32) == 0) ||
             (!have_sha && up.off > 0 && up.off == dlen && req->seq == up.start_seq))) {
            cbor_kv_uint(e, "off", up.off);
            return 0;
        }
        int brc = img_mgmt_stream_begin((uint32_t)len, have_sha ? sha : NULL);
        if (brc != 0) return brc;
        up.start_seq = req->seq;
    } else if (!up.active) {
        return SMP_GERR(IMG_ERR_FLASH_CONTEXT_NOT_SET);
    } else if (off != up.off) {
        cbor_kv_uint(e, "off", up.off);
        return 0;
    }

    if (dlen && data) {
        int frc = img_mgmt_stream_feed(data, dlen);
        if (frc != 0) return frc;
    }

    if (up.off >= up.len) {
        int crc = img_mgmt_stream_finish(NULL, NULL, NULL);
        if (crc != 0) return crc;
    }
    cbor_kv_uint(e, "off", up.off);
    return 0;
}

static int h_erase(const smp_req_t *req, cbor_enc_t *e) {
    (void)req; (void)e;
    int me = ota_slot_active();
    if (me < 0) return MGMT_ERR_ENOTSUP;
    abort_upload();
    test_armed = false;
    slot_hash_ok[me ^ 1] = false;
    if (ota_slot_erase_sector(me ^ 1, 0) != 0) return SMP_GERR(IMG_ERR_FLASH_ERASE_FAILED);
    return 0;
}

static int h_slot_info(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    int me = ota_slot_active();
    if (me < 0) return MGMT_ERR_ENOTSUP;
    cbor_tstr(e, "images");
    cbor_array_open(e);
    cbor_map_open(e);
    cbor_kv_uint(e, "image", 0);
    cbor_tstr(e, "slots");
    cbor_array_open(e);
    for (int i = 0; i < 2; i++) {
        ota_part_t p; ota_slot_get(i, &p);
        cbor_map_open(e);
        cbor_kv_uint(e, "slot", (uint64_t)i);
        cbor_kv_uint(e, "size", p.size);
        cbor_kv_uint(e, "upload_image_id", 0);
        cbor_close(e);
    }
    cbor_close(e);
    cbor_kv_uint(e, "max_image_size", 0);
    cbor_close(e);
    cbor_close(e);
    return 0;
}

/* Group 1, ID 7 (read): delta capability & active-slot base body identity. */
static int h_delta_info(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    static bool loaded;
    if (!loaded) { load_hashes(); loaded = true; }
    int me = ota_slot_active();
    if (me < 0) return MGMT_ERR_ENOTSUP;
    if (!slot_hash_ok[me] || slot_rec[me].img_len <= IMG_SECTOR0)
        return SMP_GERR(IMG_ERR_NO_IMAGE);
    char v[32];
    ota_slot_version_str(me, v, sizeof v);
    cbor_kv_uint(e, "proto", BTGD_VERSION);
    cbor_kv_uint(e, "bundle", BTGB_VERSION);
#if CONFIG_RADIO_ESP_C6
    cbor_kv_tstr(e, "coproc", "esp32c6");
#endif
    cbor_kv_uint(e, "slot", (uint64_t)me);
    cbor_kv_uint(e, "len", slot_rec[me].img_len);
    cbor_kv_bstr(e, "sha", slot_rec[me].body, 32);
    cbor_kv_bool(e, "body", true);
    cbor_kv_tstr(e, "version", v);
    return 0;
}

bool img_mgmt_test_armed(void) { return test_armed; }
bool img_mgmt_upload_active(uint32_t *off, uint32_t *len) {
    if (off) *off = up.off;
    if (len) *len = up.len;
    return up.active;
}
int img_mgmt_slot_check(int which) {
    static bool loaded;
    if (!loaded) { load_hashes(); loaded = true; }
    if (!slot_hash_ok[which]) return -1;
    const uint8_t *b = ota_slot_bytes(which);
    ota_part_t p;
    if (!b || !ota_slot_get(which, &p) || slot_rec[which].img_len > p.size) return -1;
    uint32_t img_len = slot_rec[which].img_len;
    uint32_t body_len = img_len > 2u * IMG_SECTOR0 ? img_len - 2u * IMG_SECTOR0 : 0;
    uint8_t d[32];
    sha256(b + IMG_SECTOR0, body_len, d);
    return memcmp(d, slot_rec[which].body, 32) == 0 ? 0 : 1;
}

bool img_mgmt_slot_file_hash(int which, uint8_t out[32]) {
    static bool loaded;
    if (!loaded) { load_hashes(); loaded = true; }
    if (which < 0 || which > 1 || !slot_hash_ok[which]) return false;
    memcpy(out, slot_rec[which].file, 32);
    return true;
}

const smp_cmd_t smp_img_cmds[] = {
    { SMP_GROUP_IMAGE, 0, false, h_state_read },
    { SMP_GROUP_IMAGE, 0, true,  h_state_write },
    { SMP_GROUP_IMAGE, 1, true,  h_upload },
    { SMP_GROUP_IMAGE, 5, true,  h_erase },
    { SMP_GROUP_IMAGE, 6, false, h_slot_info },
    { SMP_GROUP_IMAGE, 7, false, h_delta_info },
    { 0, 0, false, NULL },
};

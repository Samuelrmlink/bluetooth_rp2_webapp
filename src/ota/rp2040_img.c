/* MCUmgr image group for the RP2040 slot pair.
 *
 * The release file is the same shape as the RP2350 one: btgw.bin || 64-byte
 * ECDSA P-256 signature over SHA-256(btgw.bin). The signature is not stored
 * in the slot. It is checked here, then the trailer sector records the
 * digest. The bootloader checks that digest and does not do ECDSA.
 *
 * There is no 4 KB hold buffer. The image is written from its first byte.
 * The trailer sector and sector 0 are erased before the first byte, so a
 * partial upload has no trailer and no vector table. The trailer is written
 * only after the signature, the link address, and the version all pass.
 * A rejected upload erases sector 0 and the trailer again.
 *
 * The full image hash stays stable: confirm does not rewrite the image.
 */
#include "ota/smp.h"
#include "ota/rp2040_slot.h"
#include "ota/ota_pubkey.h"
#include "ota/rp2040_logic.h"
#include "crypto/sha256.h"
#include "uECC.h"

#include <stdio.h>
#include <string.h>

#include "fs/fs.h"
#include "hardware/watchdog.h"
#include "pico/time.h"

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
    int target;
    uint32_t len;
    uint32_t off;
    uint8_t file_sha[32];
    bool have_file_sha;
    sha256_ctx_t img_sha;
    sha256_ctx_t file_ctx;
    uint8_t sig[SIG_LEN];
    uint32_t erased;
    uint8_t page[256];
    uint32_t page_fill;
    uint32_t page_off;
    uint32_t started_ms;
} up;

static bool test_armed;

typedef struct { uint8_t file[32], img[32], body[32]; uint32_t img_len; } slot_rec_t;
static slot_rec_t slot_rec[2];
static bool slot_hash_ok[2];

static void rec_path(int which, char *dst, size_t cap) { snprintf(dst, cap, "ota/slot%d.rec", which); }

static void load_hashes(void) {
    for (int i = 0; i < 2; i++) {
        char p[24];
        rec_path(i, p, sizeof p);
        size_t size;
        int h = fs_begin_read(p, &size);
        if (h < 0) {
            slot_hash_ok[i] = false;
            continue;
        }
        slot_hash_ok[i] = size == sizeof(slot_rec_t) &&
                          fs_read(h, (uint8_t *)&slot_rec[i], sizeof(slot_rec_t)) == (int)sizeof(slot_rec_t);
        fs_end_read(h);
    }
}

static void save_rec(int which, const slot_rec_t *r) {
    char p[24];
    rec_path(which, p, sizeof p);
    if (fs_begin_write(p) == 0) {
        fs_write((const uint8_t *)r, sizeof *r);
        fs_end_write();
    }
    slot_rec[which] = *r;
    slot_hash_ok[which] = true;
}

static bool hash_names_slot(int which, const uint8_t *h) {
    return slot_hash_ok[which] &&
           (memcmp(h, slot_rec[which].file, 32) == 0 || memcmp(h, slot_rec[which].img, 32) == 0);
}

static void invalidate(int which) {
    ota_slot_erase_sector(which, 0);
    rp2040_slot_erase_trailer(which);
    up.active = false;
    slot_hash_ok[which] = false;
}

static int flush_page(void) {
    if (up.page_fill == 0) {
        return 0;
    }
    memset(up.page + up.page_fill, 0xff, 256 - up.page_fill);
    if (up.page_off + 256u > RP2040_IMAGE_MAX) {
        return -1;
    }
    int rc = ota_slot_program_page(up.target, up.page_off, up.page);
    up.page_fill = 0;
    up.page_off += 256;
    return rc;
}

static int write_bytes(const uint8_t *d, size_t n) {
    while (n) {
        uint32_t need = (up.page_off + up.page_fill) / 4096u + 1u;
        while (up.erased < need) {
            watchdog_update();
            if (ota_slot_erase_sector(up.target, up.erased * 4096u) != 0) {
                return SMP_GERR(IMG_ERR_FLASH_ERASE_FAILED);
            }
            up.erased++;
        }
        size_t take = 256 - up.page_fill;
        if (take > n) {
            take = n;
        }
        memcpy(up.page + up.page_fill, d, take);
        up.page_fill += take;
        d += take;
        n -= take;
        if (up.page_fill == 256 && flush_page() != 0) {
            return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
        }
    }
    return 0;
}

static void fmt_rp2040_ver(uint16_t ma, uint16_t mi, char *dst, size_t cap) {
    if (ma >= 256u) {
        snprintf(dst, cap, "%u.%u.%u", (unsigned)(ma >> 8), (unsigned)(ma & 0xffu), (unsigned)mi);
    } else {
        snprintf(dst, cap, "%u.%u.0", (unsigned)ma, (unsigned)mi);
    }
}

static void encode_state(cbor_enc_t *e) {
    static bool loaded;
    if (!loaded) {
        load_hashes();
        loaded = true;
    }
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
        if (slot_hash_ok[i]) {
            cbor_kv_bstr(e, "hash", slot_rec[i].file, 32);
        } else {
            uint8_t z[32] = {0};
            cbor_kv_bstr(e, "hash", z, 32);
        }
        cbor_kv_bool(e, "bootable", has_image);
        cbor_kv_bool(e, "pending", rp2040_slot_is_pending(i) || (i != me && test_armed));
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
    if (ota_slot_active() < 0) {
        return MGMT_ERR_ENOTSUP;
    }
    encode_state(e);
    return 0;
}

static int h_state_write(const smp_req_t *req, cbor_enc_t *e) {
    int me = ota_slot_active();
    if (me < 0) {
        return MGMT_ERR_ENOTSUP;
    }
    bool confirm = false;
    cbor_get_bool(req->payload, req->plen, "confirm", &confirm);
    const uint8_t *hash;
    size_t hlen;
    bool have_hash = cbor_get_bstr(req->payload, req->plen, "hash", &hash, &hlen) && hlen == 32;

    if (confirm) {
        if (have_hash && !hash_names_slot(me, hash)) {
            if (hash_names_slot(me ^ 1, hash)) {
                return SMP_GERR(IMG_ERR_IMAGE_SETTING_TEST_TO_ACTIVE_DENIED);
            }
            return SMP_GERR(IMG_ERR_HASH_NOT_FOUND);
        }
        if (ota_buy_pending() && ota_buy() != 0) {
            return SMP_GERR(IMG_ERR_IMAGE_CONFIRMATION_DENIED);
        }
    } else {
        if (!have_hash) {
            return MGMT_ERR_EINVAL;
        }
        if (!hash_names_slot(me ^ 1, hash)) {
            return SMP_GERR(IMG_ERR_HASH_NOT_FOUND);
        }
        uint16_t ma, mi;
        if (!ota_slot_version(me ^ 1, &ma, &mi)) {
            return SMP_GERR(IMG_ERR_NO_IMAGE);
        }
        test_armed = true;
        printf("ota: slot %d armed for test on the next reset\n", me ^ 1);
    }
    encode_state(e);
    return 0;
}

static int h_upload(const smp_req_t *req, cbor_enc_t *e) {
    int me = ota_slot_active();
    if (me < 0) {
        return MGMT_ERR_ENOTSUP;
    }
    uint64_t off = 0, len = 0;
    if (!cbor_get_uint(req->payload, req->plen, "off", &off)) {
        return MGMT_ERR_EINVAL;
    }
    const uint8_t *data = NULL;
    size_t dlen = 0;
    cbor_get_bstr(req->payload, req->plen, "data", &data, &dlen);
    const uint8_t *sha = NULL;
    size_t slen = 0;
    bool have_sha = cbor_get_bstr(req->payload, req->plen, "sha", &sha, &slen) && slen == 32;

    if (off == 0) {
        if (!cbor_get_uint(req->payload, req->plen, "len", &len) || len <= SIG_LEN) {
            return SMP_GERR(IMG_ERR_INVALID_LENGTH);
        }
        uint32_t image_len = (uint32_t)len - SIG_LEN;
        if (image_len < 0x108u) {
            return SMP_GERR(IMG_ERR_INVALID_LENGTH);
        }
        if (image_len > RP2040_IMAGE_MAX) {
            return SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE);
        }
        if (up.active && have_sha && up.have_file_sha && memcmp(sha, up.file_sha, 32) == 0 && up.len == (uint32_t)len) {
            cbor_kv_uint(e, "off", up.off);
            return 0;
        }
        int target = me ^ 1;
        watchdog_update();
        if (rp2040_slot_erase_trailer(target) != 0 || ota_slot_erase_sector(target, 0) != 0) {
            return SMP_GERR(IMG_ERR_FLASH_ERASE_FAILED);
        }
        memset(&up, 0, sizeof up);
        up.active = true;
        up.target = target;
        up.len = (uint32_t)len;
        up.erased = 1; /* sector 0 is already erased */
        if (have_sha) {
            memcpy(up.file_sha, sha, 32);
            up.have_file_sha = true;
        }
        sha256_init(&up.img_sha);
        sha256_init(&up.file_ctx);
        up.started_ms = to_ms_since_boot(get_absolute_time());
        test_armed = false;
        slot_hash_ok[up.target] = false;
        printf("ota: upload of %lu bytes into slot %d begins\n", (unsigned long)len, up.target);
    } else if (!up.active) {
        return SMP_GERR(IMG_ERR_FLASH_CONTEXT_NOT_SET);
    } else if (off != up.off) {
        cbor_kv_uint(e, "off", up.off);
        return 0;
    }

    if (dlen && data) {
        if (up.off + dlen > up.len) {
            invalidate(up.target);
            return SMP_GERR(IMG_ERR_INVALID_IMAGE_DATA_OVERRUN);
        }
        uint32_t image_len = up.len - SIG_LEN;
        sha256_update(&up.file_ctx, data, dlen);
        size_t img_part = 0;
        if (up.off < image_len) {
            img_part = (up.off + dlen <= image_len) ? dlen : (size_t)(image_len - up.off);
        }
        if (img_part) {
            sha256_update(&up.img_sha, data, img_part);
            int rc = write_bytes(data, img_part);
            if (rc) {
                invalidate(up.target);
                return rc;
            }
        }
        if (dlen > img_part) {
            size_t sig_off = (size_t)(up.off + img_part - image_len);
            memcpy(up.sig + sig_off, data + img_part, dlen - img_part);
        }
        up.off += (uint32_t)dlen;
        if ((up.off >> 17) != ((up.off - (uint32_t)dlen) >> 17)) {
            printf("ota: %lu/%lu bytes\n", (unsigned long)up.off, (unsigned long)up.len);
        }
    }

    if (up.off >= up.len && up.active) {
        if (flush_page() != 0) {
            invalidate(up.target);
            return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
        }
        uint8_t digest[32];
        sha256_final(&up.img_sha, digest);
        uint32_t image_len = up.len - SIG_LEN;
        watchdog_update();
        if (uECC_verify(OTA_PUBKEY, digest, up.sig) != 1) {
            invalidate(up.target);
            printf("ota: signature REJECTED; slot %d invalidated\n", up.target);
            return SMP_GERR(IMG_ERR_INVALID_HASH);
        }
        const uint8_t *b = ota_slot_bytes(up.target);
        uint32_t sp, reset;
        memcpy(&sp, b + 0x100, 4);
        memcpy(&reset, b + 0x104, 4);
        if (!b || !rp2040_sp_ok(sp) ||
            !rp2040_reset_in_slot(reset, rp2040_slot_off(up.target), image_len)) {
            printf("ota: image is linked for the wrong slot\n");
            invalidate(up.target);
            return SMP_GERR(IMG_ERR_INVALID_IMAGE_VECTOR_TABLE);
        }
        uint16_t maj = 0, min = 0;
        if (!rp2040_find_ver(b, image_len, &maj, &min)) {
            invalidate(up.target);
            return SMP_GERR(IMG_ERR_VERSION_GET_FAILED);
        }
        if (!rp2040_ver_newer(maj, min, btgw_rp2040_ver.major, btgw_rp2040_ver.minor)) {
            char v_new[32], v_cur[32];
            fmt_rp2040_ver(maj, min, v_new, sizeof v_new);
            fmt_rp2040_ver(btgw_rp2040_ver.major, btgw_rp2040_ver.minor, v_cur, sizeof v_cur);
            printf("ota: image %s is not newer than %s\n", v_new, v_cur);
            invalidate(up.target);
            return SMP_GERR(IMG_ERR_CURRENT_VERSION_IS_NEWER);
        }
        rp2040_trailer_t tr;
        memset(&tr, 0, sizeof tr);
        tr.major = maj;
        tr.minor = min;
        tr.image_len = image_len;
        memcpy(tr.sha256, digest, 32);
        memcpy(tr.sig, up.sig, 64);
        rp2040_trailer_seal(&tr);
        if (rp2040_slot_write_trailer(up.target, &tr) != 0) {
            invalidate(up.target);
            return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
        }
        slot_rec_t r;
        sha256_final(&up.file_ctx, r.file);
        memcpy(r.img, digest, 32);
        memcpy(r.body, digest, 32); /* buy does not rewrite the image */
        r.img_len = image_len;
        save_rec(up.target, &r);
        char v_new[32];
        fmt_rp2040_ver(maj, min, v_new, sizeof v_new);
        printf("ota: slot %d holds a verified image v%s (%lu bytes in %lu ms)\n",
               up.target, v_new, (unsigned long)up.len,
               (unsigned long)(to_ms_since_boot(get_absolute_time()) - up.started_ms));
        up.active = false;
    }
    cbor_kv_uint(e, "off", up.off);
    return 0;
}

static int h_erase(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    (void)e;
    int me = ota_slot_active();
    if (me < 0) {
        return MGMT_ERR_ENOTSUP;
    }
    test_armed = false;
    int other = me ^ 1;
    up.active = false;
    slot_hash_ok[other] = false;
    if (ota_slot_erase_sector(other, 0) != 0 || rp2040_slot_erase_trailer(other) != 0) {
        return SMP_GERR(IMG_ERR_FLASH_ERASE_FAILED);
    }
    return 0;
}

static int h_slot_info(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    if (ota_slot_active() < 0) {
        return MGMT_ERR_ENOTSUP;
    }
    cbor_tstr(e, "images");
    cbor_array_open(e);
    cbor_map_open(e);
    cbor_kv_uint(e, "image", 0);
    cbor_tstr(e, "slots");
    cbor_array_open(e);
    for (int i = 0; i < 2; i++) {
        ota_part_t p;
        ota_slot_get(i, &p);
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

bool img_mgmt_test_armed(void) { return test_armed; }

bool img_mgmt_upload_active(uint32_t *off, uint32_t *len) {
    if (off) {
        *off = up.off;
    }
    if (len) {
        *len = up.len;
    }
    return up.active;
}

int img_mgmt_slot_check(int which) {
    static bool loaded;
    if (!loaded) {
        load_hashes();
        loaded = true;
    }
    if (which < 0 || which > 1 || !slot_hash_ok[which]) {
        return -1;
    }
    const uint8_t *b = ota_slot_bytes(which);
    if (!b || slot_rec[which].img_len > RP2040_IMAGE_MAX) {
        return -1;
    }
    uint8_t d[32];
    sha256(b, slot_rec[which].img_len, d);
    return memcmp(d, slot_rec[which].img, 32) == 0 ? 0 : 1;
}

bool img_mgmt_slot_file_hash(int which, uint8_t out[32]) {
    static bool loaded;
    if (!loaded) {
        load_hashes();
        loaded = true;
    }
    if (which < 0 || which > 1 || !slot_hash_ok[which]) {
        return false;
    }
    memcpy(out, slot_rec[which].file, 32);
    return true;
}

const smp_cmd_t smp_img_cmds[] = {
    { SMP_GROUP_IMAGE, 0, false, h_state_read },
    { SMP_GROUP_IMAGE, 0, true,  h_state_write },
    { SMP_GROUP_IMAGE, 1, true,  h_upload },
    { SMP_GROUP_IMAGE, 5, true,  h_erase },
    { SMP_GROUP_IMAGE, 6, false, h_slot_info },
    { 0, 0, false, NULL },
};

/*
 * MCUmgr image group on ESP32-C5 / ESP32-C6.
 *
 * Accepts four upload formats seamlessly at offset 0:
 *   1. Legacy raw signed image:          app.bin || sig(64)
 *   2. Raw BTGD sparse-extent delta:     BTGD header + opcodes
 *   3. MCUboot-wrapped full image:       MCUboot hdr(32) || app.bin || sig(64) || TLV(SHA256)
 *   4. MCUboot-wrapped BTGD delta:       MCUboot hdr(32) || BTGD delta || TLV(SHA256)
 *
 * Formats 3 & 4 allow unmodified nRF Connect / Device Manager apps to upload,
 * test, reset, and confirm both full and delta firmware images directly.
 * Every image (full or reconstructed delta) is verified with ECDSA P-256
 * against OTA_PUBKEY before esp_ota_end() / save_rec() makes it armable.
 */
#include "img_mgmt.h"
#include "ota_pkg_esp.h"
#include "ota/smp.h"
#include "ota/delta.h"
#include "ota/ota_pubkey.h"
#include "crypto/sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_format.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "psa/crypto.h"

#define SIG_LEN 64

enum {
    IMG_ERR_NO_IMAGE = 3,
    IMG_ERR_INVALID_TLV = 5,
    IMG_ERR_HASH_NOT_FOUND = 8,
    IMG_ERR_FLASH_WRITE_FAILED = 12,
    IMG_ERR_FLASH_CONTEXT_NOT_SET = 17,
    IMG_ERR_INVALID_LENGTH = 21,
    IMG_ERR_INVALID_IMAGE_HEADER = 22,
    IMG_ERR_INVALID_IMAGE_HEADER_MAGIC = 23,
    IMG_ERR_INVALID_HASH = 24,
    IMG_ERR_CURRENT_VERSION_IS_NEWER = 27,
    IMG_ERR_IMAGE_ALREADY_PENDING = 28,
    IMG_ERR_INVALID_IMAGE_TOO_LARGE = 30,
    IMG_ERR_INVALID_IMAGE_DATA_OVERRUN = 31,
    IMG_ERR_IMAGE_CONFIRMATION_DENIED = 32,
    IMG_ERR_IMAGE_SETTING_TEST_TO_ACTIVE_DENIED = 33,
};

static const char *TAG = "ota";

/* NVS record per slot. First 36 bytes match the legacy layout (file[32] +
 * img_len) so records written by older firmware load cleanly without migration. */
typedef struct {
    uint8_t  file[32];    /* reported in image state-read (MCUboot TLV sha or raw file sha) */
    uint32_t img_len;     /* raw app image byte length */
    uint8_t  canon[32];   /* canonical SHA-256(app.bin || sig) */
    uint8_t  img[32];     /* SHA-256(app.bin) -- base_sha256 for future deltas */
} slot_rec_t;

#define LEGACY_REC_SIZE 36u

static struct {
    bool active;
    bool http_stream;
    bool ota_begun;
    esp_ota_handle_t handle;
    const esp_partition_t *part;
    const esp_partition_t *base_part;
    int target;
    uint32_t len;            /* total upload size (outer file) */
    uint32_t off;            /* outer bytes accepted so far */
    uint8_t file_sha[32];    /* client's upload identity for resume */
    bool have_file_sha;
    uint8_t start_seq;       /* SMP seq of chunk 0 for duplicate off=0 guard */
    uint32_t started_ms;

    /* Buffered 4 KB sector-aligned SPI flash I/O (heap-allocated while active). */
    uint8_t *wr_buf;
    size_t wr_cap;
    size_t wr_fill;
    uint8_t *rd_buf;
    size_t rd_cap;
    uint32_t rd_off;
    size_t rd_len;

    /* Outer MCUboot envelope tracking. */
    bool env_decided;
    bool env_wrapped;
    uint8_t env_hdr[MCUBOOT_HDR_SIZE];
    size_t env_hdr_fill;
    uint32_t inner_start;
    uint32_t inner_end;
    uint32_t tlv_start;
    sha256_ctx_t env_sha;
    uint8_t tlv_buf[256];
    size_t tlv_fill;

    /* Inner payload tracking (full signed image, BTGD delta, or .ota.tar). */
    bool inner_decided;
    bool is_pkg;
    bool pkg_has_fw;
    bool pkg_fw_done;
    slot_rec_t pkg_fw_rec;
    uint8_t inner_peek[264];
    size_t inner_peek_fill;
    uint32_t inner_len;

    /* Firmware stream state (standalone inner or fw_flash inside .ota.tar). */
    bool fw_decided;
    bool is_delta;
    uint8_t fw_peek[4];
    size_t fw_peek_fill;
    uint32_t fw_len;
    uint32_t fw_off;
    sha256_ctx_t inner_file_ctx;
    sha256_ctx_t img_sha;
    uint8_t sig[SIG_LEN];
    delta_dec_t dec;
} up;

static bool test_armed;
static bool s_allow_unsigned_next;

static SemaphoreHandle_t s_ota_mu;
static StaticSemaphore_t s_ota_mu_buf;
static portMUX_TYPE s_ota_init_mux = portMUX_INITIALIZER_UNLOCKED;

static void ota_lock(void) {
    if (!s_ota_mu) {
        portENTER_CRITICAL(&s_ota_init_mux);
        if (!s_ota_mu) s_ota_mu = xSemaphoreCreateMutexStatic(&s_ota_mu_buf);
        portEXIT_CRITICAL(&s_ota_init_mux);
    }
    xSemaphoreTake(s_ota_mu, portMAX_DELAY);
}

static void ota_unlock(void) {
    xSemaphoreGive(s_ota_mu);
}

static void disarm_boot_if_target(const esp_partition_t *target, const esp_partition_t *running) {
    test_armed = false;
    if (target && running && esp_ota_get_boot_partition() == target) {
        (void)esp_ota_set_boot_partition(running);
    }
}

static bool is_nonzero32(const uint8_t b[32]) {
    uint8_t acc = 0;
    for (int i = 0; i < 32; i++) acc |= b[i];
    return acc != 0;
}

static int part_slot(const esp_partition_t *p) {
    if (!p) return -1;
    if (p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0) return 0;
    if (p->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_1) return 1;
    return -1;
}

static const esp_partition_t *slot_part(int slot) {
    esp_partition_subtype_t sub = slot == 0 ? ESP_PARTITION_SUBTYPE_APP_OTA_0
                                            : ESP_PARTITION_SUBTYPE_APP_OTA_1;
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP, sub, NULL);
}

static int running_slot(void) {
    return part_slot(esp_ota_get_running_partition());
}

static bool desc_of(int slot, esp_app_desc_t *out) {
    const esp_partition_t *p = slot_part(slot);
    if (!p) return false;
    return esp_ota_get_partition_description(p, out) == ESP_OK;
}

static int ver_cmp(const char *a, const char *b) {
    int ma = 0, mi = 0, mp = 0, ba = 0, bi = 0, bp = 0;
    if (sscanf(a, "%d.%d.%d", &ma, &mi, &mp) != 3) return 0;
    if (sscanf(b, "%d.%d.%d", &ba, &bi, &bp) != 3) return 0;
    if (ma != ba) return ma - ba;
    if (mi != bi) return mi - bi;
    return mp - bp;
}

static bool load_rec(int slot, slot_rec_t *r) {
    memset(r, 0, sizeof *r);
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READONLY, &h) != ESP_OK) return false;
    char key[4] = { 's', (char)('0' + slot), 0, 0 };
    size_t n = sizeof *r;
    esp_err_t e = nvs_get_blob(h, key, r, &n);
    nvs_close(h);
    if (e != ESP_OK) return false;
    if (n == sizeof *r) return true;
    if (n == LEGACY_REC_SIZE) {
        memcpy(r->canon, r->file, 32);
        return true;
    }
    return false;
}

static bool save_rec(int slot, const slot_rec_t *r) {
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READWRITE, &h) != ESP_OK) return false;
    char key[4] = { 's', (char)('0' + slot), 0, 0 };
    esp_err_t e = nvs_set_blob(h, key, r, sizeof *r);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}

static void drop_rec(int slot) {
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READWRITE, &h) != ESP_OK) return;
    char key[4] = { 's', (char)('0' + slot), 0, 0 };
    nvs_erase_key(h, key);
    nvs_commit(h);
    nvs_close(h);
}

static bool hash_names(int slot, const uint8_t *h) {
    slot_rec_t r;
    if (!load_rec(slot, &r)) return false;
    if (memcmp(h, r.file, 32) == 0) return true;
    if (is_nonzero32(r.canon) && memcmp(h, r.canon, 32) == 0) return true;
    if (is_nonzero32(r.img) && memcmp(h, r.img, 32) == 0) return true;
    return false;
}

static bool hash_partition(const esp_partition_t *p, uint32_t len, uint8_t out[32]) {
    if (!p || len > p->size) return false;
    sha256_ctx_t sc;
    sha256_init(&sc);
    uint8_t stack_buf[512];
    uint8_t *heap_buf = malloc(4096);
    uint8_t *buf = heap_buf ? heap_buf : stack_buf;
    size_t cap = heap_buf ? 4096u : sizeof stack_buf;
    uint32_t off = 0;
    bool ok = true;
    while (off < len) {
        size_t chunk = (len - off > cap) ? cap : (len - off);
        if (esp_partition_read(p, off, buf, chunk) != ESP_OK) { ok = false; break; }
        sha256_update(&sc, buf, chunk);
        off += (uint32_t)chunk;
    }
    free(heap_buf);
    if (!ok) return false;
    sha256_final(&sc, out);
    return true;
}

/* Discover the raw app image length & SHA-256 for a slot, even if it was
 * flashed over serial without an NVS record. Caches the result in NVS. */
static bool get_slot_base(int slot, uint32_t *len_out, uint8_t sha_out[32]) {
    slot_rec_t r;
    bool have = load_rec(slot, &r);
    if (have && r.img_len > 0 && is_nonzero32(r.img)) {
        *len_out = r.img_len;
        memcpy(sha_out, r.img, 32);
        return true;
    }
    const esp_partition_t *p = slot_part(slot);
    if (!p) return false;
    uint32_t ilen = have ? r.img_len : 0;
    if (ilen == 0) {
        esp_partition_pos_t pos = { .offset = p->address, .size = p->size };
        esp_image_metadata_t meta;
        memset(&meta, 0, sizeof meta);
        if (esp_image_get_metadata(&pos, &meta) != ESP_OK || meta.image_len == 0)
            return false;
        ilen = meta.image_len;
    }
    uint8_t digest[32];
    if (!hash_partition(p, ilen, digest)) return false;
    r.img_len = ilen;
    memcpy(r.img, digest, 32);
    save_rec(slot, &r);
    *len_out = ilen;
    memcpy(sha_out, digest, 32);
    return true;
}

static bool sig_ok(const uint8_t digest[32], const uint8_t sig[64]) {
    /* Same trailer as the RP2350 image: SHA-256 of the app bytes, then a
     * raw P-256 r||s. ESP-IDF 6 does not export mbedtls/ecdsa.h. */
    uint8_t raw[65] = { 0x04 };
    memcpy(raw + 1, OTA_PUBKEY, 64);
    if (psa_crypto_init() != PSA_SUCCESS) return false;
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    mbedtls_svc_key_id_t key = 0;
    psa_status_t st = psa_import_key(&attr, raw, sizeof raw, &key);
    if (st != PSA_SUCCESS) return false;
    st = psa_verify_hash(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), digest, 32, sig, 64);
    psa_destroy_key(key);
    return st == PSA_SUCCESS;
}

static void alloc_io_buf(uint8_t **buf, size_t *cap) {
    static const size_t sizes[] = { 4096, 2048, 1024 };
    *buf = NULL;
    *cap = 0;
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        uint8_t *p = malloc(sizes[i]);
        if (p) {
            *buf = p;
            *cap = sizes[i];
            return;
        }
    }
}

static void free_io_bufs(void) {
    free(up.wr_buf);
    up.wr_buf = NULL;
    up.wr_cap = 0;
    up.wr_fill = 0;
    free(up.rd_buf);
    up.rd_buf = NULL;
    up.rd_cap = 0;
    up.rd_off = 0;
    up.rd_len = 0;
}

static esp_err_t ota_buf_flush(void) {
    if (!up.wr_buf || up.wr_fill == 0) return ESP_OK;
    esp_err_t err = esp_ota_write(up.handle, up.wr_buf, up.wr_fill);
    up.wr_fill = 0;
    return err;
}

static esp_err_t ota_buf_write(const uint8_t *src, size_t n) {
    if (!n) return ESP_OK;
    if (!up.wr_buf) return esp_ota_write(up.handle, src, n);
    while (n) {
        size_t space = up.wr_cap - up.wr_fill;
        size_t take = n < space ? n : space;
        memcpy(up.wr_buf + up.wr_fill, src, take);
        up.wr_fill += take;
        src += take;
        n -= take;
        if (up.wr_fill == up.wr_cap) {
            esp_err_t err = ota_buf_flush();
            if (err != ESP_OK) return err;
        }
    }
    return ESP_OK;
}

static void abort_upload(void) {
    if (up.is_pkg) {
        up.is_pkg = false;
        ota_pkg_esp_stream_abort();
    }
    free_io_bufs();
    if (up.ota_begun) esp_ota_abort(up.handle);
    up.ota_begun = false;
    up.active = false;
    up.http_stream = false;
    s_allow_unsigned_next = false;
}

static void version_str(int slot, char *dst, size_t cap) {
    esp_app_desc_t d;
    if (!desc_of(slot, &d) || d.version[0] == 0) snprintf(dst, cap, "0.0.0");
    else snprintf(dst, cap, "%s", d.version);
}

static bool pending_verify(void) {
    const esp_partition_t *me = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (!me || esp_ota_get_state_partition(me, &st) != ESP_OK) return false;
    return st == ESP_OTA_IMG_PENDING_VERIFY;
}

bool img_mgmt_verify_sig(const uint8_t digest[32], const uint8_t sig[64]) {
    return sig_ok(digest, sig);
}

bool img_mgmt_pending_verify(void) {
    return pending_verify();
}

int img_mgmt_running_slot(void) {
    return running_slot();
}

bool img_mgmt_get_running_base(uint32_t *len_out, uint8_t sha_out[32]) {
    int me = running_slot();
    if (me < 0 || !len_out || !sha_out) return false;
    return get_slot_base(me, len_out, sha_out);
}

int img_mgmt_confirm(void) {
    if (!pending_verify()) return 0;
    if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) return -1;
    int me = running_slot();
    ESP_LOGI(TAG, "slot %c confirmed", me >= 0 ? "AB"[me] : '-');
    return 0;
}

void img_mgmt_rollback_and_reboot(void) {
    (void)esp_ota_mark_app_invalid_rollback_and_reboot();
    esp_restart();
}

void img_mgmt_stream_set_allow_unsigned(bool allow) {
    ota_lock();
    s_allow_unsigned_next = allow;
    ota_unlock();
}

static void encode_state(cbor_enc_t *e) {
    int me = running_slot();
    cbor_tstr(e, "images");
    cbor_array_open(e);
    for (int i = 0; i < 2; i++) {
        char v[32];
        version_str(i, v, sizeof v);
        esp_app_desc_t d;
        bool bootable = desc_of(i, &d);
        slot_rec_t rec;
        bool have = load_rec(i, &rec);
        cbor_map_open(e);
        cbor_kv_uint(e, "image", 0);
        cbor_kv_uint(e, "slot", (uint64_t)i);
        cbor_kv_tstr(e, "version", v);
        if (have && is_nonzero32(rec.file)) cbor_kv_bstr(e, "hash", rec.file, 32);
        else { uint8_t z[32] = {0}; cbor_kv_bstr(e, "hash", z, 32); }
        cbor_kv_bool(e, "bootable", bootable);
        cbor_kv_bool(e, "pending", i != me && test_armed);
        cbor_kv_bool(e, "confirmed", i == me && !pending_verify());
        cbor_kv_bool(e, "active", i == me);
        cbor_kv_bool(e, "permanent", false);
        cbor_close(e);
    }
    cbor_close(e);
    cbor_kv_uint(e, "splitStatus", 0);
}

static int h_state_read(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    ota_lock();
    if (running_slot() < 0) { ota_unlock(); return MGMT_ERR_ENOTSUP; }
    encode_state(e);
    ota_unlock();
    return 0;
}

static int h_state_write(const smp_req_t *req, cbor_enc_t *e) {
    ota_lock();
    int me = running_slot();
    if (me < 0) { ota_unlock(); return MGMT_ERR_ENOTSUP; }
    bool confirm = false;
    cbor_get_bool(req->payload, req->plen, "confirm", &confirm);
    const uint8_t *hash = NULL;
    size_t hlen = 0;
    bool have_hash = cbor_get_bstr(req->payload, req->plen, "hash", &hash, &hlen) && hlen == 32;

    if (confirm) {
        if (have_hash && !hash_names(me, hash)) {
            int rc = hash_names(me ^ 1, hash)
                ? SMP_GERR(IMG_ERR_IMAGE_SETTING_TEST_TO_ACTIVE_DENIED)
                : SMP_GERR(IMG_ERR_HASH_NOT_FOUND);
            ota_unlock();
            return rc;
        }
        if (ota_pkg_esp_tbyb_active()) {
            int prc = ota_pkg_esp_confirm("mcumgr_udp");
            if (prc != 0) {
                ota_unlock();
                return SMP_GERR(IMG_ERR_IMAGE_CONFIRMATION_DENIED);
            }
        } else if (pending_verify()) {
            if (img_mgmt_confirm() != 0) {
                ota_unlock();
                return SMP_GERR(IMG_ERR_IMAGE_CONFIRMATION_DENIED);
            }
        }
    } else {
        if (!have_hash) { ota_unlock(); return MGMT_ERR_EINVAL; }
        if (!hash_names(me ^ 1, hash)) { ota_unlock(); return SMP_GERR(IMG_ERR_HASH_NOT_FOUND); }
        if (test_armed) { ota_unlock(); return SMP_GERR(IMG_ERR_IMAGE_ALREADY_PENDING); }
        char mine[32], other[32];
        version_str(me, mine, sizeof mine);
        version_str(me ^ 1, other, sizeof other);
        if (ver_cmp(other, mine) <= 0) { ota_unlock(); return SMP_GERR(IMG_ERR_CURRENT_VERSION_IS_NEWER); }
        test_armed = true;
        ESP_LOGI(TAG, "slot %c armed for test on the next reset", "AB"[me ^ 1]);
    }
    encode_state(e);
    ota_unlock();
    return 0;
}

/* Delta decoder callbacks for ESP32 OTA partitions. */
static int esp_delta_on_hdr(void *ctx, const btgd_hdr_t *hdr) {
    (void)ctx;
    if (!(hdr->flags & BTGD_F_HAS_SIG)) return DELTA_ERR_CORRUPT;
    if (hdr->new_len == 0 || hdr->new_len > up.part->size) return DELTA_ERR_SIZE;
    if (hdr->base_len > up.base_part->size) return DELTA_ERR_BASE;

    /* Verify active slot matches base_sha256 BEFORE touching the inactive slot.
     * Fast-path against cached NVS record (active slot is read-only; output is
     * still verified by SHA-256 + ECDSA P-256 at finish). */
    bool base_ok = false;
    slot_rec_t br;
    if (load_rec(running_slot(), &br) && br.img_len == hdr->base_len && is_nonzero32(br.img)) {
        base_ok = (memcmp(br.img, hdr->base_sha256, 32) == 0);
    }
    if (!base_ok) {
        uint8_t base_sha[32];
        if (!hash_partition(up.base_part, hdr->base_len, base_sha)) return DELTA_ERR_IO;
        if (memcmp(base_sha, hdr->base_sha256, 32) != 0) {
            ESP_LOGW(TAG, "delta base_sha256 mismatch (active slot differs)");
            return DELTA_ERR_BASE;
        }
    }
    disarm_boot_if_target(up.part, up.base_part);
    if (esp_ota_begin(up.part, OTA_WITH_SEQUENTIAL_WRITES, &up.handle) != ESP_OK)
        return DELTA_ERR_IO;
    up.ota_begun = true;
    alloc_io_buf(&up.wr_buf, &up.wr_cap);
    alloc_io_buf(&up.rd_buf, &up.rd_cap);
    drop_rec(up.target);
    ESP_LOGI(TAG, "delta %u -> %u bytes into slot %c (base verified, buf=%u/%u)",
             (unsigned)hdr->base_len, (unsigned)hdr->new_len, "AB"[up.target],
             (unsigned)up.rd_cap, (unsigned)up.wr_cap);
    return DELTA_OK;
}

static int esp_delta_read_base(void *ctx, uint32_t off, uint8_t *dst, size_t n) {
    (void)ctx;
    if (!n) return 0;
    if (off > up.base_part->size || n > up.base_part->size - off) return -1;
    if (!up.rd_buf) {
        return esp_partition_read(up.base_part, off, dst, n) == ESP_OK ? 0 : -1;
    }
    while (n) {
        if (up.rd_len && off >= up.rd_off && off < up.rd_off + up.rd_len) {
            size_t avail = (up.rd_off + up.rd_len) - off;
            size_t take = n < avail ? n : avail;
            memcpy(dst, up.rd_buf + (off - up.rd_off), take);
            off += (uint32_t)take;
            dst += take;
            n -= take;
        } else {
            uint32_t blk = off & ~(uint32_t)(up.rd_cap - 1u);
            size_t rlen = up.base_part->size - blk;
            if (rlen > up.rd_cap) rlen = up.rd_cap;
            if (esp_partition_read(up.base_part, blk, up.rd_buf, rlen) != ESP_OK) {
                up.rd_len = 0;
                return -1;
            }
            up.rd_off = blk;
            up.rd_len = rlen;
        }
    }
    return 0;
}

static int esp_delta_write_out(void *ctx, const uint8_t *src, size_t n) {
    (void)ctx;
    return ota_buf_write(src, n) == ESP_OK ? 0 : -1;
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

static int feed_full_fw(const uint8_t *p, size_t n) {
    uint32_t img_len = up.fw_len - SIG_LEN;
    size_t img_part = 0;
    if (up.fw_off < img_len)
        img_part = (up.fw_off + n <= img_len) ? n : (img_len - up.fw_off);
    if (img_part) {
        sha256_update(&up.img_sha, p, img_part);
        if (ota_buf_write(p, img_part) != ESP_OK)
            return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    }
    if (n > img_part) {
        size_t sig_off = up.fw_off + img_part - img_len;
        memcpy(up.sig + sig_off, p + img_part, n - img_part);
    }
    up.fw_off += (uint32_t)n;
    return 0;
}

static void fw_stream_reset(uint32_t fw_len) {
    up.fw_decided = false;
    up.is_delta = false;
    up.fw_peek_fill = 0;
    up.fw_len = fw_len;
    up.fw_off = 0;
    sha256_init(&up.img_sha);
    sha256_init(&up.inner_file_ctx);
    memset(up.sig, 0, sizeof up.sig);
}

static int feed_fw_stream(const uint8_t *p, size_t n) {
    if (!n) return 0;
    sha256_update(&up.inner_file_ctx, p, n);
    if (!up.fw_decided) {
        size_t need = 4 - up.fw_peek_fill;
        size_t take = n < need ? n : need;
        memcpy(up.fw_peek + up.fw_peek_fill, p, take);
        up.fw_peek_fill += take;
        p += take;
        n -= take;
        if (up.fw_peek_fill < 4) return 0;

        up.fw_decided = true;
        if (btgd_is_magic(up.fw_peek)) {
            up.is_delta = true;
            delta_init(&up.dec, esp_delta_on_hdr, esp_delta_read_base, esp_delta_write_out, NULL);
            int rc = delta_feed(&up.dec, up.fw_peek, 4);
            if (rc != DELTA_OK) return map_delta_err(rc);
        } else {
            up.is_delta = false;
            if (up.fw_len <= SIG_LEN) return SMP_GERR(IMG_ERR_INVALID_LENGTH);
            if (up.fw_len - SIG_LEN > up.part->size) return SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE);
            if (up.fw_peek[0] != ESP_IMAGE_HEADER_MAGIC)
                return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER_MAGIC);
            disarm_boot_if_target(up.part, up.base_part);
            if (esp_ota_begin(up.part, OTA_WITH_SEQUENTIAL_WRITES, &up.handle) != ESP_OK)
                return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
            up.ota_begun = true;
            alloc_io_buf(&up.wr_buf, &up.wr_cap);
            drop_rec(up.target);
            int rc = feed_full_fw(up.fw_peek, 4);
            if (rc != 0) return rc;
        }
    }
    if (!n) return 0;
    if (up.is_delta) {
        int rc = delta_feed(&up.dec, p, n);
        return rc == DELTA_OK ? 0 : map_delta_err(rc);
    }
    return feed_full_fw(p, n);
}

static int verify_and_end_fw(slot_rec_t *rec) {
    if (!up.fw_decided || !up.ota_begun) {
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
    }
    memset(rec, 0, sizeof *rec);
    if (up.is_delta) {
        int rc = delta_finish(&up.dec);
        if (rc != DELTA_OK) {
            ESP_LOGW(TAG, "delta finish failed (%d)", rc);
            return map_delta_err(rc);
        }
        if (!sig_ok(up.dec.hdr.new_sha256, up.dec.hdr.sig)) {
            ESP_LOGW(TAG, "delta signature rejected");
            return SMP_GERR(IMG_ERR_INVALID_HASH);
        }
        memcpy(rec->img, up.dec.hdr.new_sha256, 32);
        memcpy(rec->canon, up.dec.hdr.new_file_sha256, 32);
        rec->img_len = up.dec.hdr.new_len;
    } else {
        uint8_t digest[32];
        sha256_final(&up.img_sha, digest);
        if (!sig_ok(digest, up.sig)) {
            ESP_LOGW(TAG, "signature rejected");
            return SMP_GERR(IMG_ERR_INVALID_HASH);
        }
        memcpy(rec->img, digest, 32);
        sha256_final(&up.inner_file_ctx, rec->canon);
        rec->img_len = up.fw_len - SIG_LEN;
    }
    if (ota_buf_flush() != ESP_OK) {
        return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    }
    free_io_bufs();
    esp_err_t end_err = esp_ota_end(up.handle);
    up.ota_begun = false;
    if (end_err != ESP_OK) {
        return end_err == ESP_ERR_OTA_VALIDATE_FAILED
            ? SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER)
            : SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    }
    esp_app_desc_t desc;
    if (!desc_of(up.target, &desc)) {
        ESP_LOGW(TAG, "slot %c app desc invalid", "AB"[up.target]);
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
    }
    return 0;
}

static int map_pkg_err(int prc) {
    switch (prc) {
    case OTA_PKG_ERR_SIG:
    case OTA_PKG_ERR_HASH:
    case OTA_PKG_ERR_BASE_FW:
    case OTA_PKG_ERR_BASE_FILE:
        return SMP_GERR(IMG_ERR_INVALID_HASH);
    case OTA_PKG_ERR_NOSPC:
    case OTA_PKG_ERR_IO:
    case OTA_PKG_ERR_FW:
        return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    default:
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
    }
}

static int pkg_fw_begin_cb(void *ctx, uint32_t payload_size, ota_step_enc_t enc,
                           const uint8_t *base_sha256, const uint8_t *target_sha256,
                           uint32_t target_size) {
    (void)ctx; (void)enc; (void)base_sha256; (void)target_sha256; (void)target_size;
    up.pkg_has_fw = true;
    up.pkg_fw_done = false;
    fw_stream_reset(payload_size);
    return 0;
}

static int pkg_fw_write_cb(void *ctx, const uint8_t *data, size_t len) {
    (void)ctx;
    return feed_fw_stream(data, len) == 0 ? 0 : -1;
}

static int pkg_fw_finish_cb(void *ctx, uint8_t out_hash[32]) {
    (void)ctx;
    if (verify_and_end_fw(&up.pkg_fw_rec) != 0) return -1;
    up.pkg_fw_done = true;
    if (out_hash) memcpy(out_hash, up.pkg_fw_rec.canon, 32);
    return 0;
}

static void pkg_fw_abort_cb(void *ctx) {
    (void)ctx;
    free_io_bufs();
    if (up.ota_begun) {
        esp_ota_abort(up.handle);
        up.ota_begun = false;
    }
    up.pkg_has_fw = false;
    up.pkg_fw_done = false;
}

static int pkg_running_fw_sha256_cb(void *ctx, uint8_t out_sha256[32]) {
    (void)ctx;
    uint32_t blen = 0;
    return img_mgmt_get_running_base(&blen, out_sha256) ? 0 : -1;
}

static int feed_inner(const uint8_t *p, size_t n) {
    if (!n) return 0;
    if (!up.inner_decided) {
        size_t target_peek = 4u;
        if (up.inner_peek_fill >= 4u) {
            if (!btgd_is_magic(up.inner_peek) &&
                up.inner_peek[0] != ESP_IMAGE_HEADER_MAGIC &&
                up.inner_len >= 512u) {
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
                if (btgd_is_magic(up.inner_peek) ||
                    up.inner_peek[0] == ESP_IMAGE_HEADER_MAGIC ||
                    up.inner_len < 512u) {
                    up.inner_decided = true;
                    up.is_pkg = false;
                    fw_stream_reset(up.inner_len);
                    int rc = feed_fw_stream(up.inner_peek, 4u);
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
                    int prc = ota_pkg_esp_stream_begin(&fwh, s_allow_unsigned_next, true, true);
                    s_allow_unsigned_next = false;
                    if (prc != OTA_PKG_OK) return map_pkg_err(prc);
                    prc = ota_pkg_esp_stream_feed(up.inner_peek, up.inner_peek_fill);
                    if (prc != OTA_PKG_OK) return map_pkg_err(prc);
                } else {
                    up.is_pkg = false;
                    fw_stream_reset(up.inner_len);
                    int rc = feed_fw_stream(up.inner_peek, up.inner_peek_fill);
                    if (rc != 0) return rc;
                }
            }
        }
    }
    if (!n) return 0;
    if (up.is_pkg) {
        int prc = ota_pkg_esp_stream_feed(p, n);
        return prc == OTA_PKG_OK ? 0 : map_pkg_err(prc);
    }
    return feed_fw_stream(p, n);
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

static void stream_init_locked(const esp_partition_t *dest, const esp_partition_t *base,
                               int target, uint32_t total_len, const uint8_t *opt_sha32,
                               uint8_t start_seq, bool http_stream) {
    memset(&up, 0, sizeof up);
    up.active = true;
    up.http_stream = http_stream;
    up.part = dest;
    up.base_part = base;
    up.target = target;
    up.len = total_len;
    up.start_seq = start_seq;
    up.started_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (opt_sha32) {
        memcpy(up.file_sha, opt_sha32, 32);
        up.have_file_sha = true;
    }
    sha256_init(&up.img_sha);
    sha256_init(&up.inner_file_ctx);
    sha256_init(&up.env_sha);
    ota_pkg_esp_clear_last_info();
}

static int stream_feed_locked(const uint8_t *data, size_t dlen) {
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
    return 0;
}

static int stream_finish_locked(uint8_t out_hash[32]) {
    if (!up.active) return SMP_GERR(IMG_ERR_FLASH_CONTEXT_NOT_SET);
    if (up.off < up.len || !up.env_decided || !up.inner_decided) {
        abort_upload();
        return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
    }

    uint8_t env_tlv_sha[32];
    if (up.env_wrapped) {
        uint8_t env_digest[32];
        if (!mcuboot_find_sha256_tlv(up.tlv_buf, up.tlv_fill, env_tlv_sha)) {
            abort_upload();
            return SMP_GERR(IMG_ERR_INVALID_TLV);
        }
        sha256_final(&up.env_sha, env_digest);
        if (memcmp(env_digest, env_tlv_sha, 32) != 0) {
            abort_upload();
            ESP_LOGW(TAG, "mcuboot TLV sha256 mismatch");
            return SMP_GERR(IMG_ERR_INVALID_HASH);
        }
    }

    if (up.is_pkg) {
        ota_pkg_result_t res;
        memset(&res, 0, sizeof res);
        int prc = ota_pkg_esp_stream_finish(&res);
        up.is_pkg = false;
        if (prc != OTA_PKG_OK) {
            abort_upload();
            return map_pkg_err(prc);
        }
        uint8_t file_h[32];
        if (up.env_wrapped) memcpy(file_h, env_tlv_sha, 32);
        else memcpy(file_h, res.manifest_sha256, 32);

        if (res.has_fw_flash) {
            if (!up.pkg_fw_done) {
                abort_upload();
                return SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER);
            }
            if (up.env_wrapped) memcpy(up.pkg_fw_rec.file, env_tlv_sha, 32);
            else memcpy(up.pkg_fw_rec.file, up.pkg_fw_rec.canon, 32);
            memcpy(file_h, up.pkg_fw_rec.file, 32);
            if (!save_rec(up.target, &up.pkg_fw_rec)) {
                abort_upload();
                return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
            }
        }
        if (out_hash) memcpy(out_hash, file_h, 32);
        up.active = false;
        up.http_stream = false;
        uint32_t elapsed_ms = (uint32_t)(esp_timer_get_time() / 1000) - up.started_ms;
        ESP_LOGI(TAG, "pkg %s ok (fw=%d files=%lu %u ms)",
                 res.pkg_id, (int)res.has_fw_flash,
                 (unsigned long)res.verified_count, (unsigned)elapsed_ms);
        return 0;
    }

    slot_rec_t rec;
    int vrc = verify_and_end_fw(&rec);
    if (vrc != 0) {
        abort_upload();
        return vrc;
    }

    if (up.env_wrapped) {
        memcpy(rec.file, env_tlv_sha, 32);
    } else if (up.is_delta) {
        sha256_final(&up.inner_file_ctx, rec.file);
    } else {
        memcpy(rec.file, rec.canon, 32);
    }

    up.active = false;
    up.http_stream = false;
    if (!save_rec(up.target, &rec)) return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    if (out_hash) memcpy(out_hash, rec.file, 32);
    esp_app_desc_t desc;
    memset(&desc, 0, sizeof desc);
    (void)desc_of(up.target, &desc);
    uint32_t elapsed_ms = (uint32_t)(esp_timer_get_time() / 1000) - up.started_ms;
    ESP_LOGI(TAG, "slot %c holds verified %s%s image %s (%u B in %u ms)",
             "AB"[up.target], up.env_wrapped ? "mcuboot+" : "",
             up.is_delta ? "delta" : "full",
             desc.version[0] ? desc.version : "0.0.0",
             (unsigned)rec.img_len, (unsigned)elapsed_ms);
    return 0;
}

int img_mgmt_stream_begin(uint32_t total_len, const uint8_t *opt_sha32) {
    ota_lock();
    int me = running_slot();
    if (me < 0) { ota_unlock(); return MGMT_ERR_ENOTSUP; }
    const esp_partition_t *dest = slot_part(me ^ 1);
    const esp_partition_t *base = slot_part(me);
    if (!dest || !base) { ota_unlock(); return MGMT_ERR_ENOTSUP; }
    if (up.active) { ota_unlock(); return MGMT_ERR_EBUSY; }
    if (total_len <= SIG_LEN) { ota_unlock(); return SMP_GERR(IMG_ERR_INVALID_LENGTH); }
    if (total_len > dest->size + 512u * 1024u) { ota_unlock(); return SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE); }
    stream_init_locked(dest, base, me ^ 1, total_len, opt_sha32, 0, true);
    ESP_LOGI(TAG, "http stream upload of %u bytes into slot %c", (unsigned)total_len, "AB"[up.target]);
    ota_unlock();
    return 0;
}

int img_mgmt_stream_feed(const uint8_t *data, size_t len) {
    ota_lock();
    int rc = stream_feed_locked(data, len);
    ota_unlock();
    return rc;
}

int img_mgmt_stream_finish(uint8_t out_hash[32]) {
    ota_lock();
    int rc = stream_finish_locked(out_hash);
    ota_unlock();
    return rc;
}

void img_mgmt_stream_abort(void) {
    ota_lock();
    abort_upload();
    ota_unlock();
}

int img_mgmt_arm_inactive(void) {
    ota_lock();
    int me = running_slot();
    if (me < 0) { ota_unlock(); return MGMT_ERR_ENOTSUP; }
    int other = me ^ 1;
    const esp_partition_t *p = slot_part(other);
    esp_app_desc_t d;
    if (!p || !desc_of(other, &d)) { ota_unlock(); return SMP_GERR(IMG_ERR_NO_IMAGE); }
    if (esp_ota_set_boot_partition(p) != ESP_OK) {
        ESP_LOGE(TAG, "arm slot %c failed", "AB"[other]);
        ota_unlock();
        return SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED);
    }
    test_armed = true;
    ESP_LOGI(TAG, "slot %c armed for test boot (%s)", "AB"[other],
             d.version[0] ? d.version : "0.0.0");
    ota_unlock();
    return 0;
}

const char *img_mgmt_err_str(int rc, int *http_status) {
    int st = 400;
    const char *msg = "ota failed";
    switch (rc) {
    case MGMT_ERR_EBUSY:
        st = 409;
        msg = "ota upload already in progress";
        break;
    case MGMT_ERR_ENOTSUP:
        st = 500;
        msg = "ota not supported";
        break;
    case SMP_GERR(IMG_ERR_INVALID_LENGTH):
    case SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE):
    case SMP_GERR(IMG_ERR_INVALID_IMAGE_DATA_OVERRUN):
        st = 400;
        msg = "invalid image size";
        break;
    case SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER):
    case SMP_GERR(IMG_ERR_INVALID_IMAGE_HEADER_MAGIC):
    case SMP_GERR(IMG_ERR_INVALID_TLV):
        st = 400;
        msg = "invalid image header";
        break;
    case SMP_GERR(IMG_ERR_INVALID_HASH):
        st = 400;
        msg = "invalid signature or hash";
        break;
    case SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED):
        st = 500;
        msg = "flash write failed";
        break;
    case SMP_GERR(IMG_ERR_NO_IMAGE):
        st = 400;
        msg = "no valid image in inactive slot";
        break;
    default:
        break;
    }
    if (http_status) *http_status = st;
    return msg;
}

static int h_upload(const smp_req_t *req, cbor_enc_t *e) {
    ota_lock();
    int me = running_slot();
    if (me < 0) { ota_unlock(); return MGMT_ERR_ENOTSUP; }
    uint64_t off = 0, len = 0;
    if (!cbor_get_uint(req->payload, req->plen, "off", &off)) { ota_unlock(); return MGMT_ERR_EINVAL; }
    const uint8_t *data = NULL;
    size_t dlen = 0;
    cbor_get_bstr(req->payload, req->plen, "data", &data, &dlen);
    const uint8_t *sha = NULL;
    size_t slen = 0;
    bool have_sha = cbor_get_bstr(req->payload, req->plen, "sha", &sha, &slen) && slen == 32;
    const esp_partition_t *dest = slot_part(me ^ 1);
    const esp_partition_t *base = slot_part(me);
    if (!dest || !base) { ota_unlock(); return MGMT_ERR_ENOTSUP; }
    if (up.active && up.http_stream) { ota_unlock(); return MGMT_ERR_EBUSY; }

    if (off == 0) {
        if (!cbor_get_uint(req->payload, req->plen, "len", &len) || len <= SIG_LEN) {
            ota_unlock();
            return SMP_GERR(IMG_ERR_INVALID_LENGTH);
        }
        if (len > dest->size + 512u * 1024u) {
            ota_unlock();
            return SMP_GERR(IMG_ERR_INVALID_IMAGE_TOO_LARGE);
        }
        if (up.active && up.len == len &&
            ((have_sha && up.have_file_sha && memcmp(sha, up.file_sha, 32) == 0) ||
             (!have_sha && up.off > 0 && up.off == dlen && req->seq == up.start_seq))) {
            cbor_kv_uint(e, "off", up.off);
            ota_unlock();
            return 0;
        }
        abort_upload();
        stream_init_locked(dest, base, me ^ 1, (uint32_t)len, have_sha ? sha : NULL, req->seq, false);
        ESP_LOGI(TAG, "upload of %u bytes into slot %c", (unsigned)len, "AB"[up.target]);
    } else if (!up.active) {
        ota_unlock();
        return SMP_GERR(IMG_ERR_FLASH_CONTEXT_NOT_SET);
    } else if (off != up.off) {
        cbor_kv_uint(e, "off", up.off);
        ota_unlock();
        return 0;
    }

    if (dlen && data) {
        int rc = stream_feed_locked(data, dlen);
        if (rc != 0) { ota_unlock(); return rc; }
    }

    if (up.off >= up.len) {
        int rc = stream_finish_locked(NULL);
        if (rc != 0) { ota_unlock(); return rc; }
    }
    cbor_kv_uint(e, "off", up.off);
    ota_unlock();
    return 0;
}

static int h_erase(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    (void)e;
    ota_lock();
    int me = running_slot();
    if (me < 0) { ota_unlock(); return MGMT_ERR_ENOTSUP; }
    if (up.active && up.http_stream) { ota_unlock(); return MGMT_ERR_EBUSY; }
    abort_upload();
    const esp_partition_t *p = slot_part(me ^ 1);
    disarm_boot_if_target(p, slot_part(me));
    drop_rec(me ^ 1);
    int rc = (!p || esp_partition_erase_range(p, 0, 4096) != ESP_OK)
        ? SMP_GERR(IMG_ERR_FLASH_WRITE_FAILED) : 0;
    ota_unlock();
    return rc;
}

static int h_slot_info(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    if (running_slot() < 0) return MGMT_ERR_ENOTSUP;
    cbor_tstr(e, "images");
    cbor_array_open(e);
    cbor_map_open(e);
    cbor_kv_uint(e, "image", 0);
    cbor_tstr(e, "slots");
    cbor_array_open(e);
    for (int i = 0; i < 2; i++) {
        const esp_partition_t *p = slot_part(i);
        cbor_map_open(e);
        cbor_kv_uint(e, "slot", (uint64_t)i);
        cbor_kv_uint(e, "size", p ? p->size : 0);
        cbor_kv_uint(e, "upload_image_id", 0);
        cbor_close(e);
    }
    cbor_close(e);
    cbor_kv_uint(e, "max_image_size", 0);
    cbor_close(e);
    cbor_close(e);
    return 0;
}

/* Group 1, ID 7 (read): delta capability & active-slot base image identity.
 * Older firmware without delta support returns MGMT_ERR_ENOTSUP, allowing host
 * tooling to automatically fall back to legacy full uploads. */
static int h_delta_info(const smp_req_t *req, cbor_enc_t *e) {
    (void)req;
    int me = running_slot();
    if (me < 0) return MGMT_ERR_ENOTSUP;
    uint32_t blen = 0;
    uint8_t bsha[32];
    if (!get_slot_base(me, &blen, bsha)) return SMP_GERR(IMG_ERR_NO_IMAGE);
    char v[32];
    version_str(me, v, sizeof v);
    cbor_kv_uint(e, "proto", BTGD_VERSION);
    cbor_kv_uint(e, "slot", (uint64_t)me);
    cbor_kv_uint(e, "len", blen);
    cbor_kv_bstr(e, "sha", bsha, 32);
    cbor_kv_bool(e, "body", false);
    cbor_kv_tstr(e, "version", v);
    return 0;
}

bool img_mgmt_test_armed(void) { return test_armed; }

void img_mgmt_status_json(char *dst, size_t cap) {
    ota_lock();
    int me = running_slot();
    int other = me < 0 ? -1 : (me ^ 1);
    char va[32] = "0.0.0", vb[32] = "0.0.0";
    if (me >= 0) version_str(me, va, sizeof va);
    if (other >= 0) version_str(other, vb, sizeof vb);
    bool pv = pending_verify();
    char osha[65] = "";
    slot_rec_t rec;
    if (other >= 0 && load_rec(other, &rec) && is_nonzero32(rec.file)) {
        ota_hex_encode(rec.file, 32, osha);
    }
    char pkg_j[320];
    ota_pkg_esp_status_json(pkg_j, sizeof pkg_j);
    snprintf(dst, cap,
             "{\"slot\":%d,\"active\":\"%c\",\"version\":\"%s\",\"other_version\":\"%s\","
             "\"confirmed\":%s,\"buy_pending\":%s,\"bought\":%s,\"test_armed\":%s,"
             "\"upload\":{\"active\":%s,\"off\":%lu,\"len\":%lu},"
             "\"other_file_sha256\":\"%s\",\"smp_port\":1337,\"pkg\":%s}",
             me, me < 0 ? '-' : "AB"[me], va, vb,
             pv ? "false" : "true", pv ? "true" : "false", pv ? "false" : "true",
             test_armed ? "true" : "false",
             up.active ? "true" : "false", (unsigned long)up.off, (unsigned long)up.len,
             osha, pkg_j);
    ota_unlock();
}

const esp_partition_t *img_mgmt_test_partition(void) {
    int me = running_slot();
    if (me < 0 || !test_armed) return NULL;
    return slot_part(me ^ 1);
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

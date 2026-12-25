/*
 * Streaming zero-heap Multi-Image OTA Bundle decoder (BTGB v1).
 */
#include "ota/bundle.h"

#include <string.h>

enum {
    ST_HDR     = 0,
    ST_ENTRIES = 1,
    ST_PAYLOAD = 2,
    ST_DONE    = 3,
    ST_ERROR   = 4,
};

static uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void btgb_init(btgb_dec_t *d,
               btgb_manifest_cb on_manifest,
               btgb_entry_start_cb on_entry_start,
               btgb_entry_data_cb on_entry_data,
               btgb_entry_end_cb on_entry_end,
               void *ctx) {
    memset(d, 0, sizeof *d);
    d->state          = ST_HDR;
    d->on_manifest    = on_manifest;
    d->on_entry_start = on_entry_start;
    d->on_entry_data  = on_entry_data;
    d->on_entry_end   = on_entry_end;
    d->ctx            = ctx;
    sha256_init(&d->manifest_sha);
}

static int parse_header(btgb_dec_t *d) {
    const uint8_t *b = d->scratch;
    if (!btgb_is_magic(b)) { return BTGB_ERR_MAGIC; }
    if (b[4] != BTGB_VERSION) { return BTGB_ERR_VERSION; }
    if ((b[5] & ~BTGB_F_SIGNED) != 0) { return BTGB_ERR_VERSION; }
    uint8_t n = b[6];
    if (n == 0 || n > BTGB_MAX_ENTRIES) { return BTGB_ERR_HEADER; }
    if (b[7] != 0) { return BTGB_ERR_HEADER; }

    uint32_t msz = rd32le(b + 8);
    uint32_t expect_msz = BTGB_HDR_SIZE + (uint32_t)n * BTGB_ENTRY_SIZE;
    if (msz != expect_msz) { return BTGB_ERR_HEADER; }

    d->manifest.version       = b[4];
    d->manifest.flags         = b[5];
    d->manifest.entry_count   = n;
    d->manifest.manifest_size = msz;
    d->manifest.bundle_flags  = rd32le(b + 12);
    memcpy(d->manifest.board, b + 16, BTGB_BOARD_MAX);
    d->manifest.board[BTGB_BOARD_MAX] = '\0';
    memcpy(d->manifest.sig, b + 64, 64);

    /* Hash header[0..64] (everything before sig[64]). */
    sha256_update(&d->manifest_sha, b, BTGB_HDR_SIGNED_LEN);

    d->total_expected = msz;
    d->parse_entry    = 0;
    d->scratch_fill   = 0;
    d->state          = ST_ENTRIES;
    return BTGB_OK;
}

static int parse_entry(btgb_dec_t *d) {
    const uint8_t *b = d->scratch;
    btgb_entry_t *e = &d->manifest.entries[d->parse_entry];

    sha256_update(&d->manifest_sha, b, BTGB_ENTRY_SIZE);

    e->kind = b[0];
    e->flags = b[1];
    if (e->kind < BTGB_KIND_HOST_FW || e->kind > BTGB_KIND_LFS_FILE) {
        return BTGB_ERR_HEADER;
    }
    if ((e->flags & ~(BTGB_EF_DELTA | BTGB_EF_ZLIB | BTGB_EF_OPTIONAL)) != 0) {
        return BTGB_ERR_VERSION;
    }
    if (b[2] != 0 || b[3] != 0) { return BTGB_ERR_HEADER; }

    e->payload_len = rd32le(b + 4);
    e->uncomp_len  = rd32le(b + 8);
    e->target_off  = rd32le(b + 12);
    if (e->payload_len == 0 || e->payload_len > BTGB_MAX_UPLOAD_LEN) {
        return BTGB_ERR_SIZE;
    }
    if (d->total_expected > BTGB_MAX_UPLOAD_LEN ||
        e->payload_len > BTGB_MAX_UPLOAD_LEN - d->total_expected) {
        return BTGB_ERR_SIZE;
    }
    d->total_expected += e->payload_len;

    memcpy(e->payload_sha256, b + 16, 32);
    memcpy(e->path, b + 48, BTGB_PATH_MAX);
    e->path[BTGB_PATH_MAX - 1] = '\0';

    d->parse_entry++;
    d->scratch_fill = 0;
    return BTGB_OK;
}

static int begin_entry(btgb_dec_t *d) {
    if (d->cur_entry >= d->manifest.entry_count) {
        d->state = ST_DONE;
        return BTGB_OK;
    }
    const btgb_entry_t *e = &d->manifest.entries[d->cur_entry];
    d->cur_pos  = 0;
    d->cur_skip = false;
    sha256_init(&d->entry_sha);
    if (d->on_entry_start) {
        int rc = d->on_entry_start(d->ctx, d->cur_entry, e);
        if (rc < 0) { return rc; }
        if (rc > 0) { d->cur_skip = true; }
    }
    return BTGB_OK;
}

int btgb_feed(btgb_dec_t *d, const uint8_t *data, size_t n) {
    if (!d) { return BTGB_ERR_HEADER; }
    if (d->state == ST_ERROR) { return BTGB_ERR_HEADER; }
    if (!n) { return BTGB_OK; }
    if (!data) { d->state = ST_ERROR; return BTGB_ERR_HEADER; }

    size_t off = 0;
    while (off < n) {
        if (d->state == ST_HDR) {
            size_t need = BTGB_HDR_SIZE - d->scratch_fill;
            size_t take = (n - off) < need ? (n - off) : need;
            memcpy(d->scratch + d->scratch_fill, data + off, take);
            d->scratch_fill += take;
            off += take;
            d->total_fed += (uint32_t)take;
            if (d->scratch_fill == BTGB_HDR_SIZE) {
                int rc = parse_header(d);
                if (rc != BTGB_OK) { d->state = ST_ERROR; return rc; }
            }
            continue;
        }

        if (d->state == ST_ENTRIES) {
            size_t need = BTGB_ENTRY_SIZE - d->scratch_fill;
            size_t take = (n - off) < need ? (n - off) : need;
            memcpy(d->scratch + d->scratch_fill, data + off, take);
            d->scratch_fill += take;
            off += take;
            d->total_fed += (uint32_t)take;
            if (d->scratch_fill == BTGB_ENTRY_SIZE) {
                int rc = parse_entry(d);
                if (rc != BTGB_OK) { d->state = ST_ERROR; return rc; }
                if (d->parse_entry == d->manifest.entry_count) {
                    uint8_t msha[32];
                    sha256_final(&d->manifest_sha, msha);
                    if (d->on_manifest) {
                        rc = d->on_manifest(d->ctx, &d->manifest, msha);
                        if (rc != BTGB_OK) { d->state = ST_ERROR; return rc; }
                    }
                    d->cur_entry = 0;
                    d->state = ST_PAYLOAD;
                    rc = begin_entry(d);
                    if (rc != BTGB_OK) { d->state = ST_ERROR; return rc; }
                }
            }
            continue;
        }

        if (d->state == ST_PAYLOAD) {
            const btgb_entry_t *e = &d->manifest.entries[d->cur_entry];
            uint32_t rem = e->payload_len - d->cur_pos;
            size_t take = (n - off) < rem ? (n - off) : (size_t)rem;

            sha256_update(&d->entry_sha, data + off, take);
            if (!d->cur_skip && d->on_entry_data) {
                int rc = d->on_entry_data(d->ctx, d->cur_entry, e, data + off, take);
                if (rc != BTGB_OK) { d->state = ST_ERROR; return rc; }
            }
            d->cur_pos   += (uint32_t)take;
            off          += take;
            d->total_fed += (uint32_t)take;

            if (d->cur_pos == e->payload_len) {
                uint8_t digest[32];
                sha256_final(&d->entry_sha, digest);
                if (memcmp(digest, e->payload_sha256, 32) != 0) {
                    d->state = ST_ERROR;
                    return BTGB_ERR_HASH;
                }
                if (!d->cur_skip && d->on_entry_end) {
                    int rc = d->on_entry_end(d->ctx, d->cur_entry, e);
                    if (rc != BTGB_OK) { d->state = ST_ERROR; return rc; }
                }
                d->cur_entry++;
                int rc = begin_entry(d);
                if (rc != BTGB_OK) { d->state = ST_ERROR; return rc; }
            }
            continue;
        }

        /* Extra trailing bytes beyond declared payloads */
        d->state = ST_ERROR;
        return BTGB_ERR_SIZE;
    }

    return BTGB_OK;
}

int btgb_finish(btgb_dec_t *d) {
    if (!d) { return BTGB_ERR_HEADER; }
    if (d->state != ST_DONE) { return BTGB_ERR_SIZE; }
    if (d->total_fed != d->total_expected) { return BTGB_ERR_SIZE; }
    return BTGB_OK;
}

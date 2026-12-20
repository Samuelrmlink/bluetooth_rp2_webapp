#include "ota/delta.h"

#include <string.h>

enum {
    ST_HDR = 0,
    ST_OP,
    ST_VARINT,
    ST_LIT_BYTES,
    ST_PATCH_BYTE,
};

enum {
    VN_LIT_LEN = 0,
    VN_COPY_SRC,
    VN_COPY_LEN,
    VN_PATCH_SRC,
    VN_PATCH_LEN,
    VN_PATCH_RLE_LEN,
    VN_PATCH_ZERO_RUN,
};

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t produced_bytes(const delta_dec_t *d) {
    return d->out_pos + (uint32_t)d->out_buf_fill;
}

static int emit_out(delta_dec_t *d, const uint8_t *src, size_t n) {
    if (!n) return DELTA_OK;
    if (n > d->hdr.new_len - d->out_pos) return DELTA_ERR_BOUNDS;
    sha256_update(&d->out_sha, src, n);
    if (d->write_out(d->ctx, src, n) != 0) return DELTA_ERR_IO;
    d->out_pos += (uint32_t)n;
    return DELTA_OK;
}

static int flush_out_buf(delta_dec_t *d) {
    if (!d->out_buf_fill) return DELTA_OK;
    size_t n = d->out_buf_fill;
    d->out_buf_fill = 0;
    return emit_out(d, d->out_buf, n);
}

static int emit_buffered(delta_dec_t *d, const uint8_t *src, size_t n) {
    if (!n) return DELTA_OK;
    if (n > d->hdr.new_len - produced_bytes(d)) return DELTA_ERR_BOUNDS;
    if (d->out_buf_fill == 0 && n >= sizeof(d->out_buf)) {
        return emit_out(d, src, n);
    }
    while (n) {
        size_t cap = sizeof(d->out_buf) - d->out_buf_fill;
        size_t take = n < cap ? n : cap;
        memcpy(d->out_buf + d->out_buf_fill, src, take);
        d->out_buf_fill += take;
        src += take;
        n -= take;
        if (d->out_buf_fill == sizeof(d->out_buf)) {
            int rc = flush_out_buf(d);
            if (rc != DELTA_OK) return rc;
            if (n >= sizeof(d->out_buf)) {
                return emit_out(d, src, n);
            }
        }
    }
    return DELTA_OK;
}

static bool base_range_ok(const delta_dec_t *d, uint32_t src, uint32_t len) {
    if (len == 0) return src <= d->hdr.base_len;
    if (src > d->hdr.base_len || len > d->hdr.base_len - src) return false;
    if (d->hdr.flags & BTGD_F_BASE_BODY) {
        /* RP2350 TBYB buy mutates BOTH leading sector 0 and trailing picobin block. */
        uint32_t max_end = d->hdr.base_len > BTGD_BODY_SKIP ? (d->hdr.base_len - BTGD_BODY_SKIP) : 0;
        if (src < BTGD_BODY_SKIP || src > max_end || len > max_end - src) return false;
    }
    return true;
}

static int copy_from_base(delta_dec_t *d, uint32_t src, uint32_t len) {
    if (!base_range_ok(d, src, len)) return DELTA_ERR_BOUNDS;
    if (len > d->hdr.new_len - produced_bytes(d)) return DELTA_ERR_BOUNDS;
    while (len) {
        if (d->out_buf_fill > 0 || len < sizeof(d->out_buf)) {
            size_t cap = sizeof(d->out_buf) - d->out_buf_fill;
            size_t chunk = len < cap ? len : cap;
            if (d->read_base(d->ctx, src, d->out_buf + d->out_buf_fill, chunk) != 0)
                return DELTA_ERR_IO;
            d->out_buf_fill += chunk;
            src += (uint32_t)chunk;
            len -= (uint32_t)chunk;
            if (d->out_buf_fill == sizeof(d->out_buf)) {
                int rc = flush_out_buf(d);
                if (rc != DELTA_OK) return rc;
            }
        } else {
            uint8_t tmp[256];
            size_t chunk = len > sizeof(tmp) ? sizeof(tmp) : len;
            if (d->read_base(d->ctx, src, tmp, chunk) != 0) return DELTA_ERR_IO;
            int rc = emit_out(d, tmp, chunk);
            if (rc != DELTA_OK) return rc;
            src += (uint32_t)chunk;
            len -= (uint32_t)chunk;
        }
    }
    return DELTA_OK;
}

static void start_varint(delta_dec_t *d, uint8_t next_kind) {
    d->state = ST_VARINT;
    d->var_val = 0;
    d->var_shift = 0;
    d->var_next = next_kind;
}

void delta_init(delta_dec_t *d, delta_hdr_cb on_hdr,
                delta_read_base_cb read_base, delta_write_out_cb write_out, void *ctx) {
    memset(d, 0, sizeof *d);
    d->state = ST_HDR;
    d->hdr_need = BTGD_HDR_BASE_LEN;
    d->on_hdr = on_hdr;
    d->read_base = read_base;
    d->write_out = write_out;
    d->ctx = ctx;
    sha256_init(&d->out_sha);
}

static int parse_header(delta_dec_t *d) {
    uint8_t b[BTGD_HDR_SIG_LEN];
    memcpy(b, d->hdr_buf, d->hdr_need);
    if (!btgd_is_magic(b)) return DELTA_ERR_MAGIC;
    if (b[4] != BTGD_VERSION) return DELTA_ERR_VERSION;
    if ((b[5] & ~(BTGD_F_HAS_SIG | BTGD_F_BASE_BODY)) != 0) return DELTA_ERR_VERSION;
    if (rd_u16(b + 6) != 0) return DELTA_ERR_CORRUPT;

    memset(&d->hdr, 0, sizeof d->hdr);
    d->out_buf_fill = 0;
    d->hdr.version = b[4];
    d->hdr.flags = b[5];
    d->hdr.base_len = rd_u32(b + 8);
    memcpy(d->hdr.base_sha256, b + 12, 32);
    d->hdr.new_len = rd_u32(b + 44);
    memcpy(d->hdr.new_sha256, b + 48, 32);
    if (d->hdr.flags & BTGD_F_HAS_SIG) {
        memcpy(d->hdr.new_file_sha256, b + 80, 32);
        memcpy(d->hdr.sig, b + 112, 64);
    }
    d->hdr_ready = true;
    d->state = ST_OP;
    if (d->on_hdr) return d->on_hdr(d->ctx, &d->hdr);
    return DELTA_OK;
}

static int finish_patch_if_done(delta_dec_t *d) {
    if (d->rle_rem == 0) {
        if (d->op_rem != 0) return DELTA_ERR_CORRUPT;
        d->state = ST_OP;
    } else {
        d->state = ST_PATCH_BYTE;
    }
    return DELTA_OK;
}

static int on_varint_done(delta_dec_t *d) {
    uint32_t v = d->var_val;
    switch (d->var_next) {
    case VN_LIT_LEN:
        if (v > d->hdr.new_len - produced_bytes(d)) return DELTA_ERR_BOUNDS;
        d->op_rem = v;
        d->state = v ? ST_LIT_BYTES : ST_OP;
        return DELTA_OK;

    case VN_COPY_SRC:
        d->op_src = v;
        start_varint(d, VN_COPY_LEN);
        return DELTA_OK;

    case VN_COPY_LEN: {
        int rc = copy_from_base(d, d->op_src, v);
        if (rc != DELTA_OK) return rc;
        d->state = ST_OP;
        return DELTA_OK;
    }

    case VN_PATCH_SRC:
        d->op_src = v;
        start_varint(d, VN_PATCH_LEN);
        return DELTA_OK;

    case VN_PATCH_LEN:
        if (!base_range_ok(d, d->op_src, v)) return DELTA_ERR_BOUNDS;
        if (v > d->hdr.new_len - produced_bytes(d)) return DELTA_ERR_BOUNDS;
        d->op_rem = v;
        start_varint(d, VN_PATCH_RLE_LEN);
        return DELTA_OK;

    case VN_PATCH_RLE_LEN:
        d->rle_rem = v;
        return finish_patch_if_done(d);

    case VN_PATCH_ZERO_RUN: {
        if (v == 0 || v > d->op_rem) return DELTA_ERR_CORRUPT;
        int rc = copy_from_base(d, d->op_src, v);
        if (rc != DELTA_OK) return rc;
        d->op_src += v;
        d->op_rem -= v;
        return finish_patch_if_done(d);
    }

    default:
        return DELTA_ERR_CORRUPT;
    }
}

int delta_feed(delta_dec_t *d, const uint8_t *data, size_t n) {
    size_t i = 0;
    while (i < n) {
        switch (d->state) {
        case ST_HDR: {
            size_t want = d->hdr_need - d->hdr_fill;
            size_t take = (n - i < want) ? (n - i) : want;
            memcpy(d->hdr_buf + d->hdr_fill, data + i, take);
            d->hdr_fill += take;
            i += take;
            if (d->hdr_fill >= 6 && d->hdr_need == BTGD_HDR_BASE_LEN) {
                if (!btgd_is_magic(d->hdr_buf)) return DELTA_ERR_MAGIC;
                if (d->hdr_buf[4] != BTGD_VERSION) return DELTA_ERR_VERSION;
                if (d->hdr_buf[5] & BTGD_F_HAS_SIG) d->hdr_need = BTGD_HDR_SIG_LEN;
            }
            if (d->hdr_fill == d->hdr_need) {
                int rc = parse_header(d);
                if (rc != DELTA_OK) return rc;
            }
            break;
        }

        case ST_OP: {
            uint8_t op = data[i++];
            if (op == BTGD_OP_LITERAL) {
                start_varint(d, VN_LIT_LEN);
            } else if (op == BTGD_OP_COPY) {
                start_varint(d, VN_COPY_SRC);
            } else if (op == BTGD_OP_PATCH) {
                start_varint(d, VN_PATCH_SRC);
            } else {
                return DELTA_ERR_CORRUPT;
            }
            break;
        }

        case ST_VARINT: {
            uint8_t b = data[i++];
            if (d->var_next == VN_PATCH_ZERO_RUN) {
                if (d->rle_rem == 0) return DELTA_ERR_CORRUPT;
                d->rle_rem--;
            }
            if (d->var_shift >= 35 || (d->var_shift == 28 && (b & 0xF0u) != 0))
                return DELTA_ERR_CORRUPT;
            d->var_val |= ((uint32_t)(b & 0x7Fu)) << d->var_shift;
            d->var_shift += 7;
            if ((b & 0x80u) == 0) {
                int rc = on_varint_done(d);
                if (rc != DELTA_OK) return rc;
            }
            break;
        }

        case ST_LIT_BYTES: {
            size_t take = n - i;
            if (take > d->op_rem) take = d->op_rem;
            int rc = emit_buffered(d, data + i, take);
            if (rc != DELTA_OK) return rc;
            i += take;
            d->op_rem -= (uint32_t)take;
            if (d->op_rem == 0) d->state = ST_OP;
            break;
        }

        case ST_PATCH_BYTE: {
            /* Fast path: scan contiguous non-zero delta bytes and coalesce both
             * patched runs and zero-runs into out_buf so write_out() receives
             * full 128-byte chunks instead of tiny 1-4 byte drips. */
            if (data[i] == 0x00) {
                i++;
                d->rle_rem--;
                if (d->rle_rem == 0) return DELTA_ERR_CORRUPT;
                start_varint(d, VN_PATCH_ZERO_RUN);
                break;
            }
            size_t avail = n - i;
            if (avail > d->rle_rem) avail = d->rle_rem;
            if (avail > d->op_rem) avail = d->op_rem;
            size_t cap = sizeof(d->out_buf) - d->out_buf_fill;
            if (avail > cap) avail = cap;
            uint8_t base_tmp[128];
            if (avail > sizeof(base_tmp)) avail = sizeof(base_tmp);
            size_t run = 0;
            while (run < avail && data[i + run] != 0x00) run++;
            if (run == 0) return DELTA_ERR_CORRUPT;
            if (d->read_base(d->ctx, d->op_src, base_tmp, run) != 0)
                return DELTA_ERR_IO;
            for (size_t k = 0; k < run; k++) {
                d->out_buf[d->out_buf_fill + k] = (uint8_t)(base_tmp[k] + data[i + k]);
            }
            d->out_buf_fill += run;
            d->op_src += (uint32_t)run;
            d->op_rem -= (uint32_t)run;
            d->rle_rem -= (uint32_t)run;
            i += run;
            if (d->out_buf_fill == sizeof(d->out_buf)) {
                int rc = flush_out_buf(d);
                if (rc != DELTA_OK) return rc;
            }
            if (d->rle_rem == 0) {
                int rc = finish_patch_if_done(d);
                if (rc != DELTA_OK) return rc;
            }
            break;
        }

        default:
            return DELTA_ERR_CORRUPT;
        }
    }
    return DELTA_OK;
}

int delta_finish(delta_dec_t *d) {
    if (!d->hdr_ready) return DELTA_ERR_CORRUPT;
    int rc = flush_out_buf(d);
    if (rc != DELTA_OK) return rc;
    if (d->state != ST_OP) return DELTA_ERR_CORRUPT;
    if (d->out_pos != d->hdr.new_len) return DELTA_ERR_SIZE;
    uint8_t digest[32];
    sha256_final(&d->out_sha, digest);
    if (memcmp(digest, d->hdr.new_sha256, 32) != 0) return DELTA_ERR_HASH;
    return DELTA_OK;
}

bool mcuboot_parse_hdr(const uint8_t hdr[MCUBOOT_HDR_SIZE], mcuboot_hdr_t *out) {
    if (!hdr || !out) return false;
    if (rd_u32(hdr) != MCUBOOT_MAGIC) return false;
    uint16_t hdr_size = rd_u16(hdr + 8);
    if (hdr_size < MCUBOOT_HDR_SIZE) return false;
    out->load_addr = rd_u32(hdr + 4);
    out->hdr_size = hdr_size;
    out->protect_tlv_size = rd_u16(hdr + 10);
    out->img_size = rd_u32(hdr + 12);
    out->flags = rd_u32(hdr + 16);
    out->ver_major = hdr[20];
    out->ver_minor = hdr[21];
    out->ver_rev = rd_u16(hdr + 22);
    out->ver_build = rd_u32(hdr + 24);
    return true;
}

bool mcuboot_find_sha256_tlv(const uint8_t *tlv, size_t tlv_len, uint8_t sha_out[32]) {
    if (!tlv || !sha_out || tlv_len < 4) return false;
    uint16_t magic = rd_u16(tlv);
    uint16_t tot = rd_u16(tlv + 2);
    if (magic != MCUBOOT_TLV_INFO_MAGIC || tot < 4 || tot > tlv_len) return false;
    size_t pos = 4;
    while (pos + 4 <= tot) {
        uint16_t type = rd_u16(tlv + pos);
        uint16_t len = rd_u16(tlv + pos + 2);
        pos += 4;
        if (pos + len > tot) return false;
        if (type == MCUBOOT_TLV_SHA256 && len == 32) {
            memcpy(sha_out, tlv + pos, 32);
            return true;
        }
        pos += len;
    }
    return false;
}

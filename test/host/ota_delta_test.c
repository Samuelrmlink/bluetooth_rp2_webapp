/*
 * Host unit tests for src/ota/delta.c (BTGD v1 streaming delta decoder and
 * MCUboot v1 outer envelope parser).
 */
#include "ota/delta.h"
#include "crypto/sha256.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int n_pass = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
    n_pass++; \
} while (0)

typedef struct {
    const uint8_t *base;
    size_t base_len;
    uint8_t *out;
    size_t out_cap;
    size_t out_len;
    bool hdr_called;
    btgd_hdr_t hdr;
    int hdr_rc;
    int read_fail_at;
    int write_fail_at;
    size_t write_calls;
} mem_ctx_t;

static int cb_hdr(void *v, const btgd_hdr_t *h) {
    mem_ctx_t *c = v;
    c->hdr_called = true;
    c->hdr = *h;
    return c->hdr_rc;
}

static int cb_read(void *v, uint32_t off, uint8_t *dst, size_t n) {
    mem_ctx_t *c = v;
    if (c->read_fail_at >= 0 && (int)off >= c->read_fail_at) return -1;
    if (off > c->base_len || n > c->base_len - off) return -1;
    memcpy(dst, c->base + off, n);
    return 0;
}

static int cb_write(void *v, const uint8_t *src, size_t n) {
    mem_ctx_t *c = v;
    if (c->write_fail_at >= 0 && (int)c->out_len >= c->write_fail_at) return -1;
    if (c->out_len + n > c->out_cap) return -1;
    memcpy(c->out + c->out_len, src, n);
    c->out_len += n;
    c->write_calls++;
    return 0;
}

/* Simple byte buffer builder for test streams. */
typedef struct {
    uint8_t *p;
    size_t len, cap;
} buf_t;

static void b_push(buf_t *b, const void *src, size_t n) {
    if (b->len + n > b->cap) {
        b->cap = (b->cap ? b->cap * 2 : 1024) + n;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->len, src, n);
    b->len += n;
}

static void b_u8(buf_t *b, uint8_t v) { b_push(b, &v, 1); }

static void b_u16(buf_t *b, uint16_t v) {
    uint8_t x[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    b_push(b, x, 2);
}

static void b_u32(buf_t *b, uint32_t v) {
    uint8_t x[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    b_push(b, x, 4);
}

static void b_varint(buf_t *b, uint32_t v) {
    do {
        uint8_t byte = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        if (v) byte |= 0x80u;
        b_u8(b, byte);
    } while (v);
}

static void b_hdr(buf_t *b, uint8_t flags, const uint8_t *base, size_t base_len,
                  const uint8_t *target, size_t target_len,
                  const uint8_t *file_sha, const uint8_t *sig) {
    uint8_t bsha[32], nsha[32];
    if (flags & BTGD_F_BASE_BODY) {
        size_t skip = base_len > 2u * BTGD_BODY_SKIP ? BTGD_BODY_SKIP : base_len;
        size_t blen = base_len > 2u * BTGD_BODY_SKIP ? (base_len - 2u * BTGD_BODY_SKIP) : 0;
        sha256(base + skip, blen, bsha);
    } else {
        sha256(base, base_len, bsha);
    }
    sha256(target, target_len, nsha);
    b_push(b, "BTGD", 4);
    b_u8(b, BTGD_VERSION);
    b_u8(b, flags);
    b_u16(b, 0);
    b_u32(b, (uint32_t)base_len);
    b_push(b, bsha, 32);
    b_u32(b, (uint32_t)target_len);
    b_push(b, nsha, 32);
    if (flags & BTGD_F_HAS_SIG) {
        uint8_t z64[64] = {0};
        b_push(b, file_sha ? file_sha : z64, 32);
        b_push(b, sig ? sig : z64, 64);
    }
}

static int run_chunked(const uint8_t *base, size_t base_len,
                       const uint8_t *stream, size_t stream_len,
                       size_t chunk_sz, uint8_t *out, size_t out_cap,
                       mem_ctx_t *ctx_out) {
    mem_ctx_t ctx = {
        .base = base, .base_len = base_len,
        .out = out, .out_cap = out_cap,
        .read_fail_at = -1, .write_fail_at = -1,
    };
    delta_dec_t d;
    delta_init(&d, cb_hdr, cb_read, cb_write, &ctx);
    size_t off = 0;
    while (off < stream_len) {
        size_t take = stream_len - off;
        if (take > chunk_sz) take = chunk_sz;
        int rc = delta_feed(&d, stream + off, take);
        if (rc != DELTA_OK) { if (ctx_out) *ctx_out = ctx; return rc; }
        off += take;
    }
    int rc = delta_finish(&d);
    if (ctx_out) *ctx_out = ctx;
    return rc;
}

static void test_mixed_ops_all_chunk_sizes(void) {
    /* Build an 8 KB base and a modified target exercising LITERAL, COPY, and PATCH. */
    uint8_t base[8192];
    for (size_t i = 0; i < sizeof base; i++) base[i] = (uint8_t)((i * 73u + 19u) & 0xffu);

    uint8_t target[9000];
    /* [0..300]: literal */
    for (size_t i = 0; i < 300; i++) target[i] = (uint8_t)(0xA0u ^ (i & 0xffu));
    /* [300..2800]: exact COPY from base[1000..3500] (2500 bytes) */
    memcpy(target + 300, base + 1000, 2500);
    /* [2800..6800]: PATCH over base[4000..8000] (4000 bytes) with sparse & dense edits */
    memcpy(target + 2800, base + 4000, 4000);
    target[2800] = (uint8_t)(base[4000] + 1);
    for (int k = 10; k < 310; k++) target[2800 + k] = (uint8_t)(base[4000 + k] + 0x55); /* >256 non-zero run */
    target[2800 + 2000] = (uint8_t)(base[4000 + 2000] + 0xff); /* wraparound -1 */
    target[2800 + 3999] = (uint8_t)(base[4000 + 3999] + 7);
    /* [6800..9000]: COPY base[0..2200] */
    memcpy(target + 6800, base, 2200);

    /* Encode BTGD stream (with firmware sig extension). */
    uint8_t fsha[32], sig[64];
    for (int i = 0; i < 32; i++) fsha[i] = (uint8_t)(0x10 + i);
    for (int i = 0; i < 64; i++) sig[i] = (uint8_t)(0x80 + i);

    buf_t s = {0};
    b_hdr(&s, BTGD_F_HAS_SIG, base, sizeof base, target, sizeof target, fsha, sig);

    /* Op 1: LITERAL 300 */
    b_u8(&s, BTGD_OP_LITERAL);
    b_varint(&s, 300);
    b_push(&s, target, 300);

    /* Op 2: COPY 1000, 2500 */
    b_u8(&s, BTGD_OP_COPY);
    b_varint(&s, 1000);
    b_varint(&s, 2500);

    /* Op 3: PATCH 4000, 4000 */
    buf_t rle = {0};
    size_t p = 0;
    while (p < 4000) {
        uint8_t diff = (uint8_t)(target[2800 + p] - base[4000 + p]);
        if (diff == 0) {
            size_t z = 0;
            while (p + z < 4000 && (uint8_t)(target[2800 + p + z] - base[4000 + p + z]) == 0) z++;
            b_u8(&rle, 0);
            b_varint(&rle, (uint32_t)z);
            p += z;
        } else {
            b_u8(&rle, diff);
            p++;
        }
    }
    b_u8(&s, BTGD_OP_PATCH);
    b_varint(&s, 4000);
    b_varint(&s, 4000);
    b_varint(&s, (uint32_t)rle.len);
    b_push(&s, rle.p, rle.len);
    free(rle.p);

    /* Op 4: COPY 0, 2200 */
    b_u8(&s, BTGD_OP_COPY);
    b_varint(&s, 0);
    b_varint(&s, 2200);

    /* Test chunk sizes from 1 byte up to full stream. */
    size_t chunks[] = { 1, 2, 3, 5, 7, 13, 64, 175, 176, 177, 256, 512, 1024, 99999 };
    uint8_t out[9000];
    for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); c++) {
        memset(out, 0, sizeof out);
        mem_ctx_t ctx = {0};
        int rc = run_chunked(base, sizeof base, s.p, s.len, chunks[c], out, sizeof out, &ctx);
        CHECK(rc == DELTA_OK);
        CHECK(ctx.hdr_called);
        CHECK(ctx.out_len == sizeof target);
        CHECK(memcmp(out, target, sizeof target) == 0);
        CHECK(memcmp(ctx.hdr.new_file_sha256, fsha, 32) == 0);
        CHECK(memcmp(ctx.hdr.sig, sig, 64) == 0);
    }

    /* Corrupt 1 byte of output in LITERAL -> SHA-256 mismatch caught. */
    s.p[BTGD_HDR_SIG_LEN + 5] ^= 0x01;
    CHECK(run_chunked(base, sizeof base, s.p, s.len, 128, out, sizeof out, NULL) == DELTA_ERR_HASH);
    s.p[BTGD_HDR_SIG_LEN + 5] ^= 0x01;

    /* Truncate stream -> caught in finish. */
    CHECK(run_chunked(base, sizeof base, s.p, s.len - 1, 64, out, sizeof out, NULL) != DELTA_OK);

    free(s.p);
}

static void test_rp2350_base_body_protection(void) {
    uint8_t base[12288], target[12288];
    for (size_t i = 0; i < sizeof base; i++) base[i] = (uint8_t)i;
    memcpy(target, base, sizeof target);
    target[0] = 0x99;
    target[sizeof target - 1] = 0x77;

    /* Trying to COPY from offset < 4096 when BTGD_F_BASE_BODY is set must fail! */
    buf_t bad = {0};
    b_hdr(&bad, BTGD_F_BASE_BODY, base, sizeof base, target, sizeof target, NULL, NULL);
    b_u8(&bad, BTGD_OP_COPY);
    b_varint(&bad, 0);
    b_varint(&bad, 12288);
    uint8_t out[12288];
    CHECK(run_chunked(base, sizeof base, bad.p, bad.len, 128, out, sizeof out, NULL) == DELTA_ERR_BOUNDS);
    free(bad.p);

    /* Trying to COPY from the trailing 4096 bytes when BTGD_F_BASE_BODY is set must also fail! */
    buf_t bad_tail = {0};
    b_hdr(&bad_tail, BTGD_F_BASE_BODY, base, sizeof base, target, sizeof target, NULL, NULL);
    b_u8(&bad_tail, BTGD_OP_LITERAL);
    b_varint(&bad_tail, 4096);
    b_push(&bad_tail, target, 4096);
    b_u8(&bad_tail, BTGD_OP_COPY);
    b_varint(&bad_tail, 4096);
    b_varint(&bad_tail, 8192);
    CHECK(run_chunked(base, sizeof base, bad_tail.p, bad_tail.len, 128, out, sizeof out, NULL) == DELTA_ERR_BOUNDS);
    free(bad_tail.p);

    /* Emitting first & last 4096 as LITERAL and [4096..8192) as COPY must succeed! */
    buf_t good = {0};
    b_hdr(&good, BTGD_F_BASE_BODY, base, sizeof base, target, sizeof target, NULL, NULL);
    b_u8(&good, BTGD_OP_LITERAL);
    b_varint(&good, 4096);
    b_push(&good, target, 4096);
    b_u8(&good, BTGD_OP_COPY);
    b_varint(&good, 4096);
    b_varint(&good, 4096);
    b_u8(&good, BTGD_OP_LITERAL);
    b_varint(&good, 4096);
    b_push(&good, target + 8192, 4096);
    CHECK(run_chunked(base, sizeof base, good.p, good.len, 137, out, sizeof out, NULL) == DELTA_OK);
    CHECK(memcmp(out, target, sizeof target) == 0);
    free(good.p);
}

static void test_empty_file_and_errors(void) {
    uint8_t empty[1] = {0};
    uint8_t out[16];

    /* 0-byte target file works cleanly. */
    buf_t s = {0};
    b_hdr(&s, 0, empty, 0, empty, 0, NULL, NULL);
    CHECK(run_chunked(empty, 0, s.p, s.len, 1, out, sizeof out, NULL) == DELTA_OK);

    /* Bad magic. */
    s.p[0] = 'X';
    CHECK(run_chunked(empty, 0, s.p, s.len, 16, out, sizeof out, NULL) == DELTA_ERR_MAGIC);
    s.p[0] = 'B';

    /* Bad version. */
    s.p[4] = 99;
    CHECK(run_chunked(empty, 0, s.p, s.len, 16, out, sizeof out, NULL) == DELTA_ERR_VERSION);
    s.p[4] = 1;

    /* Bad opcode. */
    b_u8(&s, 0x77);
    CHECK(run_chunked(empty, 0, s.p, s.len, 16, out, sizeof out, NULL) == DELTA_ERR_CORRUPT);
    free(s.p);

    /* Header callback rejection (simulating base_sha256 mismatch). */
    buf_t s2 = {0};
    b_hdr(&s2, 0, empty, 0, empty, 0, NULL, NULL);
    mem_ctx_t ctx = { .out = out, .out_cap = sizeof out, .hdr_rc = DELTA_ERR_BASE,
                      .read_fail_at = -1, .write_fail_at = -1 };
    delta_dec_t d;
    delta_init(&d, cb_hdr, cb_read, cb_write, &ctx);
    CHECK(delta_feed(&d, s2.p, s2.len) == DELTA_ERR_BASE);
    free(s2.p);
}

static void test_mcuboot_envelope(void) {
    uint8_t payload[64];
    for (size_t i = 0; i < sizeof payload; i++) payload[i] = (uint8_t)(i * 3 + 5);

    buf_t env = {0};
    b_u32(&env, MCUBOOT_MAGIC);
    b_u32(&env, 0);          /* load_addr */
    b_u16(&env, 32);         /* hdr_size */
    b_u16(&env, 0);          /* protect_tlv_size */
    b_u32(&env, sizeof payload);
    b_u32(&env, 0);          /* flags */
    b_u8(&env, 1);           /* major */
    b_u8(&env, 0);           /* minor */
    b_u16(&env, 26);         /* rev */
    b_u32(&env, 42);         /* build */
    b_u32(&env, 0);          /* pad */
    b_push(&env, payload, sizeof payload);

    uint8_t want_sha[32];
    sha256(env.p, env.len, want_sha);

    /* Append 40-byte TLV trailer: magic 0x6907, tot 40, type 0x0010, len 32, sha256. */
    size_t tlv_off = env.len;
    b_u16(&env, MCUBOOT_TLV_INFO_MAGIC);
    b_u16(&env, 40);
    b_u16(&env, MCUBOOT_TLV_SHA256);
    b_u16(&env, 32);
    b_push(&env, want_sha, 32);

    mcuboot_hdr_t h;
    CHECK(mcuboot_parse_hdr(env.p, &h));
    CHECK(h.hdr_size == 32);
    CHECK(h.img_size == sizeof payload);
    CHECK(h.ver_major == 1 && h.ver_minor == 0 && h.ver_rev == 26 && h.ver_build == 42);

    uint8_t got_sha[32];
    CHECK(mcuboot_find_sha256_tlv(env.p + tlv_off, env.len - tlv_off, got_sha));
    CHECK(memcmp(got_sha, want_sha, 32) == 0);

    /* Bad magic rejected. */
    env.p[0] ^= 1;
    CHECK(!mcuboot_parse_hdr(env.p, &h));

    /* Bad TLV magic rejected. */
    env.p[tlv_off] ^= 1;
    CHECK(!mcuboot_find_sha256_tlv(env.p + tlv_off, env.len - tlv_off, got_sha));

    free(env.p);
}

static void test_patch_write_coalescing(void) {
    /* Simulate shifted code with 2-byte edits every 10 bytes across 4096 B:
     * ~409 non-zero runs + 409 zero runs. Coalescing into out_buf[128] must
     * collapse ~818 tiny write_out() calls into <= 33 calls (4096/128 + 1). */
    uint8_t base[4096], target[4096];
    for (size_t i = 0; i < sizeof base; i++) {
        base[i] = (uint8_t)((i * 37u + 11u) & 0xffu);
        target[i] = base[i];
    }
    for (size_t i = 0; i + 2 <= sizeof target; i += 10) {
        target[i] = (uint8_t)(base[i] + 3);
        target[i + 1] = (uint8_t)(base[i + 1] + 5);
    }
    buf_t rle = {0};
    size_t p = 0;
    while (p < sizeof target) {
        uint8_t diff = (uint8_t)(target[p] - base[p]);
        if (diff == 0) {
            size_t z = 0;
            while (p + z < sizeof target && (uint8_t)(target[p + z] - base[p + z]) == 0) z++;
            b_u8(&rle, 0);
            b_varint(&rle, (uint32_t)z);
            p += z;
        } else {
            b_u8(&rle, diff);
            p++;
        }
    }
    buf_t s = {0};
    b_hdr(&s, 0, base, sizeof base, target, sizeof target, NULL, NULL);
    b_u8(&s, BTGD_OP_PATCH);
    b_varint(&s, 0);
    b_varint(&s, sizeof target);
    b_varint(&s, (uint32_t)rle.len);
    b_push(&s, rle.p, rle.len);
    free(rle.p);

    uint8_t out[4096];
    mem_ctx_t ctx = {0};
    CHECK(run_chunked(base, sizeof base, s.p, s.len, 1152, out, sizeof out, &ctx) == DELTA_OK);
    CHECK(memcmp(out, target, sizeof target) == 0);
    CHECK(ctx.write_calls <= (sizeof target / 128) + 1);
    free(s.p);
}

int main(void) {
    test_mixed_ops_all_chunk_sizes();
    test_rp2350_base_body_protection();
    test_empty_file_and_errors();
    test_mcuboot_envelope();
    test_patch_write_coalescing();
    printf("ota_delta_test: %d checks, 0 failed\n", n_pass);
    return 0;
}

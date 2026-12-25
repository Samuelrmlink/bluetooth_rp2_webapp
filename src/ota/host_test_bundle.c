/*
 * Host unit test for src/ota/bundle.c (BTGB v1 streaming multi-image decoder).
 *
 * Build & run:
 *   cc -Wall -Wextra -Werror -O2 -Isrc src/ota/host_test_bundle.c \
 *      src/ota/bundle.c src/crypto/sha256.c -o /tmp/host_test_bundle && /tmp/host_test_bundle
 */
#include "ota/bundle.h"
#include "crypto/sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); \
        g_fails++; \
    } \
} while (0)

static void wr32le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

typedef struct {
    int manifest_calls;
    int entry_starts;
    int entry_ends;
    int reject_sig;
    int skip_coproc;
    uint8_t got_buf[3][4096];
    size_t got_len[3];
    char got_board[32];
} test_ctx_t;

static int cb_manifest(void *ctx, const btgb_manifest_t *m, const uint8_t msha[32]) {
    test_ctx_t *t = (test_ctx_t *)ctx;
    t->manifest_calls++;
    snprintf(t->got_board, sizeof t->got_board, "%s", m->board);
    if (t->reject_sig) { return BTGB_ERR_SIG; }
    /* Verify test synthetic signature: sig[i] == msha[i % 32] ^ 0x5A */
    for (int i = 0; i < 64; i++) {
        if (m->sig[i] != (uint8_t)(msha[i % 32] ^ 0x5Au)) {
            return BTGB_ERR_SIG;
        }
    }
    return BTGB_OK;
}

static int cb_entry_start(void *ctx, uint8_t idx, const btgb_entry_t *e) {
    test_ctx_t *t = (test_ctx_t *)ctx;
    t->entry_starts++;
    if (idx < 3) { t->got_len[idx] = 0; }
    if (t->skip_coproc && e->kind == BTGB_KIND_COPROC_FW && (e->flags & BTGB_EF_OPTIONAL)) {
        return 1; /* skip optional */
    }
    return BTGB_OK;
}

static int cb_entry_data(void *ctx, uint8_t idx, const btgb_entry_t *e, const uint8_t *d, size_t n) {
    (void)e;
    test_ctx_t *t = (test_ctx_t *)ctx;
    if (idx >= 3 || t->got_len[idx] + n > sizeof t->got_buf[idx]) { return BTGB_ERR_IO; }
    memcpy(t->got_buf[idx] + t->got_len[idx], d, n);
    t->got_len[idx] += n;
    return BTGB_OK;
}

static int cb_entry_end(void *ctx, uint8_t idx, const btgb_entry_t *e) {
    (void)idx; (void)e;
    test_ctx_t *t = (test_ctx_t *)ctx;
    t->entry_ends++;
    return BTGB_OK;
}

static size_t build_sample_bundle(uint8_t *out, size_t cap,
                                  const uint8_t *p0, size_t n0,
                                  const uint8_t *p1, size_t n1,
                                  const uint8_t *p2, size_t n2) {
    uint32_t msz = BTGB_HDR_SIZE + 3u * BTGB_ENTRY_SIZE;
    size_t total = msz + n0 + n1 + n2;
    if (total > cap) { return 0; }
    memset(out, 0, total);
    out[0] = 'B'; out[1] = 'T'; out[2] = 'G'; out[3] = 'B';
    out[4] = BTGB_VERSION;
    out[5] = BTGB_F_SIGNED;
    out[6] = 3;
    out[7] = 0;
    wr32le(out + 8, msz);
    wr32le(out + 12, 0);
    memcpy(out + 16, "fruit_jam", 9);

    const uint8_t *ps[3] = { p0, p1, p2 };
    size_t ns[3] = { n0, n1, n2 };
    uint8_t kinds[3] = { BTGB_KIND_HOST_FW, BTGB_KIND_COPROC_FW, BTGB_KIND_LFS_FILE };
    uint8_t flags[3] = { BTGB_EF_DELTA, BTGB_EF_ZLIB | BTGB_EF_OPTIONAL, 0 };
    const char *paths[3] = { "", "fw/c6/update.bin.z", "cfg/test.json" };

    for (int i = 0; i < 3; i++) {
        uint8_t *eb = out + BTGB_HDR_SIZE + (size_t)i * BTGB_ENTRY_SIZE;
        eb[0] = kinds[i];
        eb[1] = flags[i];
        wr32le(eb + 4, (uint32_t)ns[i]);
        wr32le(eb + 8, (uint32_t)(ns[i] * 2u));
        wr32le(eb + 12, 0);
        sha256(ps[i], ns[i], eb + 16);
        snprintf((char *)(eb + 48), BTGB_PATH_MAX, "%s", paths[i]);
    }

    sha256_ctx_t sc;
    sha256_init(&sc);
    sha256_update(&sc, out, BTGB_HDR_SIGNED_LEN);
    sha256_update(&sc, out + BTGB_HDR_SIZE, 3u * BTGB_ENTRY_SIZE);
    uint8_t msha[32];
    sha256_final(&sc, msha);
    for (int i = 0; i < 64; i++) { out[64 + i] = (uint8_t)(msha[i % 32] ^ 0x5Au); }

    uint8_t *wp = out + msz;
    for (int i = 0; i < 3; i++) {
        memcpy(wp, ps[i], ns[i]);
        wp += ns[i];
    }
    return total;
}

int main(void) {
    uint8_t p0[513], p1[777], p2[64];
    for (size_t i = 0; i < sizeof p0; i++) p0[i] = (uint8_t)(i * 13u + 7u);
    for (size_t i = 0; i < sizeof p1; i++) p1[i] = (uint8_t)(i * 29u + 3u);
    for (size_t i = 0; i < sizeof p2; i++) p2[i] = (uint8_t)('A' + (i % 26u));

    uint8_t buf[8192];
    size_t blen = build_sample_bundle(buf, sizeof buf, p0, sizeof p0, p1, sizeof p1, p2, sizeof p2);
    CHECK(blen > 0, "build sample bundle");

    /* 1. Feed 1 byte at a time */
    btgb_dec_t dec;
    test_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    btgb_init(&dec, cb_manifest, cb_entry_start, cb_entry_data, cb_entry_end, &ctx);
    int rc = BTGB_OK;
    for (size_t i = 0; i < blen && rc == BTGB_OK; i++) {
        rc = btgb_feed(&dec, buf + i, 1);
    }
    CHECK(rc == BTGB_OK, "1-byte feed ok");
    CHECK(btgb_finish(&dec) == BTGB_OK, "1-byte finish ok");
    CHECK(ctx.manifest_calls == 1, "manifest called once");
    CHECK(strcmp(ctx.got_board, "fruit_jam") == 0, "board parsed");
    CHECK(ctx.entry_starts == 3 && ctx.entry_ends == 3, "all 3 entries started/ended");
    CHECK(ctx.got_len[0] == sizeof p0 && memcmp(ctx.got_buf[0], p0, sizeof p0) == 0, "entry 0 exact match");
    CHECK(ctx.got_len[1] == sizeof p1 && memcmp(ctx.got_buf[1], p1, sizeof p1) == 0, "entry 1 exact match");
    CHECK(ctx.got_len[2] == sizeof p2 && memcmp(ctx.got_buf[2], p2, sizeof p2) == 0, "entry 2 exact match");

    /* 2. Optional entry skip */
    memset(&ctx, 0, sizeof ctx);
    ctx.skip_coproc = 1;
    btgb_init(&dec, cb_manifest, cb_entry_start, cb_entry_data, cb_entry_end, &ctx);
    CHECK(btgb_feed(&dec, buf, blen) == BTGB_OK, "skip-optional feed ok");
    CHECK(btgb_finish(&dec) == BTGB_OK, "skip-optional finish ok");
    CHECK(ctx.entry_starts == 3 && ctx.entry_ends == 2, "skipped entry did not call end");
    CHECK(ctx.got_len[1] == 0, "skipped entry received 0 bytes");
    CHECK(ctx.got_len[2] == sizeof p2 && memcmp(ctx.got_buf[2], p2, sizeof p2) == 0, "entry after skipped ok");

    /* 3. Bad signature rejected BEFORE any entry callback fires */
    uint8_t bad_sig[8192];
    memcpy(bad_sig, buf, blen);
    bad_sig[70] ^= 0x01u;
    memset(&ctx, 0, sizeof ctx);
    btgb_init(&dec, cb_manifest, cb_entry_start, cb_entry_data, cb_entry_end, &ctx);
    CHECK(btgb_feed(&dec, bad_sig, blen) == BTGB_ERR_SIG, "bad sig rejected");
    CHECK(ctx.entry_starts == 0, "no entry started on bad sig");

    /* 4. Corrupted payload byte caught by entry SHA-256 */
    uint8_t bad_pay[8192];
    memcpy(bad_pay, buf, blen);
    bad_pay[blen - 10] ^= 0x80u;
    memset(&ctx, 0, sizeof ctx);
    btgb_init(&dec, cb_manifest, cb_entry_start, cb_entry_data, cb_entry_end, &ctx);
    CHECK(btgb_feed(&dec, bad_pay, blen) == BTGB_ERR_HASH, "corrupt payload caught");
    CHECK(ctx.entry_ends == 2, "corrupt entry 2 did not call entry_end");

    /* 5. Trailing byte rejected */
    uint8_t extra[8193];
    memcpy(extra, buf, blen);
    extra[blen] = 0x00;
    memset(&ctx, 0, sizeof ctx);
    btgb_init(&dec, cb_manifest, cb_entry_start, cb_entry_data, cb_entry_end, &ctx);
    CHECK(btgb_feed(&dec, extra, blen + 1) == BTGB_ERR_SIZE, "trailing byte rejected");

    /* 6. Truncated bundle rejected on finish */
    memset(&ctx, 0, sizeof ctx);
    btgb_init(&dec, cb_manifest, cb_entry_start, cb_entry_data, cb_entry_end, &ctx);
    CHECK(btgb_feed(&dec, buf, blen - 1) == BTGB_OK, "truncated feed ok until finish");
    CHECK(btgb_finish(&dec) == BTGB_ERR_SIZE, "truncated finish rejected");

    printf("host_test_bundle: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}

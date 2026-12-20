/*
 * Freestanding streaming RFC 1321 MD5 implementation for PEX modules.
 * Zero libc dependencies beyond memcpy/memset.
 */
#include "esp_md5.h"

#if defined(PEX_TARGET_m33) || defined(PEX_TARGET_m0p) || defined(PEX_TARGET_c5) || defined(PEX_TARGET_c6)
#include "pex.h"
#else
#include <string.h>
#endif

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t rotl32(uint32_t x, uint32_t n) {
    return (x << n) | (x >> (32u - n));
}

static const uint32_t k_md5_t[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
    0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
    0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
    0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
    0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
    0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
    0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
    0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
    0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
};

static const uint8_t k_md5_s[64] = {
    7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,
    5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,
    4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,
    6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21
};

static void md5_transform(uint32_t state[4], const uint8_t block[64]) {
    uint32_t m[16];
    for (uint32_t i = 0; i < 16u; i++) {
        m[i] = rd_le32(block + i * 4u);
    }

    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];

    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t f, g;
        if (i < 16u) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32u) {
            f = (d & b) | ((~d) & c);
            g = (5u * i + 1u) & 15u;
        } else if (i < 48u) {
            f = b ^ c ^ d;
            g = (3u * i + 5u) & 15u;
        } else {
            f = c ^ (b | (~d));
            g = (7u * i) & 15u;
        }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + rotl32(a + f + k_md5_t[i] + m[g], k_md5_s[i]);
        a = tmp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

void esp_md5_init(esp_md5_ctx_t *ctx) {
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xefcdab89u;
    ctx->state[2] = 0x98badcfeu;
    ctx->state[3] = 0x10325476u;
    ctx->count_bytes = 0u;
    memset(ctx->buf, 0, sizeof(ctx->buf));
}

void esp_md5_update(esp_md5_ctx_t *ctx, const uint8_t *data, size_t len) {
    if (!ctx || (!data && len > 0u)) { return; }
    size_t idx = (size_t)(ctx->count_bytes & 63u);
    ctx->count_bytes += (uint64_t)len;

    size_t i = 0;
    if (idx > 0u) {
        size_t need = 64u - idx;
        if (len < need) {
            memcpy(ctx->buf + idx, data, len);
            return;
        }
        memcpy(ctx->buf + idx, data, need);
        md5_transform(ctx->state, ctx->buf);
        i = need;
    }

    while (i + 64u <= len) {
        md5_transform(ctx->state, data + i);
        i += 64u;
    }

    if (i < len) {
        memcpy(ctx->buf, data + i, len - i);
    }
}

void esp_md5_final(esp_md5_ctx_t *ctx, uint8_t digest[16]) {
    uint64_t total_bits = ctx->count_bytes * 8ULL;
    size_t idx = (size_t)(ctx->count_bytes & 63u);

    ctx->buf[idx++] = 0x80u;
    if (idx > 56u) {
        memset(ctx->buf + idx, 0, 64u - idx);
        md5_transform(ctx->state, ctx->buf);
        idx = 0u;
    }
    memset(ctx->buf + idx, 0, 56u - idx);
    wr_le32(ctx->buf + 56u, (uint32_t)(total_bits & 0xFFFFFFFFu));
    wr_le32(ctx->buf + 60u, (uint32_t)(total_bits >> 32));
    md5_transform(ctx->state, ctx->buf);

    for (uint32_t i = 0; i < 4u; i++) {
        wr_le32(digest + i * 4u, ctx->state[i]);
    }
}

void esp_md5_hex(const uint8_t digest[16], char out[33]) {
    static const char k_hex[17] = "0123456789abcdef";
    for (uint32_t i = 0; i < 16u; i++) {
        out[i * 2u]      = k_hex[(digest[i] >> 4) & 0x0Fu];
        out[i * 2u + 1u] = k_hex[digest[i] & 0x0Fu];
    }
    out[32] = '\0';
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

int esp_md5_parse_hex(const char *hex, uint8_t out[16]) {
    if (!hex || !out) { return -1; }
    for (uint32_t i = 0; i < 16u; i++) {
        int hi = hex_nibble(hex[i * 2u]);
        int lo = hex_nibble(hex[i * 2u + 1u]);
        if (hi < 0 || lo < 0) { return -1; }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

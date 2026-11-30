/*
 * aes.h and uECC.h for src/crypto/anker_crypto.c on the ESP-IDF images.
 * Chip-neutral: PSA Crypto on mbedTLS, as the C5 and C6 builds ship it.
 * A failure leaves the buffer unchanged (AES) or returns 0 (ECC); the
 * anker_crypto callers already treat bad input that way.
 */
#include "aes.h"
#include "uECC.h"

#include <string.h>

#include "psa/crypto.h"

static int crypto_up(void) {
    return psa_crypto_init() == PSA_SUCCESS;
}

static int aes_key(const uint8_t *key, size_t len, psa_algorithm_t alg, psa_key_usage_t use,
                   mbedtls_svc_key_id_t *id) {
    if (!crypto_up() || (len != 16 && len != 24 && len != 32)) return 0;
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&a, use);
    psa_set_key_algorithm(&a, alg);
    psa_set_key_type(&a, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&a, (size_t)len * 8);
    return psa_import_key(&a, key, len, id) == PSA_SUCCESS;
}

void AES_init_ctx(struct AES_ctx *ctx, const uint8_t *key, size_t key_len) {
    memset(ctx, 0, sizeof *ctx);
    if (key && key_len <= sizeof ctx->key) {
        memcpy(ctx->key, key, key_len);
        ctx->key_len = key_len;
    }
}

void AES_init_ctx_iv(struct AES_ctx *ctx, const uint8_t *key, size_t key_len, const uint8_t *iv) {
    AES_init_ctx(ctx, key, key_len);
    AES_ctx_set_iv(ctx, iv);
}

void AES_ctx_set_iv(struct AES_ctx *ctx, const uint8_t *iv) {
    if (iv) memcpy(ctx->Iv, iv, AES_BLOCKLEN);
}

void AES_ECB_encrypt(const struct AES_ctx *ctx, uint8_t *buf) {
    mbedtls_svc_key_id_t id = 0;
    if (!aes_key(ctx->key, ctx->key_len, PSA_ALG_ECB_NO_PADDING, PSA_KEY_USAGE_ENCRYPT, &id)) return;
    uint8_t out[AES_BLOCKLEN];
    size_t n = 0;
    if (psa_cipher_encrypt(id, PSA_ALG_ECB_NO_PADDING, buf, AES_BLOCKLEN, out, sizeof out, &n) == PSA_SUCCESS &&
        n == AES_BLOCKLEN) {
        memcpy(buf, out, AES_BLOCKLEN);
    }
    psa_destroy_key(id);
}

/* CBC in place, with the caller's IV, and the chaining IV left in ctx->Iv as
 * tiny-AES does. length is a multiple of 16 (the callers check). */
static void cbc(struct AES_ctx *ctx, uint8_t *buf, size_t length, int enc) {
    if (!length || length % AES_BLOCKLEN) return;
    mbedtls_svc_key_id_t id = 0;
    if (!aes_key(ctx->key, ctx->key_len, PSA_ALG_CBC_NO_PADDING,
                 enc ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT, &id)) {
        return;
    }
    uint8_t next_iv[AES_BLOCKLEN];
    if (!enc) memcpy(next_iv, buf + length - AES_BLOCKLEN, AES_BLOCKLEN);
    psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
    psa_status_t st = enc ? psa_cipher_encrypt_setup(&op, id, PSA_ALG_CBC_NO_PADDING)
                          : psa_cipher_decrypt_setup(&op, id, PSA_ALG_CBC_NO_PADDING);
    if (st == PSA_SUCCESS) st = psa_cipher_set_iv(&op, ctx->Iv, AES_BLOCKLEN);
    /* PSA does not promise in-place output, so work through a block buffer. */
    uint8_t in[AES_BLOCKLEN], out[AES_BLOCKLEN * 2];
    for (size_t off = 0; st == PSA_SUCCESS && off < length; off += AES_BLOCKLEN) {
        size_t n = 0;
        memcpy(in, buf + off, AES_BLOCKLEN);
        st = psa_cipher_update(&op, in, AES_BLOCKLEN, out, sizeof out, &n);
        if (st == PSA_SUCCESS && n == AES_BLOCKLEN) memcpy(buf + off, out, AES_BLOCKLEN);
        else if (st == PSA_SUCCESS) st = PSA_ERROR_GENERIC_ERROR;
    }
    size_t tail = 0;
    if (st == PSA_SUCCESS) st = psa_cipher_finish(&op, out, sizeof out, &tail);
    if (st != PSA_SUCCESS) psa_cipher_abort(&op);
    psa_destroy_key(id);
    if (st == PSA_SUCCESS) memcpy(ctx->Iv, enc ? buf + length - AES_BLOCKLEN : next_iv, AES_BLOCKLEN);
}

void AES_CBC_encrypt_buffer(struct AES_ctx *ctx, uint8_t *buf, size_t length) { cbc(ctx, buf, length, 1); }
void AES_CBC_decrypt_buffer(struct AES_ctx *ctx, uint8_t *buf, size_t length) { cbc(ctx, buf, length, 0); }

static int ecc_key(const uint8_t *d, mbedtls_svc_key_id_t *id) {
    if (!crypto_up()) return 0;
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&a, PSA_KEY_USAGE_DERIVE | PSA_KEY_USAGE_EXPORT);
    psa_set_key_algorithm(&a, PSA_ALG_ECDH);
    psa_set_key_type(&a, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&a, 256);
    return psa_import_key(&a, d, 32, id) == PSA_SUCCESS;
}

int uECC_compute_public_key(const uint8_t *private_key, uint8_t *public_key) {
    mbedtls_svc_key_id_t id = 0;
    if (!private_key || !public_key || !ecc_key(private_key, &id)) return 0;
    uint8_t pt[65];
    size_t n = 0;
    psa_status_t st = psa_export_public_key(id, pt, sizeof pt, &n);
    psa_destroy_key(id);
    if (st != PSA_SUCCESS || n != 65 || pt[0] != 0x04) return 0;
    memcpy(public_key, pt + 1, 64);
    return 1;
}

int uECC_shared_secret(const uint8_t *public_key, const uint8_t *private_key, uint8_t *secret) {
    mbedtls_svc_key_id_t id = 0;
    if (!public_key || !private_key || !secret || !ecc_key(private_key, &id)) return 0;
    uint8_t peer[65] = { 0x04 };
    memcpy(peer + 1, public_key, 64);
    size_t n = 0;
    psa_status_t st = psa_raw_key_agreement(PSA_ALG_ECDH, id, peer, sizeof peer, secret, 32, &n);
    psa_destroy_key(id);
    return st == PSA_SUCCESS && n == 32;
}

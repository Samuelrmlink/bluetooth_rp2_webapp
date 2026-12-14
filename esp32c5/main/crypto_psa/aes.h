#ifndef _AES_H_
#define _AES_H_
/*
 * The tiny-AES-c calls src/crypto/anker_crypto.c makes, on PSA Crypto.
 * The ESP-IDF images already link mbedTLS and the AES accelerator, so this
 * replaces third_party/tiny-AES-c instead of adding a second AES.
 *
 * The context keeps the raw key. tiny-AES has no free call, so a PSA key
 * handle here would leak. Each call imports a volatile key and destroys it.
 */
#include <stddef.h>
#include <stdint.h>

/* Private names, so no other AES_* in the link can collide. */
#define AES_init_ctx btgw_AES_init_ctx
#define AES_init_ctx_iv btgw_AES_init_ctx_iv
#define AES_ctx_set_iv btgw_AES_ctx_set_iv
#define AES_ECB_encrypt btgw_AES_ECB_encrypt
#define AES_CBC_encrypt_buffer btgw_AES_CBC_encrypt_buffer
#define AES_CBC_decrypt_buffer btgw_AES_CBC_decrypt_buffer

#define AES_BLOCKLEN 16
#define AES_KEYLEN_MAX 32

struct AES_ctx {
    uint8_t key[AES_KEYLEN_MAX];
    size_t key_len;
    uint8_t Iv[AES_BLOCKLEN];
};

void AES_init_ctx(struct AES_ctx *ctx, const uint8_t *key, size_t key_len);
void AES_init_ctx_iv(struct AES_ctx *ctx, const uint8_t *key, size_t key_len, const uint8_t *iv);
void AES_ctx_set_iv(struct AES_ctx *ctx, const uint8_t *iv);
void AES_ECB_encrypt(const struct AES_ctx *ctx, uint8_t *buf);
void AES_CBC_encrypt_buffer(struct AES_ctx *ctx, uint8_t *buf, size_t length);
void AES_CBC_decrypt_buffer(struct AES_ctx *ctx, uint8_t *buf, size_t length);

#endif

/* KM003C fixed AES-128 keys, IEEE CRC-32, and self-contained AES-128-ECB. */
#ifndef KM_CRYPTO_H
#define KM_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

extern const uint8_t KM_KEY_STREAM_ENC[16];
extern const uint8_t KM_KEY_STREAM_DEC[16];
extern const uint8_t KM_KEY_MEMORY[16];

uint32_t km_crc32(const uint8_t *data, size_t len);
void     km_aes_ecb(const uint8_t key[16], uint8_t *buf, size_t len, int encrypt);

#endif /* KM_CRYPTO_H */

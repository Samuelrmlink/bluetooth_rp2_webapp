#ifndef MCUMGR_SHA256_H
#define MCUMGR_SHA256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  buf[64];
    uint32_t buflen;
} mcu_sha256_t;

void mcu_sha256_init(mcu_sha256_t *ctx);
void mcu_sha256_update(mcu_sha256_t *ctx, const uint8_t *data, size_t len);
void mcu_sha256_final(mcu_sha256_t *ctx, uint8_t out[32]);

#endif
